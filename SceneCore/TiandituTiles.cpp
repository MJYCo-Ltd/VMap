#include "WeatherProductPolicy.h"
#include "TiandituTiles.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageReader>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QSaveFile>
#include <QLockFile>
#include <QThread>
#include <QTimer>
#include <QUrlQuery>
#include <zlib.h>
#include <algorithm>
#include <atomic>
#include <compare>
#include <cstdio>
#include <deque>
#include <map>
#include <mutex>
#include <tuple>
#include <vector>

namespace {
std::mutex serviceMutex;
std::weak_ptr<TiandituTiles> service;
constexpr int MaximumPending = 256;
constexpr int MaximumCallbacks = 1024;
constexpr int MaximumInflight = 4;
constexpr qint64 MaximumBytes = 1024 * 1024;
constexpr int TerrainBytes = 150 * 150 * 2;

struct Tile
{
    bool terrain;
    int level, x, y;
    auto operator<=>(const Tile&) const = default;
    bool valid() const
    {
        if (level < 1 || level > (terrain ? 14 : TiandituTiles::MaximumImageLevel))
            return false;
        const int side = 1 << level;
        return x >= 0 && x < side && y >= 0 && y < (terrain ? side / 2 : side);
    }
};
using Callback = std::function<void(QByteArray)>;

QByteArray validated(const Tile& tile, const QByteArray& bytes)
{
    if (bytes.isEmpty() || bytes.size() > MaximumBytes)
        return {};
    // Real DataServer no-imagery JPEG returned above the available pyramid.
    // Reject the exact payload, including cached copies; size alone is not a
    // sufficient discriminator for a legitimate sparse imagery tile.
    if (!tile.terrain && bytes.size() == 4769 &&
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex() ==
            "4b399ee12503d2278b244fcb0f3804d0c6c8bb42391c2621a53937b97acc494a")
        return {};
    if (tile.terrain) {
        QByteArray result(TerrainBytes, Qt::Uninitialized);
        z_stream stream{};
        stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(bytes.constData()));
        stream.avail_in = static_cast<uInt>(bytes.size());
        stream.next_out = reinterpret_cast<Bytef*>(result.data());
        stream.avail_out = TerrainBytes;
        if (inflateInit(&stream) != Z_OK)
            return {};
        const int status = inflate(&stream, Z_FINISH);
        const bool ok = status == Z_STREAM_END && stream.total_out == TerrainBytes && stream.avail_in == 0;
        inflateEnd(&stream);
        return ok ? result : QByteArray();
    }
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    const auto format = reader.format();
    if ((format != "jpeg" && format != "png") || reader.size() != QSize(256, 256))
        return {};
    const auto image = reader.read();
    return !image.isNull() && image.size() == QSize(256, 256) ? bytes : QByteArray();
}

QString cacheDirectory()
{
    return WeatherProductPolicy::cachePath("VMAP_TEST_TIANDITU_DIR",
        QDir(QCoreApplication::applicationDirPath()).filePath("Cache/tianditu"));
}

QString runtimeKey()
{
    static const QRegularExpression token("^[a-zA-Z0-9]{16,}$");
    const auto overrideKey = qEnvironmentVariable("VMAP_TIANDITU_KEY");
    if (!overrideKey.isEmpty())
        return token.match(overrideKey).hasMatch() ? overrideKey : QString();
    QFile file(QDir(QCoreApplication::applicationDirPath()).filePath("Data/Earth/Geocentric.earth"));
    if (!file.open(QIODevice::ReadOnly) || file.size() > 2 * 1024 * 1024)
        return {};
    static const QRegularExpression pattern("tk=([a-zA-Z0-9]{16,})");
    return pattern.match(QString::fromUtf8(file.readAll())).captured(1);
}
}

struct TiandituTiles::State
{
    struct Consumer { Callback ready; std::function<bool()> cancelled; Priority priority = Priority::Background; };
    struct Incoming { Tile tile; Consumer consumer; };
    struct Pending { std::vector<Consumer> callbacks; bool cacheChecked = false; };
    struct Transfer
    {
        Tile tile;
        QNetworkReply* reply = nullptr;
        QTimer* deadline = nullptr;
        QByteArray bytes;
        bool invalid = false;
    };
    struct Failure { qint64 retryAt; int attempts; };

    QThread* thread = nullptr;
    QObject* worker = nullptr;
    QNetworkAccessManager* network = nullptr;
    std::atomic_bool stopped{false};
    std::atomic_bool startRequested{false};
    std::mutex incomingMutex;
    std::deque<Incoming> incoming;
    bool deliveryQueued = false;
    bool started = false;
    bool offline = false;
    bool disabled = false;
    QString directory;
    QString key;
    std::map<Tile, Pending> pending;
    std::deque<Tile> queue;
    std::map<Tile, std::shared_ptr<Transfer>> active;
    std::map<Tile, Failure> failures;
    int callbackCount = 0;
    struct Fairness { int critical = 0, foreground = 0; };
    Fairness cacheStarts, networkStarts;
    bool pumpQueued = false;
    bool logged[2][2]{};

    QString path(const Tile& tile) const
    {
        if (directory.isEmpty())
            return {};
        return QDir(directory).filePath(QString("%1/%2/%3/%4.tile")
            .arg(tile.terrain ? "elv_c" : "img_w").arg(tile.level).arg(tile.x).arg(tile.y));
    }

    void report(const Tile& tile, bool online)
    {
        if (logged[tile.terrain][online])
            return;
        logged[tile.terrain][online] = true;
        std::fprintf(stderr, "Tianditu: %s %s %d %d %d\n", online ? "online" : "cached",
            tile.terrain ? "elv_c" : "img_w", tile.level, tile.x, tile.y);
    }

    void complete(const Tile& tile, QByteArray bytes)
    {
        const auto found = pending.find(tile);
        if (found == pending.end())
            return;
        auto callbacks = std::move(found->second.callbacks);
        callbackCount -= int(callbacks.size());
        pending.erase(found);
        for (auto& consumer : callbacks)
            if (consumer.ready)
                consumer.ready(stopped.load() || (consumer.cancelled && consumer.cancelled()) ? QByteArray() : bytes);
    }

    void pruneCancelled(const std::deque<Incoming>* replacements = nullptr)
    {
        for (auto entry = pending.begin(); entry != pending.end();) {
            auto& consumers = entry->second.callbacks;
            for (auto consumer = consumers.begin(); consumer != consumers.end();) {
                if (consumer->cancelled && consumer->cancelled()) {
                    auto ready = std::move(consumer->ready);
                    consumer = consumers.erase(consumer);
                    --callbackCount;
                    if (ready) ready({});
                } else ++consumer;
            }
            if (!consumers.empty()) { ++entry; continue; }
            // Keep an empty shared transfer only while this incoming batch
            // replaces its retiring consumer. All other cancelled entries free
            // capacity before the new centre is admitted, even at queue limits.
            if (replacements && std::any_of(replacements->begin(), replacements->end(), [&](const Incoming& request) {
                    return request.tile == entry->first;
                })) { ++entry; continue; }
            const auto transfer = active.find(entry->first);
            if (transfer != active.end()) {
                transfer->second->deadline->stop(); ProductIoPolicy::cancel(transfer->second->reply, worker);
                active.erase(transfer);
            }
            entry = pending.erase(entry);
        }
        std::erase_if(queue, [this](const Tile& tile) { return !pending.contains(tile); });
    }

    void accept(Incoming request)
    {
        if (stopped.load() || !request.tile.valid() ||
            (request.consumer.cancelled && request.consumer.cancelled()) || callbackCount >= MaximumCallbacks ||
            (pending.find(request.tile) == pending.end() && pending.size() >= MaximumPending)) {
            if (request.consumer.ready)
                request.consumer.ready({});
            return;
        }
        auto [entry, inserted] = pending.try_emplace(request.tile);
        entry->second.callbacks.push_back(std::move(request.consumer));
        ++callbackCount;
        if (inserted)
            queue.push_back(request.tile);
    }

    void drainIncoming()
    {
        std::deque<Incoming> requests;
        {
            std::lock_guard lock(incomingMutex);
            requests.swap(incoming);
            deliveryQueued = false;
        }
        pruneCancelled(&requests);
        for (auto& request : requests)
            accept(std::move(request));
    }

    std::deque<Tile>::iterator select(bool cache, Fairness& starts)
    {
        auto background = queue.end(), foreground = queue.end(), critical = queue.end();
        for (auto candidate = queue.begin(); candidate != queue.end(); ++candidate) {
            const auto entry = pending.find(*candidate);
            if (entry == pending.end() || active.contains(*candidate) || entry->second.cacheChecked == cache)
                continue;
            Priority priority = Priority::Background;
            for (const auto& consumer : entry->second.callbacks)
                if ((!consumer.cancelled || !consumer.cancelled()) && consumer.priority > priority)
                    priority = consumer.priority;
            auto& first = priority == Priority::Critical ? critical : priority == Priority::Foreground ? foreground : background;
            if (first == queue.end()) first = candidate;
        }
        // A centre cannot be held behind an old outer ring. Bounded service
        // also lets ordinary visible tiles and the global background advance.
        auto chosen = background;
        if (starts.foreground < 7 || background == queue.end()) {
            if (critical != queue.end() && (starts.critical < 3 || foreground == queue.end())) chosen = critical;
            else if (foreground != queue.end()) chosen = foreground;
            else if (critical != queue.end()) chosen = critical;
        }
        if (chosen != queue.end()) {
            if (chosen == background) starts = {};
            else {
                starts.foreground = std::min(starts.foreground + 1, 7);
                starts.critical = chosen == critical ? std::min(starts.critical + 1, 3) : 0;
            }
        }
        return chosen;
    }

    void pump(const std::shared_ptr<State>& self)
    {
        if (!started || stopped.load())
            return;
        drainIncoming();
        // Bound synchronous disk validation/decoding as well as networking.
        // Returning to the event loop admits a new camera centre and publishes
        // its usable snapshot before a hot-cache outer ring has all decoded.
        QElapsedTimer cacheTime;
        cacheTime.start();
        for (int checked = 0; checked < 8 && !stopped.load(); ++checked) {
            if (checked && cacheTime.elapsed() >= 3) break;
            const auto selected = select(true, cacheStarts);
            if (selected == queue.end()) break;
            const Tile tile = *selected;
            queue.erase(selected);
            const auto entry = pending.find(tile);
            entry->second.cacheChecked = true;
            if (disabled) {
                complete(tile, {});
                continue;
            }
            QByteArray data;
            const auto filename = path(tile);
            QFile file(filename);
            if (!filename.isEmpty() && file.open(QIODevice::ReadOnly) && file.size() <= MaximumBytes)
                data = validated(tile, file.readAll());
            file.close();
            if (!data.isEmpty()) {
                report(tile, false);
                complete(tile, std::move(data));
                continue;
            }
            const auto failed = failures.find(tile);
            if (offline || key.isEmpty() ||
                (failed != failures.end() && failed->second.retryAt > QDateTime::currentMSecsSinceEpoch())) {
                complete(tile, {});
                continue;
            }
            queue.push_back(tile);
        }
        while (!queue.empty() && active.size() < MaximumInflight && !stopped.load()) {
            const auto selected = select(false, networkStarts);
            if (selected == queue.end()) break;
            const Tile tile = *selected;
            queue.erase(selected);
            QUrl url(tile.terrain ? "https://t0.tianditu.gov.cn/mapservice/swdx" :
                                    "https://t0.tianditu.gov.cn/DataServer");
            QUrlQuery query;
            query.addQueryItem("T", tile.terrain ? "elv_c" : "img_w");
            query.addQueryItem("x", QString::number(tile.x));
            query.addQueryItem("y", QString::number(tile.y));
            query.addQueryItem("l", QString::number(tile.level));
            query.addQueryItem("tk", key);
            url.setQuery(query);
            QNetworkRequest request(url);
            ProductIoPolicy::configure(request, 15000, "VMap-Tianditu/1.0");
            auto transfer = std::make_shared<Transfer>();
            transfer->tile = tile;
            transfer->reply = network->get(request);
            transfer->reply->setReadBufferSize(64 * 1024);
            transfer->deadline = new QTimer(transfer->reply);
            transfer->deadline->setSingleShot(true);
            active.emplace(tile, transfer);
            QObject::connect(transfer->deadline, &QTimer::timeout, worker, [transfer] {
                transfer->invalid = true;
                ProductIoPolicy::abortLater(transfer->reply);
            });
            QObject::connect(transfer->reply, &QIODevice::readyRead, worker, [transfer] {
                if (!ProductIoPolicy::receive(transfer->reply, transfer->bytes, MaximumBytes)) {
                    transfer->invalid = true;
                    ProductIoPolicy::abortLater(transfer->reply);
                    return;
                }

            });
            QObject::connect(transfer->reply, &QNetworkReply::finished, worker, [self, transfer] {
                self->finished(transfer, self);
            });
            transfer->deadline->start(20000);
        }
        const bool unchecked = std::any_of(queue.begin(), queue.end(), [this](const Tile& tile) {
            const auto entry = pending.find(tile);
            return entry != pending.end() && !entry->second.cacheChecked;
        });
        if (unchecked && !pumpQueued && !stopped.load()) {
            pumpQueued = true;
            QTimer::singleShot(0, worker, [self] {
                self->pumpQueued = false;
                self->pump(self);
            });
        }
    }

    void finished(const std::shared_ptr<Transfer>& transfer, const std::shared_ptr<State>& self)
    {
        transfer->deadline->stop();
        auto reply = transfer->reply;
        if (!ProductIoPolicy::receive(reply, transfer->bytes, MaximumBytes)) transfer->invalid = true;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const bool ok = !stopped.load() && !transfer->invalid &&
            ProductIoPolicy::accepted(reply, 200);
        auto data = ok ? validated(transfer->tile, transfer->bytes) : QByteArray();
        active.erase(transfer->tile);
        reply->deleteLater();
        if (!data.isEmpty()) {
            failures.erase(transfer->tile);
            const auto filename = path(transfer->tile);
            if (!filename.isEmpty() && QDir().mkpath(QFileInfo(filename).absolutePath())) {
                QLockFile lock(filename + ".lock");
                if (!lock.tryLock(0) || !ProductIoPolicy::save(filename, transfer->bytes))
                    std::fprintf(stderr, "Tianditu: valid tile; cache update unavailable\n");
            }
            report(transfer->tile, true);
        } else if (!stopped.load()) {
            auto failure = failures.find(transfer->tile);
            const int attempts = failure == failures.end() ? 1 : qMin(failure->second.attempts + 1, 6);
            if (failure == failures.end() && failures.size() >= 512)
                failures.erase(failures.begin());
            const qint64 delay = ok && transfer->bytes.isEmpty() ? 300000 : qMin(2000 << (attempts - 1), 60000);
            failures.insert_or_assign(transfer->tile, Failure{QDateTime::currentMSecsSinceEpoch() + delay, attempts});
            // Fixed fields only: never log URLs, keys, response bodies or network error strings.
            std::fprintf(stderr, "Tianditu: unavailable %s %d %d %d HTTP %d\n",
                transfer->tile.terrain ? "elv_c" : "img_w", transfer->tile.level,
                transfer->tile.x, transfer->tile.y, status);
        }
        complete(transfer->tile, std::move(data));
        pump(self);
    }

    void shutdown()
    {
        drainIncoming();
        queue.clear();
        // Disconnect before abort: abort may synchronously emit finished.
        auto transfers = std::move(active);
        active.clear();
        for (auto& [tile, transfer] : transfers) {
            transfer->deadline->stop(); ProductIoPolicy::cancel(transfer->reply, worker);
        }
        while (!pending.empty())
            complete(pending.begin()->first, {});
        thread->quit();
    }
};

std::shared_ptr<TiandituTiles> TiandituTiles::Acquire()
{
    std::lock_guard lock(serviceMutex);
    auto instance = service.lock();
    if (!instance) {
        instance = std::shared_ptr<TiandituTiles>(new TiandituTiles);
        service = instance;
    }
    return instance;
}

TiandituTiles::TiandituTiles() : state(std::make_shared<State>())
{
    state->thread = new QThread;
    state->worker = new QObject;
    state->worker->moveToThread(state->thread);
    QObject::connect(state->thread, &QThread::finished, state->worker, &QObject::deleteLater);
    state->thread->start();
    // An overlay can disappear after queuing a request but before the first
    // present calls Start(). Complete only cancelled consumers in that interval.
    QMetaObject::invokeMethod(state->worker, [shared = state] {
        auto cancellationTimer = new QTimer(shared->worker);
        QObject::connect(cancellationTimer, &QTimer::timeout, shared->worker, [shared] {
            if(shared->started) shared->pump(shared);
            else shared->pruneCancelled();
        });
        cancellationTimer->start(250);
    }, Qt::QueuedConnection);
}

void TiandituTiles::Start()
{
    const auto shared = state;
    if (shared->startRequested.exchange(true))
        return;
    QMetaObject::invokeMethod(shared->worker, [shared] {
        if (shared->started || shared->stopped.load())
            return;
        shared->started = true;
        shared->directory = cacheDirectory();
        shared->offline = qEnvironmentVariable("VMAP_TEST_TIANDITU_OFFLINE") == "1";
        shared->disabled = qEnvironmentVariable("VMAP_TEST_TIANDITU_DISABLE") == "1";
        if (!shared->offline && !shared->disabled) {
            shared->key = runtimeKey();
            shared->network = new QNetworkAccessManager(shared->worker);
        }
        shared->pump(shared);
    }, Qt::QueuedConnection);
}

void TiandituTiles::Request(bool terrain, int level, int x, int y, Callback ready)
{
    Request(terrain, level, x, y, std::move(ready), {});
}

void TiandituTiles::Request(bool terrain, int level, int x, int y, Callback ready,
                          std::function<bool()> cancelled)
{
    Request(terrain, level, x, y, std::move(ready), std::move(cancelled), Priority::Background);
}

void TiandituTiles::Request(bool terrain, int level, int x, int y, Callback ready,
                          std::function<bool()> cancelled, Priority priority)
{
    const auto shared = state;
    bool overflow = false;
    {
        std::lock_guard lock(shared->incomingMutex);
        overflow = shared->incoming.size() >= MaximumCallbacks;
        if (!overflow) {
            shared->incoming.push_back({{terrain, level, x, y}, {std::move(ready), std::move(cancelled), priority}});
            if (shared->deliveryQueued)
                return;
            shared->deliveryQueued = true;
        }
    }
    if (overflow) {
        QMetaObject::invokeMethod(shared->worker, [ready = std::move(ready)] {
            if (ready)
                ready({});
        }, Qt::QueuedConnection);
        return;
    }
    QMetaObject::invokeMethod(shared->worker, [shared] {
        if (shared->started) shared->pump(shared);
        else shared->drainIncoming();
    }, Qt::QueuedConnection);
}

TiandituTiles::~TiandituTiles()
{
    const auto shared = state;
    shared->stopped.store(true);
    const bool onWorker = QThread::currentThread() == shared->thread;
    if (onWorker)
        QObject::connect(shared->thread, &QThread::finished, shared->thread, &QObject::deleteLater);
    QMetaObject::invokeMethod(shared->worker, [shared] { shared->shutdown(); }, Qt::QueuedConnection);
    if (!onWorker) {
        shared->thread->wait();
        delete shared->thread;
    }
}

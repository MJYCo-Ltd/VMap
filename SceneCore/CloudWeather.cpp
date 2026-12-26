#include "WeatherProductPolicy.h"
#include "CloudWeather.h"
#include "NoaaGmgsi.h"
#include "GfsForecast.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QUrlQuery>
#include <QXmlStreamReader>
#include <QThread>
#include <QTimer>
#include <QTimeZone>
#include <atomic>
#include <cstdio>
#include <mutex>

namespace {
std::mutex serviceMutex;
std::weak_ptr<CloudWeather> service;
constexpr quint32 CacheMagic = 0x56434c44;
constexpr quint32 CacheVersion = 1;
constexpr qsizetype CellBytes = CloudWeather::Width * CloudWeather::Height * 2;
constexpr int CheckMilliseconds = 15 * 60 * 1000;

void diagnostic(const char* message)
{
    std::fprintf(stderr, "Cloud weather: %s\n", message);
}

QString cachePath()
{
    return WeatherProductPolicy::cachePath("VMAP_TEST_CLOUD_CACHE",
        QDir(QCoreApplication::applicationDirPath()).filePath("Cache/cloud-weather.bin"));
}

std::shared_ptr<const CloudWeather::Frame> readCache(const QString& path, bool requireFresh)
{
    auto frame = std::make_shared<CloudWeather::Frame>();
    std::array<qint64, 1> times{};
    if (!WeatherProductPolicy::readEnvelope(path, CacheMagic, CacheVersion, times, frame->cells, CellBytes))
        return {};
    frame->observedUtc = times[0];
    return !requireFresh || WeatherProductPolicy::fresh(frame->observedUtc) ? frame : nullptr;
}

bool writeCache(const QString& path, const CloudWeather::Frame& frame)
{
    if (path.isEmpty() || !WeatherProductPolicy::fresh(frame.observedUtc) || frame.cells.size() != CellBytes)
        return false;
    if (!QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(0))
        return false;
    const auto previous = readCache(path, true);
    if (previous && previous->observedUtc >= frame.observedUtc)
        return true;
    return WeatherProductPolicy::writeEnvelope(path, CacheMagic, CacheVersion,
        std::array{frame.observedUtc}, frame.cells);
}
}

struct CloudWeather::State
{
    std::atomic<std::shared_ptr<const Frame>> latest;
    std::atomic<std::shared_ptr<const GfsFrame>> latestGfs;
    std::unique_ptr<GfsForecast> gfs;
    std::atomic_bool stopped{false};
    std::atomic_bool cancelled{false};
    std::atomic_int consumers{0};
    QThread* thread = nullptr;
    QObject* worker = nullptr;
    QNetworkAccessManager* network = nullptr;
    QNetworkReply* reply = nullptr;
    QTimer* timer = nullptr;
    QTimer* deadline = nullptr;
    QString path;
    bool offline = false;
    bool expiredReported = false;
    qint64 nextCheckUtc = 0;
    QDate listingDate;
    int daysBack = 0;
    bool downloading = false;
    bool responseTooLarge = false;
    bool timedOut = false;
    QByteArray response;
    qint64 downloadUtc = 0;

    bool active() const { return !stopped.load() && consumers.load() > 0; }

    void publish(std::shared_ptr<const Frame> frame, bool online)
    {
        if (stopped.load() || (online && !active()) || !frame ||
            !WeatherProductPolicy::fresh(frame->observedUtc) || frame->cells.size() != CellBytes)
            return;
        const auto current = latest.load();
        if (current && current->observedUtc >= frame->observedUtc)
            return;
        if (online && !writeCache(path, *frame))
            diagnostic("online observation valid; cache update unavailable");
        if (stopped.load() || (online && cancelled.load()))
            return;
        const auto utc = QDateTime::fromSecsSinceEpoch(frame->observedUtc, QTimeZone::UTC)
                             .toString(Qt::ISODate).toUtf8();
        latest.store(std::move(frame));
        expiredReported = false;
        std::fprintf(stderr, "Cloud weather: %s UTC %s\n", online ? "online observation" : "cached observation", utc.constData());
    }

    void schedule(bool failed)
    {
        deadline->stop();
        nextCheckUtc = QDateTime::currentMSecsSinceEpoch() + (failed ? 120000 : CheckMilliseconds);
        if (active())
            timer->start(failed ? 120000 : CheckMilliseconds);
        if (failed)
            diagnostic("request/decode failed; retaining valid observation, retry in 2 minutes");
    }

    void pause()
    {
        if (active())
            return;
        timer->stop();
        deadline->stop();
        if (reply) {
            diagnostic("network cancelled; no active cloud consumers");
            ProductIoPolicy::cancel(reply, worker);
            response.clear();
        }
    }

    void request(const QUrl& url, bool isData)
    {
        if (!active() || cancelled.load())
            return;
        downloading = isData;
        response.clear();
        responseTooLarge = false;
        QNetworkRequest request(url);
        ProductIoPolicy::configure(request, 30000, "VMap-CloudWeather/1.0");
        reply = network->get(request);
        reply->setReadBufferSize(256 * 1024);
        QObject::connect(reply, &QIODevice::readyRead, worker, [this] {
            const qint64 limit = downloading ? ProductIoPolicy::GmgsiDataDownload : ProductIoPolicy::GmgsiListingDownload;
            if (!ProductIoPolicy::receive(reply, response, limit)) {
                responseTooLarge = true;
                ProductIoPolicy::abortLater(reply);
                return;
            }

        });
        QObject::connect(reply, &QNetworkReply::finished, worker, [this] {
            auto finished = reply;
            reply = nullptr;
            const bool ok = ProductIoPolicy::accepted(finished, 200);
            if (!active() || cancelled.load()) {
                finished->deleteLater();
                response.clear();
                return;
            }
            const qint64 limit = downloading ? ProductIoPolicy::GmgsiDataDownload : ProductIoPolicy::GmgsiListingDownload;
            if (!ProductIoPolicy::receive(finished, response, limit)) responseTooLarge = true;
            if (!ok || responseTooLarge || timedOut) {
                std::fprintf(stderr, "Cloud weather: %s (HTTP %d)\n",
                    responseTooLarge ? "response size limit exceeded" : timedOut ? "total request timeout" : "network request failed",
                    finished->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt());
                finished->deleteLater();
                response.clear();
                schedule(true);
                return;
            }
            finished->deleteLater();
            if (downloading) {
                auto frame = DecodeNoaaGmgsi(response, downloadUtc, cancelled);
                response.clear();
                if (!active() || cancelled.load())
                    return;
                if (!frame) {
                    diagnostic("GMGSI data invalid or unsupported");
                    schedule(true);
                    return;
                }
                publish(std::move(frame), true);
                schedule(false);
            } else {
                parseListing();
            }
        });
    }

    void listDay()
    {
        QUrl url("https://noaa-gmgsi-pds.s3.amazonaws.com/");
        QUrlQuery query;
        query.addQueryItem("list-type", "2");
        query.addQueryItem("prefix", "GMGSI_LW/" + listingDate.toString("yyyy/MM/dd") + '/');
        url.setQuery(query);
        request(url, false);
    }

    void parseListing()
    {
        QXmlStreamReader xml(response);
        const QRegularExpression keyPattern(
            "^GMGSI_LW/(\\d{4})/(\\d{2})/(\\d{2})/(\\d{2})/"
            "GLOBCOMPLIR_v3r0_blend_s(\\d{15})_e\\d{15}_c\\d{15}\\.nc$");
        QString bestKey;
        qint64 bestUtc = 0;
        bool truncated = false;
        bool inContents = false;
        bool validRoot = false;
        while (!xml.atEnd()) {
            xml.readNext();
            if (xml.isDTD()) {
                diagnostic("unexpected XML document type");
                schedule(true);
                return;
            }
            if (xml.isStartElement()) {
                if (!validRoot) {
                    if (xml.name() != QLatin1String("ListBucketResult"))
                        break;
                    validRoot = true;
                } else if (xml.name() == QLatin1String("Contents")) {
                    inContents = true;
                } else if (xml.name() == QLatin1String("IsTruncated")) {
                    truncated = xml.readElementText() != QLatin1String("false");
                } else if (inContents && xml.name() == QLatin1String("Key")) {
                    const auto key = xml.readElementText();
                    const auto match = keyPattern.match(key);
                    if (!match.hasMatch())
                        continue;
                    const QString stamp = match.captured(5);
                    auto observed = QDateTime::fromString(stamp.left(14), "yyyyMMddHHmmss");
                    observed.setTimeZone(QTimeZone::UTC);
                    const QDate keyDate(match.captured(1).toInt(), match.captured(2).toInt(), match.captured(3).toInt());
                    if (!observed.isValid() || keyDate != listingDate || observed.date() != keyDate ||
                        observed.time().hour() != match.captured(4).toInt() ||
                        observed.time().minute() != 0 || observed.time().second() != 0 || stamp.back() != QLatin1Char('0'))
                        continue;
                    const auto utc = observed.toSecsSinceEpoch();
                    if (WeatherProductPolicy::fresh(utc) && (utc > bestUtc || (utc == bestUtc && key > bestKey))) {
                        bestUtc = utc;
                        bestKey = key;
                    }
                }
            } else if (xml.isEndElement() && xml.name() == QLatin1String("Contents")) {
                inContents = false;
            }
        }
        response.clear();
        if (!validRoot || xml.hasError() || truncated) {
            diagnostic("GMGSI directory XML invalid or unexpectedly truncated");
            schedule(true);
            return;
        }
        if (bestKey.isEmpty()) {
            if (daysBack++ == 0) {
                listingDate = listingDate.addDays(-1);
                listDay();
            } else {
                diagnostic("no GMGSI observation within 12-hour validity window");
                schedule(true);
            }
            return;
        }
        const auto current = latest.load();
        if (current && current->observedUtc >= bestUtc) {
            schedule(false);
            return;
        }
        downloadUtc = bestUtc;
        // Only the strictly validated key is appended to the fixed HTTPS origin.
        request(QUrl("https://noaa-gmgsi-pds.s3.amazonaws.com/" + bestKey), true);
    }

    void check()
    {
        if (!active())
            return;
        cancelled.store(false);
        const auto current = latest.load();
        if (current && !WeatherProductPolicy::fresh(current->observedUtc)) {
            latest.store({});
            if (!expiredReported) {
                diagnostic("observation expired; using remaining cloud sources");
                expiredReported = true;
            }
        }
        if (offline || reply)
            return;
        const auto remaining = nextCheckUtc - QDateTime::currentMSecsSinceEpoch();
        if (remaining > 0) {
            timer->start(int(qMin<qint64>(remaining, CheckMilliseconds)));
            return;
        }
        daysBack = 0;
        listingDate = QDateTime::currentDateTimeUtc().date();
        timedOut = false;
        deadline->start(90000);
        listDay();
    }
};

std::shared_ptr<CloudWeather> CloudWeather::Acquire()
{
    std::lock_guard lock(serviceMutex);
    auto instance = service.lock();
    if (!instance) {
        instance = std::shared_ptr<CloudWeather>(new CloudWeather);
        service = instance;
    }
    return instance;
}

CloudWeather::CloudWeather() : state(std::make_shared<State>())
{
    const auto shared = state;
    shared->thread = new QThread;
    shared->worker = new QObject;
    shared->worker->moveToThread(shared->thread);
    QObject::connect(shared->thread, &QThread::finished, shared->worker, &QObject::deleteLater);
    QObject::connect(shared->thread, &QThread::started, shared->worker, [shared] {
        if (shared->stopped.load()) {
            QThread::currentThread()->quit();
            return;
        }
        shared->path = cachePath();
        shared->offline = qEnvironmentVariable("VMAP_TEST_CLOUD_OFFLINE") == "1";
        shared->network = new QNetworkAccessManager(shared->worker);
        shared->gfs = std::make_unique<GfsForecast>(shared->worker, shared->network, shared->path,
            shared->offline, shared->cancelled, shared->latestGfs, [weak = std::weak_ptr<State>(shared)] {
                const auto current = weak.lock();
                return current && current->active();
            });
        shared->timer = new QTimer(shared->worker);
        shared->timer->setSingleShot(true);
        shared->deadline = new QTimer(shared->worker);
        shared->deadline->setSingleShot(true);
        QObject::connect(shared->timer, &QTimer::timeout, shared->worker, [shared] { shared->check(); });
        QObject::connect(shared->deadline, &QTimer::timeout, shared->worker, [shared] {
            shared->timedOut = true;
            if (shared->reply)
                ProductIoPolicy::abortLater(shared->reply);
        });
        shared->publish(readCache(shared->path, true), false);
        if (!shared->latest.load()) {
            const auto forecast = shared->latestGfs.load();
            diagnostic(forecast && FreshGfsFrame(*forecast)
                ? "no valid cache; using GFS forecast"
                : "no valid cache; using procedural clouds");
        }
        if (shared->offline)
            diagnostic("offline mode; network disabled");
        shared->check();
        shared->gfs->Check();
    });
    shared->thread->start();
}

void CloudWeather::AddConsumer()
{
    state->consumers.fetch_add(1);
    const auto shared = state;
    QMetaObject::invokeMethod(shared->worker, [shared] {
        if (shared->timer)
            shared->check();
        if (shared->gfs)
            shared->gfs->Check();
    }, Qt::QueuedConnection);
}

void CloudWeather::RemoveConsumer()
{
    if (state->consumers.fetch_sub(1) != 1)
        return;
    state->cancelled.store(true);
    const auto shared = state;
    QMetaObject::invokeMethod(shared->worker, [shared] {
        if (shared->timer)
            shared->pause();
        if (shared->gfs)
            shared->gfs->Pause();
    }, Qt::QueuedConnection);
}

CloudWeather::~CloudWeather()
{
    state->stopped.store(true);
    state->cancelled.store(true);
    state->latest.store({});
    state->latestGfs.store({});
    const auto shared = state;
    QMetaObject::invokeMethod(shared->worker, [shared] {
        if (shared->timer)
            shared->timer->stop();
        if (shared->deadline)
            shared->deadline->stop();
        if (shared->gfs)
            shared->gfs->Stop();
        if (shared->reply) {
            diagnostic("network cancelled on last consumer release");
            ProductIoPolicy::cancel(shared->reply, shared->worker);
        }
        QThread::currentThread()->quit();
    }, Qt::QueuedConnection);
    if (!shared->thread->wait(1500)) {
        diagnostic("worker shutdown exceeded expected bound; waiting for safe library unload");
        shared->thread->wait();
    }
    delete shared->thread;
}

std::shared_ptr<const CloudWeather::Frame> CloudWeather::Latest() const
{
    auto frame = state->latest.load();
    return frame && WeatherProductPolicy::fresh(frame->observedUtc) ? frame : nullptr;
}

std::shared_ptr<const GfsFrame> CloudWeather::LatestGfs() const
{
    auto frame = state->latestGfs.load();
    return frame && FreshGfsFrame(*frame) ? frame : nullptr;
}

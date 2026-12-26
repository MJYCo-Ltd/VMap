#include "WeatherProductPolicy.h"
#include "GfsForecast.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTimeZone>
#include <QTimer>
#include <cstdio>

namespace {
constexpr quint32 Magic = 0x56474653;
constexpr quint32 Version = 1;
constexpr quint32 ProfileMagic = 0x56475046;
constexpr quint32 ProfileVersion = 2;
constexpr qsizetype CellBytes = GfsFrame::Width * GfsFrame::Height * 12;
constexpr qint64 IndexLimit = ProductIoPolicy::GfsIndexDownload;
constexpr qint64 FieldLimit = ProductIoPolicy::GfsFieldDownload;
constexpr qint64 TransferLimit = ProductIoPolicy::GfsTotalDownload;
constexpr int CheckMilliseconds = 15 * 60 * 1000;

void diagnostic(const char* message)
{
    std::fprintf(stderr, "GFS weather: %s\n", message);
}

bool newer(const GfsFrame& candidate, const GfsFrame& current)
{
    return candidate.validUtc > current.validUtc ||
           (candidate.validUtc == current.validUtc && candidate.cycleUtc > current.cycleUtc);
}

bool sameTime(const GfsFrame& first, const GfsFrame& second)
{
    return first.cycleUtc == second.cycleUtc && first.validUtc == second.validUtc;
}

qint64 rangeBytes(const std::vector<GfsRange>& ranges, size_t count)
{
    if (ranges.size() != count)
        return -1;
    qint64 total = 0;
    for (const auto& range : ranges) {
        if (range.first < 0 || range.last < range.first ||
            range.last - range.first >= FieldLimit)
            return -1;
        total += range.last - range.first + 1;
        if (total > TransferLimit)
            return -1;
    }
    return total;
}

std::shared_ptr<const GfsFrame> readCache(const QString& path, bool profile = false,
                                          const GfsFrame* base = nullptr)
{
    auto frame = std::make_shared<GfsFrame>();
    std::array<qint64, 2> times{};
    auto& payload = profile ? frame->profile : frame->cells;
    if (!WeatherProductPolicy::readEnvelope(path, profile ? ProfileMagic : Magic,
            profile ? ProfileVersion : Version, times, payload,
            profile ? GfsFrame::ProfileBytes : CellBytes))
        return {};
    frame->cycleUtc = times[0];
    frame->validUtc = times[1];
    return FreshGfsFrame(*frame) && (!base || sameTime(*frame, *base)) ? frame : nullptr;
}

bool writeCache(const QString& path, const GfsFrame& frame, bool profile = false)
{
    const qsizetype bytes = profile ? GfsFrame::ProfileBytes : CellBytes;
    const auto& payload = profile ? frame.profile : frame.cells;
    if (path.isEmpty() || !FreshGfsFrame(frame) || payload.size() != bytes ||
        !QDir().mkpath(QFileInfo(path).absolutePath()))
        return false;
    QLockFile lock(path + ".lock");
    if (!lock.tryLock(0))
        return false;
    // A corrupt file cannot prevent replacement, even with newer header timestamps.
    // readCache closes its QFile before QSaveFile replaces the destination on Windows.
    const auto previous = readCache(path, profile);
    if (previous && !newer(frame, *previous))
        return true;
    return WeatherProductPolicy::writeEnvelope(path, profile ? ProfileMagic : Magic,
        profile ? ProfileVersion : Version, std::array{frame.cycleUtc, frame.validUtc}, payload);
}
}

bool FreshGfsFrame(const GfsFrame& frame)
{
    return WeatherProductPolicy::validGfsTime(frame.cycleUtc, frame.validUtc) &&
           WeatherProductPolicy::fresh(frame.validUtc);
}

struct GfsForecast::State
{
    QObject* worker;
    QNetworkAccessManager* network;
    QString path;
    bool offline;
    std::atomic_bool& cancelled;
    std::atomic<std::shared_ptr<const GfsFrame>>& latest;
    std::function<bool()> active;
    QTimer* timer = nullptr;
    QTimer* deadline = nullptr;
    QNetworkReply* reply = nullptr;
    qint64 nextCheckUtc = 0;
    qint64 cycleUtc = 0;
    qint64 validUtc = 0;
    qint64 transferred = 0;
    int cyclesBack = 0;
    bool indexRequest = false;
    bool invalidResponse = false;
    bool rangeValidated = false;
    bool timedOut = false;
    bool expiredReported = false;
    bool profileRequest = false;
    QByteArray response;
    QString objectUrl;
    std::vector<GfsRange> ranges;
    std::vector<GfsRange> profileRanges;
    size_t rangeIndex = 0;
    std::shared_ptr<GfsFrame> pending;
    std::unique_ptr<GfsProfileBuilder> profileBuilder;

    QString profilePath() const { return path.isEmpty() ? QString() : path + ".profile"; }

    void publish(std::shared_ptr<const GfsFrame> frame, bool online)
    {
        if (!frame || !FreshGfsFrame(*frame) || frame->cells.size() != CellBytes ||
            (online && (!active() || cancelled.load())))
            return;
        const auto current = latest.load();
        const bool upgrade = current && sameTime(*frame, *current) &&
                             current->profile.size() != GfsFrame::ProfileBytes &&
                             frame->profile.size() == GfsFrame::ProfileBytes;
        if (current && !newer(*frame, *current) && !upgrade)
            return;
        if (online && !upgrade && !writeCache(path, *frame))
            diagnostic("online forecast valid; cache update unavailable");
        if (online && frame->profile.size() == GfsFrame::ProfileBytes && !writeCache(profilePath(), *frame, true))
            std::fprintf(stderr, "GFS profile: online profile valid; cache update unavailable\n");
        if (online && (!active() || cancelled.load()))
            return;
        latest.store(frame);
        expiredReported = false;
        if (!upgrade)
            std::fprintf(stderr, "GFS weather: %s cycle %lld valid %lld\n",
                         online ? "online" : "cached", static_cast<long long>(frame->cycleUtc),
                         static_cast<long long>(frame->validUtc));
        if (frame->profile.size() == GfsFrame::ProfileBytes)
            std::fprintf(stderr, "GFS profile: %s cycle %lld valid %lld\n",
                         online ? "online" : "cached", static_cast<long long>(frame->cycleUtc),
                         static_cast<long long>(frame->validUtc));
    }

    void restoreProfile()
    {
        const auto current = latest.load();
        if (!current || current->profile.size() == GfsFrame::ProfileBytes)
            return;
        const auto cached = readCache(profilePath(), true, current.get());
        if (!cached)
            return;
        auto frame = std::make_shared<GfsFrame>(*current);
        frame->profile = cached->profile;
        publish(std::move(frame), false);
    }

    void schedule(bool failed)
    {
        deadline->stop();
        response.clear();
        pending.reset();
        profileBuilder.reset();
        ranges.clear();
        profileRanges.clear();
        const int interval = failed ? 120000 : CheckMilliseconds;
        nextCheckUtc = QDateTime::currentMSecsSinceEpoch() + interval;
        if (active())
            timer->start(interval);
        if (failed) {
            if (profileRequest)
                std::fprintf(stderr, "GFS profile: request/decode failed; retaining base forecast, retry in 2 minutes\n");
            else
                diagnostic("request/decode failed; retaining valid forecast, retry in 2 minutes");
        }
        profileRequest = false;
    }

    void beginProfile()
    {
        profileRequest = true;
        restoreProfile();
        const auto current = latest.load();
        if (!current || current->cycleUtc != cycleUtc || current->validUtc != validUtc) {
            schedule(false);
            return;
        }
        if (current->profile.size() == GfsFrame::ProfileBytes) {
            schedule(false);
            return;
        }
        const auto bytes = rangeBytes(profileRanges, 61);
        if (bytes < 0 || transferred + bytes > TransferLimit) {
            std::fprintf(stderr, "GFS profile: index invalid or missing required fields\n");
            schedule(true);
            return;
        }
        pending = std::make_shared<GfsFrame>(*current);
        profileBuilder = std::make_unique<GfsProfileBuilder>(cycleUtc, validUtc);
        ranges = std::move(profileRanges);
        rangeIndex = 0;
        request(false);
    }

    void request(bool isIndex)
    {
        if (!active() || cancelled.load())
            return;
        indexRequest = isIndex;
        invalidResponse = false;
        rangeValidated = false;
        response.clear();
        QNetworkRequest networkRequest(QUrl(objectUrl + (isIndex ? ".idx" : "")));
        ProductIoPolicy::configure(networkRequest, 30000, "VMap-GFS/1.0");
        if (!isIndex) {
            const auto& range = ranges[rangeIndex];
            networkRequest.setRawHeader("Range", "bytes=" + QByteArray::number(range.first) + '-' + QByteArray::number(range.last));
        }
        reply = network->get(networkRequest);
        reply->setReadBufferSize(256 * 1024);
        QObject::connect(reply, &QNetworkReply::metaDataChanged, worker, [this] {
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (indexRequest || status == 404)
                return;
            const auto& range = ranges[rangeIndex];
            const QRegularExpression pattern("^bytes (\\d+)-(\\d+)/(\\d+)$");
            const auto match = pattern.match(QString::fromLatin1(reply->rawHeader("Content-Range")));
            const auto length = reply->header(QNetworkRequest::ContentLengthHeader);
            if (status != 206 || !match.hasMatch() ||
                match.captured(1).toLongLong() != range.first ||
                match.captured(2).toLongLong() != range.last ||
                match.captured(3).toLongLong() <= range.last ||
                (length.isValid() && length.toLongLong() != range.last - range.first + 1)) {
                invalidResponse = true;
                ProductIoPolicy::abortLater(reply);
            } else {
                rangeValidated = true;
            }
        });
        QObject::connect(reply, &QIODevice::readyRead, worker, [this] {
            const qint64 limit = indexRequest ? IndexLimit : ranges[rangeIndex].last - ranges[rangeIndex].first + 1;
            if (!ProductIoPolicy::receive(reply, response, limit)) {
                invalidResponse = true;
                ProductIoPolicy::abortLater(reply);
                return;
            }

        });
        QObject::connect(reply, &QNetworkReply::finished, worker, [this] {
            auto finished = reply;
            reply = nullptr;
            const int status = finished->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            if (!indexRequest && !rangeValidated)
                invalidResponse = true;
            const bool ok = ProductIoPolicy::accepted(finished, indexRequest ? 200 : 206);
            if (!active() || cancelled.load()) {
                finished->deleteLater();
                response.clear();
                pending.reset();
                profileBuilder.reset();
                ranges.clear();
                profileRanges.clear();
                return;
            }
            const qint64 limit = indexRequest ? IndexLimit : ranges[rangeIndex].last - ranges[rangeIndex].first + 1;
            if (!ProductIoPolicy::receive(finished, response, limit)) invalidResponse = true;
            finished->deleteLater();
            // Anonymous S3 reads can report an unpublished key as 403 without ListBucket permission.
            if (indexRequest && (status == 404 || status == 403) && !timedOut && ++cyclesBack < 4) {
                cycleUtc -= 6 * 3600;
                requestIndex();
                return;
            }
            if (!ok || invalidResponse || timedOut) {
                std::fprintf(stderr, "%s: %s (HTTP %d)\n", profileRequest ? "GFS profile" : "GFS weather",
                             timedOut ? "total request timeout" : invalidResponse ? "response range/size invalid" : "network request failed", status);
                schedule(true);
                return;
            }
            if (indexRequest) {
                ranges = ParseGfsIndex(response, cycleUtc, validUtc);
                profileRanges = ParseGfsProfileIndex(response, cycleUtc, validUtc);
                response.clear();
                if (rangeBytes(ranges, 11) < 0) {
                    diagnostic("forecast index invalid or missing required fields");
                    schedule(true);
                    return;
                }
                const auto current = latest.load();
                GfsFrame candidate;
                candidate.cycleUtc = cycleUtc;
                candidate.validUtc = validUtc;
                if (current && !newer(candidate, *current)) {
                    if (sameTime(candidate, *current))
                        beginProfile();
                    else
                        schedule(false);
                    return;
                }
                pending = std::make_shared<GfsFrame>();
                pending->cycleUtc = cycleUtc;
                pending->validUtc = validUtc;
                pending->cells = QByteArray(CellBytes, '\0');
                rangeIndex = 0;
                request(false);
                return;
            }
            const auto& range = ranges[rangeIndex];
            transferred += response.size();
            const bool decoded = response.size() == range.last - range.first + 1 &&
                transferred <= TransferLimit &&
                (profileRequest ? profileBuilder->append(response, range.field, cancelled)
                                : DecodeGfsField(response, range.field, *pending, cancelled));
            response.clear();
            if (!active() || cancelled.load()) {
                pending.reset();
                profileBuilder.reset();
                ranges.clear();
                profileRanges.clear();
                return;
            }
            if (!decoded) {
                if (profileRequest)
                    std::fprintf(stderr, "GFS profile: GRIB2 field invalid or unsupported\n");
                else
                    diagnostic("GRIB2 field invalid or unsupported");
                schedule(true);
                return;
            }
            if (++rangeIndex < ranges.size()) {
                request(false);
                return;
            }
            if (profileRequest) {
                pending->profile = profileBuilder->finish(cancelled);
                if (!active() || cancelled.load()) {
                    pending.reset();
                    profileBuilder.reset();
                    ranges.clear();
                    return;
                }
                if (pending->profile.size() != GfsFrame::ProfileBytes) {
                    schedule(true);
                    return;
                }
                publish(std::move(pending), true);
                schedule(false);
            } else {
                // The immutable base becomes usable before any optional profile transfer.
                publish(std::move(pending), true);
                beginProfile();
            }
        });
    }

    void requestIndex()
    {
        const auto current = latest.load();
        GfsFrame candidate;
        candidate.cycleUtc = cycleUtc;
        candidate.validUtc = validUtc;
        if (current && !newer(candidate, *current) &&
            (!sameTime(candidate, *current) || current->profile.size() == GfsFrame::ProfileBytes)) {
            schedule(current->profile.size() != GfsFrame::ProfileBytes);
            return;
        }
        const auto cycle = QDateTime::fromSecsSinceEpoch(cycleUtc, QTimeZone::UTC);
        const auto hour = cycle.toString("HH");
        const auto forecast = QString::number((validUtc - cycleUtc) / 3600).rightJustified(3, '0');
        objectUrl = "https://noaa-gfs-bdp-pds.s3.amazonaws.com/gfs." + cycle.toString("yyyyMMdd") +
                    '/' + hour + "/atmos/gfs.t" + hour + "z.pgrb2.0p25.f" + forecast;
        request(true);
    }

    void check()
    {
        if (!active())
            return;
        auto current = latest.load();
        if (current && !FreshGfsFrame(*current)) {
            latest.store({});
            current.reset();
            if (!expiredReported) {
                diagnostic("forecast expired; using remaining cloud sources");
                expiredReported = true;
            }
        }
        if (offline || reply || cancelled.load())
            return;
        const auto remaining = nextCheckUtc - QDateTime::currentMSecsSinceEpoch();
        if (remaining > 0) {
            timer->start(int(qMin<qint64>(remaining, CheckMilliseconds)));
            return;
        }
        const auto now = QDateTime::currentSecsSinceEpoch();
        validUtc = now / 3600 * 3600;
        cycleUtc = (now - 3 * 3600) / (6 * 3600) * (6 * 3600);
        if (current && current->validUtc >= validUtc && current->cycleUtc >= cycleUtc) {
            if (current->profile.size() == GfsFrame::ProfileBytes) {
                schedule(false);
                return;
            }
            // Backfill the exact cached base without downloading its eleven fields again.
            cycleUtc = current->cycleUtc;
            validUtc = current->validUtc;
        }
        cyclesBack = 0;
        transferred = 0;
        timedOut = false;
        profileRequest = false;
        deadline->start(180000);
        requestIndex();
    }

    void stop()
    {
        timer->stop();
        deadline->stop();
        if (reply) {
            diagnostic("network cancelled; no active cloud consumers");
            ProductIoPolicy::cancel(reply, worker);
        }
        pending.reset();
        profileBuilder.reset();
        ranges.clear();
        profileRanges.clear();
        response.clear();
        profileRequest = false;
    }
};

GfsForecast::GfsForecast(QObject* worker, QNetworkAccessManager* network, const QString& path,
                         bool offline, std::atomic_bool& cancelled,
                         std::atomic<std::shared_ptr<const GfsFrame>>& latest,
                         std::function<bool()> active)
    : state(new State{worker, network, path.isEmpty() ? QString() : path + ".gfs",
                      offline, cancelled, latest, std::move(active)})
{
    auto* s = state.get();
    s->timer = new QTimer(worker);
    s->timer->setSingleShot(true);
    s->deadline = new QTimer(worker);
    s->deadline->setSingleShot(true);
    QObject::connect(s->timer, &QTimer::timeout, worker, [s] { s->check(); });
    QObject::connect(s->deadline, &QTimer::timeout, worker, [s] {
        s->timedOut = true;
        if (s->reply)
            ProductIoPolicy::abortLater(s->reply);
    });
    s->publish(readCache(s->path), false);
    s->restoreProfile();
    if (!s->latest.load())
        diagnostic("no valid cache; using remaining cloud sources");
    if (offline)
        diagnostic("offline mode; network disabled");
}

GfsForecast::~GfsForecast() = default;
void GfsForecast::Check() { state->check(); }
void GfsForecast::Pause() { if (!state->active()) state->stop(); }
void GfsForecast::Stop() { state->stop(); }

#include "WeatherProductPolicy.h"
#include "TiandituTiles.h"
#include "TiandituGround.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;

class PolicyReply final : public QNetworkReply
{
public:
    PolicyReply(const QUrl& url, int status, const QUrl& redirect = {})
    {
        setUrl(url);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
        if (!redirect.isEmpty())
            setAttribute(QNetworkRequest::RedirectionTargetAttribute, redirect);
    }
    int aborts = 0;
    QByteArray pending;
    void supply(const QByteArray& bytes, bool notify = true)
    {
        if (!isOpen()) open(QIODevice::ReadOnly | QIODevice::Unbuffered);
        pending.append(bytes);
        if (notify) emit readyRead();
    }
    void declared(qint64 length) { setHeader(QNetworkRequest::ContentLengthHeader, length); }
    void finish() { setFinished(true); emit finished(); }
    void abort() override { ++aborts; finish(); }
    qint64 bytesAvailable() const override { return pending.size() + QNetworkReply::bytesAvailable(); }
protected:
    qint64 readData(char* destination, qint64 maximum) override
    {
        const auto count = qMin(maximum, qint64(pending.size()));
        if (!count) return -1;
        std::copy_n(pending.constData(), count, destination);
        pending.remove(0, count);
        return count;
    }
};

QByteArray read(const QString& filename)
{
    QFile file(filename);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

bool cache(const QString& root, bool terrain, int x, int y, const QByteArray& bytes, int level = 6)
{
    const auto filename = QDir(root).filePath(QString("%1/%2/%3/%4.tile")
        .arg(terrain ? "elv_c" : "img_w").arg(level).arg(x).arg(y));
    if (!QDir().mkpath(QFileInfo(filename).absolutePath()))
        return false;
    QFile file(filename);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

struct Results
{
    explicit Results(int count) : bytes(count), calls(count) {}
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<QByteArray> bytes;
    std::vector<int> calls, order;
    int total = 0;
    bool workerOnly = true;
    bool threadFinished = false;

    void record(int index, QByteArray value)
    {
        std::lock_guard lock(mutex);
        bytes[index] = std::move(value);
        ++calls[index];
        order.push_back(index);
        ++total;
        workerOnly = workerOnly && QThread::currentThread() != QCoreApplication::instance()->thread();
        changed.notify_all();
    }
    bool wait(int count, std::chrono::milliseconds timeout = 5000ms)
    {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, timeout, [&] { return total >= count; });
    }
    bool once() const
    {
        for (int count : calls)
            if (count != 1)
                return false;
        return workerOnly;
    }
};

void request(const std::shared_ptr<TiandituTiles>& service, const std::shared_ptr<Results>& results,
             int index, bool terrain, int level, int x, int y)
{
    service->Request(terrain, level, x, y, [results, index](QByteArray bytes) {
        results->record(index, std::move(bytes));
    });
}

int height(const QByteArray& bytes, int x, int y)
{
    return qFromLittleEndian<qint16>(bytes.constData() + (y * 150 + x) * 2);
}

bool waitGround(const std::shared_ptr<TiandituGround>& ground)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while(!ground->Ready() && std::chrono::steady_clock::now() < deadline) QThread::msleep(2);
    return ground->Ready();
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    if (app.arguments().size() != 2) {
        std::fprintf(stderr, "usage: VMapTiandituCheck input-directory\n");
        return 2;
    }
    int failures = 0;
    const auto check = [&](bool ok, const char* label) {
        if (!ok) {
            ++failures;
            std::fprintf(stderr, "FAIL: %s\n", label);
        }
        return ok;
    };
    QTemporaryDir temporary;
    if (!check(temporary.isValid(), "isolated cache directory"))
        return 1;
    constexpr qint64 now = 1800000000;
    check(WeatherProductPolicy::fresh(now - 12 * 3600, now) &&
          !WeatherProductPolicy::fresh(now - 12 * 3600 - 1, now) &&
          WeatherProductPolicy::fresh(now + 300, now) &&
          !WeatherProductPolicy::fresh(now + 301, now) &&
          !WeatherProductPolicy::fresh(0, now) && !WeatherProductPolicy::fresh(-1, now),
          "weather freshness includes exactly twelve hours and five future minutes");
    constexpr qint64 cycle = 21600;
    check(WeatherProductPolicy::validGfsTime(cycle, cycle) &&
          WeatherProductPolicy::validGfsTime(cycle, cycle + 384 * 3600) &&
          !WeatherProductPolicy::validGfsTime(cycle, cycle + 385 * 3600) &&
          !WeatherProductPolicy::validGfsTime(cycle, cycle - 3600) &&
          !WeatherProductPolicy::validGfsTime(cycle + 1, cycle + 3600) &&
          !WeatherProductPolicy::validGfsTime(cycle, cycle + 1) &&
          !WeatherProductPolicy::validGfsTime(0, 3600),
          "GFS time contract includes analysis and 384h with aligned cycle and valid time");
    for (const char* environment : {"VMAP_TEST_CLOUD_CACHE", "VMAP_TEST_TIANDITU_DIR"}) {
        const bool wasSet = qEnvironmentVariableIsSet(environment);
        const auto original = qgetenv(environment);
        const QString fallback = temporary.filePath("default-cache");
        qunsetenv(environment);
        check(WeatherProductPolicy::cachePath(environment, fallback) == fallback,
              "unset cache override retains default");
        qputenv(environment, "");
        check(WeatherProductPolicy::cachePath(environment, fallback) == fallback,
              "empty cache override retains default");
        qputenv(environment, "relative/cache");
        check(WeatherProductPolicy::cachePath(environment, fallback).isEmpty(),
              "relative cache override disables disk caching");
        qputenv(environment, "D:relative-cache");
        check(WeatherProductPolicy::cachePath(environment, fallback).isEmpty(),
              "drive-relative cache override disables disk caching");
        const auto absolute = temporary.filePath("absolute-cache");
        qputenv(environment, absolute.toUtf8());
        check(WeatherProductPolicy::cachePath(environment, fallback) == absolute,
              "absolute cache override is preserved for file or directory caller");
        if (wasSet) qputenv(environment, original); else qunsetenv(environment);
    }
    // Frozen legacy-format bytes include the independent SHA-256 of header + "VMap".
    // Exercise production I/O in both directions; do not derive the expected bytes with its serializer.
    const auto envelopeCheck = [&]<size_t N>(quint32 magic, quint32 version,
            const std::array<qint64, N>& times, const char* hex) {
        const auto expected = QByteArray::fromHex(hex);
        const auto filename = temporary.filePath(QString("envelope-%1.bin").arg(magic));
        const auto fixture = [&](const QByteArray& bytes) {
            QFile file(filename);
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        std::array<qint64, N> loadedTimes{};
        QByteArray loaded;
        check(fixture(expected) && WeatherProductPolicy::readEnvelope(filename, magic, version,
                  loadedTimes, loaded, 4) && loadedTimes == times && loaded == "VMap",
              "weather envelope reads frozen legacy header and digest");
        check(WeatherProductPolicy::writeEnvelope(filename, magic, version, times, QByteArray("VMap")) &&
                  read(filename) == expected,
              "weather envelope writes byte-identical legacy file");
        auto corrupt = expected;
        corrupt[8] = char(quint8(corrupt[8]) ^ 1);
        check(fixture(corrupt) && !WeatherProductPolicy::readEnvelope(filename, magic, version,
                  loadedTimes, loaded, 4), "weather envelope authenticates timestamps");
        corrupt = expected;
        corrupt[corrupt.size() - 1] = '!';
        check(fixture(corrupt) && !WeatherProductPolicy::readEnvelope(filename, magic, version,
                  loadedTimes, loaded, 4), "weather envelope authenticates payload");
        check(fixture(expected.chopped(1)) && !WeatherProductPolicy::readEnvelope(filename, magic, version,
                  loadedTimes, loaded, 4), "weather envelope rejects truncated file");
        check(fixture(expected + 'x') && !WeatherProductPolicy::readEnvelope(filename, magic, version,
                  loadedTimes, loaded, 4), "weather envelope rejects trailing bytes");
        check(fixture(expected) && !WeatherProductPolicy::readEnvelope(filename, magic, version + 1,
                  loadedTimes, loaded, 4), "weather envelope rejects unsupported version");
        check(!WeatherProductPolicy::readEnvelope(filename, magic + 1, version,
                  loadedTimes, loaded, 4), "weather envelope rejects wrong product");
        check(!WeatherProductPolicy::readEnvelope(filename, magic, version,
                  loadedTimes, loaded, 5), "weather envelope rejects wrong payload size");
    };
    envelopeCheck(0x56434c44, 1, std::array<qint64, 1>{25200},
        "56434c4400000001000000000000627000000004f96b5db06cc669d67969ad2fd20b1ccab8a21280ee1eff9c0b388bc6cebc555a564d6170");
    envelopeCheck(0x56474653, 1, std::array<qint64, 2>{21600, 25200},
        "56474653000000010000000000005460000000000000627000000004cc14e5a01561a660af3e96d27b0ac55cb0cb61b5ffdd8526d23f0e695e65c354564d6170");
    envelopeCheck(0x56475046, 2, std::array<qint64, 2>{21600, 25200},
        "56475046000000020000000000005460000000000000627000000004992425e6a2e971bc03927ea357c41fc5e0eff3eff41dea3de55b903047cc7301564d6170");

    QObject receiver;
    auto* cancelling = new PolicyReply(QUrl("https://example.invalid/tile"), 200);
    QNetworkReply* identity = cancelling;
    int completions = 0;
    QObject::connect(cancelling, &QNetworkReply::finished, &receiver, [&] { ++completions; });
    ProductIoPolicy::cancel(identity, &receiver);
    check(!identity && completions == 0, "cancel removes identity and disconnects synchronous finished");
    QByteArray boundary("1234");
    PolicyReply closed(QUrl("https://example.invalid/tile"), 200);
    check(ProductIoPolicy::receive(&closed, boundary, 4) && boundary == "1234" &&
          !ProductIoPolicy::receive(&closed, boundary, 3), "receive accepts exact limit and rejects accumulated overflow");
    PolicyReply streamed(QUrl("https://example.invalid/tile"), 200);
    QByteArray received;
    bool streamOk = true;
    int streamFinishes = 0;
    QObject::connect(&streamed, &QIODevice::readyRead, &receiver, [&] {
        streamOk &= ProductIoPolicy::receive(&streamed, received, 4);
    });
    QObject::connect(&streamed, &QNetworkReply::finished, &receiver, [&] {
        ++streamFinishes;
        streamOk &= ProductIoPolicy::receive(&streamed, received, 4);
    });
    streamed.supply("12");
    streamed.supply("34", false);
    streamed.finish();
    check(streamOk && received == "1234" && streamFinishes == 1,
          "readyRead and finished-only tail share exact-size budget");
    PolicyReply declaredLarge(QUrl("https://example.invalid/tile"), 200);
    declaredLarge.declared(5);
    QByteArray declaredBytes;
    declaredLarge.supply("x", false);
    check(!ProductIoPolicy::receive(&declaredLarge, declaredBytes, 4) && declaredBytes.isEmpty(),
          "declared oversized response rejected before read");
    PolicyReply accumulated(QUrl("https://example.invalid/tile"), 200);
    QByteArray accumulatedBytes;
    accumulated.supply("123", false);
    check(ProductIoPolicy::receive(&accumulated, accumulatedBytes, 4), "first chunk fits receive budget");
    accumulated.supply("45", false);
    check(!ProductIoPolicy::receive(&accumulated, accumulatedBytes, 4) && accumulatedBytes == "123",
          "later chunk exceeding cumulative budget is not appended");
    PolicyReply deferred(QUrl("https://example.invalid/tile"), 200);
    int deferredFinishes = 0;
    QObject::connect(&deferred, &QNetworkReply::finished, &receiver, [&] { ++deferredFinishes; });
    ProductIoPolicy::abortLater(&deferred);
    ProductIoPolicy::abortLater(&deferred);
    check(deferred.aborts == 0 && deferredFinishes == 0, "deferred abort does not reenter caller stack");
    QCoreApplication::processEvents();
    check(deferred.aborts == 1 && deferredFinishes == 1, "queued duplicate abort completes only once");
    PolicyReply completed(QUrl("https://example.invalid/tile"), 200);
    int normalFinishes = 0;
    QObject::connect(&completed, &QNetworkReply::finished, &receiver, [&] { ++normalFinishes; });
    ProductIoPolicy::abortLater(&completed);
    completed.finish();
    QCoreApplication::processEvents();
    check(completed.aborts == 0 && normalFinishes == 1, "normal completion suppresses pending abort");
    auto* late = new PolicyReply(QUrl("https://example.invalid/tile"), 200);
    QNetworkReply* lateIdentity = late;
    int lateFinishes = 0;
    QObject::connect(late, &QNetworkReply::finished, &receiver, [&] { ++lateFinishes; });
    ProductIoPolicy::abortLater(late);
    ProductIoPolicy::cancel(lateIdentity, &receiver);
    QCoreApplication::processEvents();
    check(!lateIdentity && lateFinishes == 0, "cancel disconnects completion and queued late abort stays silent");
    const QString policyFile = temporary.filePath("atomic.bin");
    check(ProductIoPolicy::save(policyFile, "old") && read(policyFile) == "old",
          "atomic cache initial write");
    check(ProductIoPolicy::save(policyFile, "replacement") && read(policyFile) == "replacement",
          "atomic cache replaces complete payload");
    check(!ProductIoPolicy::writeAtomic(policyFile, [](QSaveFile& file) {
              file.write("partial");
              return false;
          }) && read(policyFile) == "replacement", "failed payload cancels atomic replacement");
    check(!ProductIoPolicy::save(temporary.path(), "invalid") && read(policyFile) == "replacement",
          "failed cache write preserves valid destination");
    PolicyReply secure(QUrl("https://example.invalid/tile"), 200);
    PolicyReply redirect(QUrl("https://example.invalid/tile"), 200, QUrl("https://example.invalid/other"));
    PolicyReply insecure(QUrl("http://example.invalid/tile"), 200);
    PolicyReply redirectStatus(QUrl("https://example.invalid/tile"), 302);
    check(ProductIoPolicy::accepted(&secure, 200) && !ProductIoPolicy::accepted(&redirect, 200) &&
          !ProductIoPolicy::accepted(&insecure, 200) && !ProductIoPolicy::accepted(&redirectStatus, 200),
          "shared transport accepts HTTPS success and refuses redirects/downgrades");
    QNetworkRequest policyRequest(QUrl("https://example.invalid/tile"));
    ProductIoPolicy::configure(policyRequest, 15000, "VMap-Tianditu/1.0");
    check(policyRequest.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt() == QNetworkRequest::ManualRedirectPolicy &&
          policyRequest.transferTimeout() == 15000 && policyRequest.rawHeader("User-Agent") == "VMap-Tianditu/1.0",
          "shared request policy preserves deadline and product identity");
    qputenv("VMAP_TEST_TIANDITU_DIR", temporary.path().toUtf8());
    qputenv("VMAP_TEST_TIANDITU_OFFLINE", "1");
    qputenv("VMAP_TEST_TIANDITU_DISABLE", "0");

    const QDir samples(app.arguments()[1]);
    const auto center = read(samples.filePath("elev-6-52-10.tile"));
    const auto west = read(samples.filePath("elev-6-51-10.tile"));
    const auto north = read(samples.filePath("elev-6-52-9.tile"));
    const auto imagery = read(samples.filePath("img.tile"));
    if (!check(!center.isEmpty() && !west.isEmpty() && !north.isEmpty() && !imagery.isEmpty(),
               "public real-world samples available"))
        return 1;
    check(cache(temporary.path(), true, 52, 10, center), "cache center terrain");
    check(cache(temporary.path(), true, 51, 10, west), "cache west terrain");
    check(cache(temporary.path(), true, 52, 9, north), "cache north terrain");
    check(cache(temporary.path(), false, 53, 25, imagery), "cache real imagery");

    auto service = TiandituTiles::Acquire();
    check(service == TiandituTiles::Acquire(), "process-wide shared service");
    auto valid = std::make_shared<Results>(6);
    request(service, valid, 0, true, 6, 52, 10);
    request(service, valid, 1, true, 6, 51, 10);
    request(service, valid, 2, true, 6, 52, 9);
    request(service, valid, 3, false, 6, 53, 25);
    request(service, valid, 4, true, 6, 52, 10);
    request(service, valid, 5, false, 6, 53, 25);
    check(!valid->wait(1, 100ms), "no tile response before Start");
    auto retired = std::make_shared<Results>(1);
    service->Request(false, 6, 53, 25, [retired](QByteArray bytes) {
        retired->record(0, std::move(bytes));
    }, [accepted = false]() mutable {
        // A live scene at acceptance, retired before the next cancellation pass.
        return std::exchange(accepted, true);
    });
    check(retired->wait(1) && retired->bytes[0].isEmpty() && !valid->wait(1, 0ms),
          "pre-start retirement releases the overlay while leaving shared consumers pending");
    service->Start();
    service->Start();
    check(valid->wait(6), "started requests finish within deadline");
    service.reset();
    check(retired->once(), "retired overlay is not completed again after Start");
    check(valid->once(), "duplicates each complete exactly once on worker");
    const bool terrainReady = check(valid->bytes[0].size() == 45000 && valid->bytes[1].size() == 45000 &&
                                   valid->bytes[2].size() == 45000, "terrain decoded lengths");
    if (terrainReady) {
        check(height(valid->bytes[0], 0, 0) == 339 && height(valid->bytes[0], 149, 0) == 19 &&
              height(valid->bytes[0], 0, 149) == 59 && height(valid->bytes[0], 149, 149) == 1028,
              "known real terrain corner heights and little-endian orientation");
        bool continuous = true;
        for (int i = 0; i < 150; ++i)
            continuous = continuous && height(valid->bytes[0], 0, i) == height(valid->bytes[1], 149, i) &&
                         height(valid->bytes[0], i, 0) == height(valid->bytes[2], i, 149);
        check(continuous, "all adjacent north and west terrain edge samples agree");
    }
    check(valid->bytes[0] == valid->bytes[4] && valid->bytes[3] == valid->bytes[5], "duplicate payload equality");
    check(valid->bytes[3] == imagery && QImage::fromData(valid->bytes[3]).size() == QSize(256, 256),
          "real compressed imagery retained and decodes to 256 square");

    auto corrupt = center;
    corrupt[corrupt.size() - 1] = char(corrupt.back() ^ 1);
    const std::vector<QByteArray> invalidTerrain{
        {}, "<html>unavailable</html>", center.chopped(1), corrupt,
        qCompress(QByteArray(45002, '\0')).mid(4), qCompress(QByteArray(44998, '\0')).mid(4),
        center + QByteArray("trailing"), QByteArray(45000, '\0')};
    for (int i = 0; i < int(invalidTerrain.size()); ++i)
        check(cache(temporary.path(), true, i, 10, invalidTerrain[i]), "cache invalid terrain fixture");
    check(cache(temporary.path(), false, 0, 25, imagery.first(100)), "cache truncated image");
    QImage small(128, 128, QImage::Format_RGB32);
    small.fill(Qt::blue);
    QByteArray smallPng;
    QBuffer imageBuffer(&smallPng);
    imageBuffer.open(QIODevice::WriteOnly);
    check(small.save(&imageBuffer, "PNG"), "create wrong-size image fixture");
    check(cache(temporary.path(), false, 1, 25, smallPng), "cache wrong-size image");
    const int badCount = int(invalidTerrain.size()) + 2 + 8;
    auto bad = std::make_shared<Results>(badCount);
    service = TiandituTiles::Acquire();
    int at = 0;
    for (int i = 0; i < int(invalidTerrain.size()); ++i)
        request(service, bad, at++, true, 6, i, 10);
    request(service, bad, at++, false, 6, 0, 25);
    request(service, bad, at++, false, 6, 1, 25);
    request(service, bad, at++, true, 0, 0, 0);
    request(service, bad, at++, true, 15, 0, 0);
    request(service, bad, at++, false, 19, 0, 0);
    request(service, bad, at++, true, 6, -1, 10);
    request(service, bad, at++, true, 6, 64, 10);
    request(service, bad, at++, true, 6, 52, 32);
    request(service, bad, at++, false, 6, 53, 64);
    request(service, bad, at++, true, 6, 63, 31); // Valid identity, missing cache.
    service->Start();
    check(bad->wait(badCount), "invalid and missing cache requests complete");
    service.reset();
    check(bad->once(), "invalid inputs each complete exactly once on worker");
    for (const auto& bytes : bad->bytes)
        check(bytes.isEmpty(), "invalid zlib, image, grid or missing data rejected");

    // LOD selection is based on the same real viewport inputs as the renderer.
    const double fov = 1.0471975511965976;
    auto prior = TiandituGround::Levels(20000, 40, fov, 720);
    check(prior.first == 12 && prior.second == 8, "20 km selects native 12/8 target");
    check(TiandituGround::Levels(19500, 40, fov, 720, prior.first, prior.second) == prior,
          "height jitter retains existing LOD inside hysteresis band");
    for(double clearance : {8000.0, 3000.0, 1000.0, 100.0, 1.0}) {
        const auto next = TiandituGround::Levels(clearance, 40, fov, 720);
        check(next.first >= prior.first && next.second >= prior.second, "closer ground never lowers target detail");
        prior = next;
    }
    check(prior == std::pair<int, int>{18, 12}, "nearest supported imagery/terrain caps are 18/12");
    check(TiandituGround::Levels(3000, 40, 2.0, 720).first < TiandituGround::Levels(3000, 40, fov, 720).first,
          "wider field of view reduces unnecessary imagery LOD");
    check(TiandituGround::Levels(3000, 40, fov, 1440).first > TiandituGround::Levels(3000, 40, fov, 720).first,
          "larger viewport requests real extra detail");

    // Only true L3 ancestors exist. Their quadrants and linear height field
    // distinguish exact child subregions from stretching a whole parent tile.
    QImage quadrants(256, 256, QImage::Format_RGBA8888);
    for(int y = 0; y < 256; ++y)
        for(int x = 0; x < 256; ++x)
            quadrants.setPixelColor(x, y, y < 128 ? (x < 128 ? Qt::red : Qt::green)
                                                : (x < 128 ? Qt::blue : Qt::yellow));
    QByteArray parentPng;
    QBuffer parentBuffer(&parentPng);
    parentBuffer.open(QIODevice::WriteOnly);
    check(quadrants.save(&parentBuffer, "PNG"), "encode ancestor quadrant image");
    QByteArray slope(45000, Qt::Uninitialized);
    for(int y = 0; y < 150; ++y)
        for(int x = 0; x < 150; ++x)
            qToLittleEndian<qint16>(qint16(100 + 2*x + 3*y), reinterpret_cast<uchar*>(slope.data()) + (y*150+x)*2);
    for(int x : {7, 0}) {
        check(cache(temporary.path(), true, x, 2, qCompress(slope).mid(4), 3), "cache date-line terrain ancestor");
    }
    for(int x : {6, 7, 0, 1})
        for(int y : {2, 3, 4, 5})
            check(cache(temporary.path(), false, x, y, parentPng, 3), "cache fine-atlas date-line imagery ancestors");
    service = TiandituTiles::Acquire();
    auto ground = TiandituGround::Request(service, 170, -10, true, 4, 4);
    check(!ground->Ready(), "ground fallback remains gated until service Start");
    service->Start();
    if(check(waitGround(ground), "missing children finish by real ancestor fallback")) {
        check(ground->ImageLevel() == 4 && ground->TerrainLevel() == 4 &&
              ground->EffectiveImageLevel() == 3 && ground->EffectiveTerrainLevel() == 3,
              "requested LOD and actual parent resolution remain distinct");
        float u{}, v{};
        const bool coordinates = ground->ImageCoordinates(170, -10, u, v);
        check(coordinates && ground->Image().pixelColor(int(u * ground->Image().width()), int(v * ground->Image().height())) == QColor(Qt::green),
              "ancestor imagery uses correct northeast child subrectangle");
        check(ground->Image().size() == QSize(1536, 1536), "fine imagery atlas is bounded to six tiles per side");
        // Check all four edges 2.49 projected tiles from an arbitrarily offset
        // eye. These positions were beyond the old four-tile fine footprint.
        const double centerY = (1.0 - std::asinh(std::tan(-10.0 * 3.14159265358979323846 / 180.0))
            / 3.14159265358979323846) * 8.0;
        const auto latitudeAt = [](double tileY)
        {
            return std::atan(std::sinh(3.14159265358979323846 * (1.0 - tileY / 8.0)))
                * 180.0 / 3.14159265358979323846;
        };
        for(double delta : {-2.49, 2.49}) {
            check(ground->ImageCoordinates(170.0 + delta * 22.5, -10, u, v) && u > 0 && u < 1,
                  "fine imagery covers both horizontal edges without coarse fallback");
            check(ground->ImageCoordinates(170, latitudeAt(centerY + delta), u, v) && v > 0 && v < 1,
                  "fine imagery covers both vertical edges without coarse fallback");
        }
        check(!ground->Covers(170.0 + 1.01 * 22.5, -10),
              "moving beyond central tile starts prefetch before fine margin falls below 2.5 tiles");
        check(std::abs(ground->Height(170, -10, 0) - 431.111111) < 0.01,
              "ancestor heights sample exact geographic subregion with 149 intervals");
        check(ground->Covers(179.8, -10) && ground->Covers(-180.2, -10), "camera safe margin crosses date line");
        float wrappedU{}, wrappedV{};
        check(ground->ImageCoordinates(179.8, -10, u, v) &&
              ground->ImageCoordinates(-180.2, -10, wrappedU, wrappedV) &&
              std::abs(u-wrappedU) < 1e-6 && std::abs(v-wrappedV) < 1e-6,
              "ancestor image UV wraps identically across equivalent date-line longitudes");
        check(std::abs(ground->Height(179.8, -10, 0) - ground->Height(-180.2, -10, 0)) < 0.01,
              "ancestor height lookup wraps across date line");
        check(ground->Height(0, 0, 123) == 123, "outside native coverage preserves local DEM fallback");
        auto same = TiandituGround::Request(service, 170.001, -10, true, 4, 4);
        check(waitGround(same) && same->TerrainRevision() == ground->TerrainRevision(),
              "small imagery movement retains stable identity of unchanged terrain");
        const TiandituView forward{100, 10, -170, -10, 3};
        auto separated=TiandituGround::Request(service,170,-10,true,4,4,forward);
        if(check(waitGround(separated),"separate view imagery completes from real cached ancestors")) {
            const auto snapshot=separated->Snapshot();
            check(snapshot && snapshot==separated->Snapshot() && separated->Owns(snapshot) && !ground->Owns(snapshot),
                  "immutable snapshot identity is stable and scoped to its request");
            check(snapshot && snapshot->Longitude()==170 && snapshot->Latitude()==-10 &&
                  snapshot->View().fineLon==100 && snapshot->View().coarseLon==-170 &&
                  snapshot->TerrainRevision()==ground->TerrainRevision(),
                  "moving imagery centres leaves eye terrain and its geometry identity unchanged");
            check(snapshot && snapshot->EffectiveImageLevel()==3 && snapshot->ImageCoordinates(100,10,u,v) &&
                  !snapshot->ImageCoordinates(170,-10,u,v) && snapshot->ImageCoordinates(-170,-10,u,v,true),
                  "fine and overview imagery use independent centres and source levels");
            auto wrapped=forward;wrapped.coarseLon+=360;
            check(separated->Covers(170,-10,forward) && separated->Covers(170,-10,wrapped),
                  "independent image coverage handles equivalent date-line centres");
            auto rotated=forward;rotated.fineLon=-100;
            check(!separated->Covers(170,-10,rotated),
                  "rotation can invalidate visible imagery without moving the eye");
            auto rotatedGround=TiandituGround::Request(service,170,-10,true,4,4,rotated);
            check(waitGround(rotatedGround) && rotatedGround->TerrainRevision()==separated->TerrainRevision() &&
                  !rotatedGround->Owns(snapshot),
                  "rotation replaces request ownership while retaining eye geometry identity");
            auto overview=forward;overview.overviewTerrainLevel=3;
            auto visibleTerrain=TiandituGround::Request(service,170,-10,true,4,4,overview);
            check(waitGround(visibleTerrain) && visibleTerrain->TerrainBounds()==ground->TerrainBounds() &&
                  visibleTerrain->TerrainBounds(true)[0] < -180 && visibleTerrain->EffectiveTerrainLevel(true)==3,
                  "view terrain uses its own centre and level while fine eye terrain stays fixed");
            check(std::abs(visibleTerrain->Height(170,-10,0)-ground->Height(170,-10,0))<0.01 &&
                  std::abs(visibleTerrain->Height(-170,-10,0)-visibleTerrain->Height(190,-10,0))<0.01,
                  "separate terrain centre preserves fine eye height and wraps outer samples");
            auto turnedOverview=overview;turnedOverview.coarseLon=40;
            check(!visibleTerrain->Covers(170,-10,turnedOverview),
                  "turning invalidates outer terrain coverage with an unchanged eye");
            std::weak_ptr<TiandituGround> lifetime=separated;
            separated.reset();
            check(lifetime.expired() && snapshot && snapshot->ImageCoordinates(100,10,u,v),
                  "retained snapshot stays usable without retaining its cancelled request");
        }
        auto changedSlope = slope;
        qToLittleEndian<qint16>(999, reinterpret_cast<uchar*>(changedSlope.data()));
        check(cache(temporary.path(), true, 7, 2, qCompress(changedSlope).mid(4), 3),
              "replace one ancestor sample without changing tile identity");
        auto changed = TiandituGround::Request(service, 170, -10, true, 4, 4);
        check(waitGround(changed) && changed->TerrainRevision() != ground->TerrainRevision(),
              "terrain content changes invalidate geometry identity");
        auto coarse = TiandituGround::Request(service, 170, -10, true, 14, 10);
        check(waitGround(coarse) && !coarse->Image(true).isNull() && coarse->TerrainBounds(true)[2] > coarse->TerrainBounds(true)[0],
              "near-ground batch publishes independent bounded coarse coverage");
        check(coarse->Image(true).size() == QSize(1024, 1024), "coarse imagery remains four by four tiles");
        check(ground->Image(true).isNull() && ground->TerrainBounds(true) == std::array<double,4>{},
              "wide mid-altitude footprint avoids redundant coarse batch");
        // The fine L17 footprint is tiny compared with the visible L10
        // overview. Real L14 cache tiles must fill the gap outside fine UVs.
        for(int level: {14,10}) {
            const int count=1<<level;
            const int left=int(std::floor((170.0+180.0)/360.0*count+0.5))-2;
            const int top=int(std::floor(centerY*(count/16.0)+0.5))-2;
            for(int y=0;y<4;++y)
                for(int x=0;x<4;++x)
                    check(cache(temporary.path(),false,left+x,top+y,parentPng,level),
                          "cache independent middle and overview image fixtures");
        }
        auto horizon=TiandituGround::Request(service,170,-10,true,17,4,{170,-10,170,-10,10});
        if(check(waitGround(horizon),"large visible imagery gap completes through shared tile channel")) {
            const auto snapshot=horizon->Snapshot();
            int middleSource=0,coarseSource=0;
            check(snapshot && snapshot->ImageLevel(2)==14 && snapshot->Image(2).size()==QSize(1024,1024) &&
                  !snapshot->ImageCoordinates(170.02,-10,u,v) &&
                  snapshot->ImageCoordinates(170.02,-10,u,v,2,&middleSource) && middleSource==14 &&
                  snapshot->ImageCoordinates(170.02,-10,u,v,true,&coarseSource) && coarseSource==10,
                  "middle imagery retains true L14 detail between L17 fine and L10 overview footprints");
            check(snapshot && snapshot->TerrainRevision()==horizon->TerrainRevision() && horizon->Owns(snapshot),
                  "middle imagery shares immutable publication and leaves terrain identity intact");
        }
        auto smallGap=TiandituGround::Request(service,170,-10,true,17,4,{170,-10,170,-10,13});
        check(waitGround(smallGap) && smallGap->ImageLevel(2)==0 && smallGap->Image(2).isNull() &&
              smallGap->TerrainRevision()==horizon->TerrainRevision(),
              "four-level imagery gap keeps the original two-layer behavior");
    }
    auto cancelledConsumer = std::make_shared<Results>(2);
    service->Request(true, 6, 52, 10, [cancelledConsumer](QByteArray bytes) {
        cancelledConsumer->record(0, std::move(bytes));
    }, [] { return true; });
    request(service, cancelledConsumer, 1, true, 6, 52, 10);
    check(cancelledConsumer->wait(2) && cancelledConsumer->once() &&
          cancelledConsumer->bytes[0].isEmpty() && cancelledConsumer->bytes[1].size() == 45000,
          "cancelled consumer completes once without cancelling shared live consumer");
    const auto placeholder = read(samples.filePath("placeholder.tile"));
    if(!placeholder.isEmpty()) {
        check(cache(temporary.path(), false, 2, 25, placeholder), "cache real no-imagery placeholder");
        auto rejected = std::make_shared<Results>(1);
        request(service, rejected, 0, false, 6, 2, 25);
        check(rejected->wait(1) && rejected->once() && rejected->bytes[0].isEmpty(),
              "real DataServer no-imagery JPEG is rejected from cache");
    }
    ground.reset();
    service.reset();

    // Real cache reads exercise the shared queue, not a mock of its policy.
    // Promotion must apply to a tile already queued by another consumer, and
    // retirement must restore its surviving background consumer's priority.
    bool priorityFixtures = true;
    for(int x=0;x<=20;++x)
        priorityFixtures &= cache(temporary.path(),false,x,20,imagery);
    check(priorityFixtures,"cache scheduling fixtures");
    service=TiandituTiles::Acquire();
    auto ordered=std::make_shared<Results>(23);
    const auto prioritized=[&](int index,int x,TiandituTiles::Priority priority,std::function<bool()> cancelled={})
    {
        service->Request(false,6,x,20,[ordered,index](QByteArray bytes) {ordered->record(index,std::move(bytes));},
            std::move(cancelled),priority);
    };
    prioritized(0,0,TiandituTiles::Priority::Background);
    prioritized(1,1,TiandituTiles::Priority::Foreground);
    prioritized(2,2,TiandituTiles::Priority::Background);
    prioritized(3,2,TiandituTiles::Priority::Critical);
    prioritized(4,3,TiandituTiles::Priority::Background);
    // Cancellation is already effective when Start admits the cache work.
    prioritized(5,3,TiandituTiles::Priority::Critical,[] {return true;});
    prioritized(6,4,TiandituTiles::Priority::Foreground);
    for(int i=7;i<23;++i) prioritized(i,i-2,TiandituTiles::Priority::Critical);
    service->Start();
    if(check(ordered->wait(23) && ordered->once(),"three priorities each deliver once from real cache"))
    {
        const auto position=[&](int index) {return std::find(ordered->order.begin(),ordered->order.end(),index)-ordered->order.begin();};
        check(position(2)<position(1) && position(3)<position(1),
              "merged centre request promotes an existing background tile ahead of old foreground work");
        check(position(1)<position(6) && position(7)<position(8),"each live priority retains FIFO order");
        check(position(1)<=6 && position(0)<=10 && position(0)<position(22),
              "sustained centre traffic yields bounded slots to ordinary foreground and background");
        check(position(1)<position(4) && ordered->bytes[4]==imagery && ordered->bytes[5].isEmpty(),
              "retired critical consumer downgrades shared tile without cancelling its live background consumer");
        check(ordered->bytes[2]==imagery && ordered->bytes[3]==imagery,
              "promoted shared tile retains both live consumers");
    }
    service.reset();

    // Fill both limits before retirement. The replacement batch contains one
    // old tile and one new tile, so capacity cleanup must retain shared work
    // without letting empty old entries reject the new view's centre.
    check(cache(temporary.path(),false,10,1,imagery),"cache saturated-queue shared replacement");
    service=TiandituTiles::Acquire();
    auto expired=std::make_shared<std::atomic<bool>>(false);
    auto saturated=std::make_shared<Results>(1024);
    for(int i=0;i<1024;++i)
        service->Request(false,6,(i/4)%64,(i/4)/64,[saturated,i](QByteArray bytes) {saturated->record(i,std::move(bytes));},
            [expired] {return expired->load();});
    auto admitted=std::make_shared<Results>(1);
    service->Request(false,0,0,0,[admitted](QByteArray bytes) {admitted->record(0,std::move(bytes));});
    check(admitted->wait(1),"saturated pre-start batch has reached the worker");
    expired->store(true);
    auto replacements=std::make_shared<Results>(2);
    for(int i=0;i<2;++i)
        service->Request(false,6,i?53:10,i?25:1,[replacements,i](QByteArray bytes) {replacements->record(i,std::move(bytes));},
            {},TiandituTiles::Priority::Critical);
    service->Start();
    check(replacements->wait(2) && replacements->once() && replacements->bytes[0]==imagery && replacements->bytes[1]==imagery,
          "new and shared centres survive simultaneous pending/callback capacity retirement");
    check(saturated->wait(1024) && saturated->once() &&
          std::all_of(saturated->bytes.begin(),saturated->bytes.end(),[](const QByteArray& bytes) {return bytes.isEmpty();}),
          "saturated expired consumers complete once without stealing replacement results");
    service.reset();

    // A complete warm near-ground batch must publish its useful L17 centre
    // while the outer tiles are still pending, before a whole-batch CPU build.
    bool warmFixtures=true;
    for(int level:{17,14})
    {
        const int half=(1<<level)/2,side=level==17?6:4;
        for(int y=half-side/2;y<half+side/2;++y)
            for(int x=half-side/2;x<half+side/2;++x)
                warmFixtures &= cache(temporary.path(),false,x,y,imagery,level);
    }
    for(int level:{12,10})
    {
        const int x=(1<<level)/2,y=(1<<level)/4;
        for(int dy=-1;dy<=1;++dy)
            for(int dx=-1;dx<=1;++dx)
                warmFixtures &= cache(temporary.path(),true,x+dx,y+dy,center,level);
    }
    check(warmFixtures,"cache complete near-ground batch");
    service=TiandituTiles::Acquire();
    auto warmGround=TiandituGround::Request(service,0,0,true,17,12);
    auto publication=std::make_shared<Results>(1);
    service->Request(false,17,65536,65536,[warmGround,publication](QByteArray bytes)
    {
        QTimer::singleShot(0,[warmGround,publication,valid=!bytes.isEmpty()]
        {
            const auto snapshot=warmGround->Snapshot();
            const bool usable=valid && snapshot && warmGround->Owns(snapshot)
                && snapshot->EffectiveImageLevel()==17 && snapshot->EffectiveTerrainLevel()==12
                && !snapshot->Ready() && snapshot->ImageryCount()<52;
            publication->record(0,usable?QByteArray("centre"):QByteArray());
        });
    },{},TiandituTiles::Priority::Critical);
    service->Start();
    check(publication->wait(1) && publication->once() && publication->bytes[0]=="centre",
          "warm batch publishes real centre imagery and eye terrain before outer completion");
    const auto firstWarm=warmGround->Snapshot();
    check(waitGround(warmGround) && warmGround->ImageryCount()==52 && warmGround->TerrainCount()==18 &&
          warmGround->EffectiveImageLevel()==17 && warmGround->EffectiveTerrainLevel()==12,
          "progressive warm publication retains final full-quality coverage");
    check(firstWarm && warmGround->Owns(firstWarm) && firstWarm->EffectiveImageLevel()==17,
          "first usable centre remains an immutable snapshot of its generation");
    const auto fullWarm=warmGround->Snapshot();
    bool missingNeighbours=true;
    for(int level:{12,10})
    {
        const int x=(1<<level)/2,y=(1<<level)/4;
        for(int dy=-1;dy<=1;++dy)
            for(int dx=-1;dx<=1;++dx)
                if(level!=12 || dx || dy)
                    missingNeighbours &= cache(temporary.path(),true,x+dx,y+dy,QByteArray("unavailable"),level);
    }
    check(missingNeighbours,"remove terrain neighbours to exercise unavailable replacement reads");
    const TiandituView shiftedImage{0.002,0,0,0,14};
    auto retained=TiandituGround::Request(service,0,0,true,17,12,shiftedImage,fullWarm,firstWarm);
    auto retainedPublication=std::make_shared<Results>(1);
    service->Request(false,17,65536,65536,[retained,fullWarm,retainedPublication](QByteArray bytes)
    {
        QTimer::singleShot(0,[retained,fullWarm,retainedPublication,valid=!bytes.isEmpty()]
        {
            const auto snapshot=retained->Snapshot();
            const bool completeTerrain=valid && fullWarm && snapshot && retained->Owns(snapshot)
                && !fullWarm->Owns(snapshot) && !snapshot->Ready()
                && snapshot->EffectiveImageLevel()==17 && snapshot->TerrainCount()==18
                && snapshot->TerrainRevision()==fullWarm->TerrainRevision();
            retainedPublication->record(0,completeTerrain?QByteArray("retained"):QByteArray());
        });
    },{},TiandituTiles::Priority::Critical);
    check(retainedPublication->wait(1) && retainedPublication->once() && retainedPublication->bytes[0]=="retained",
          "new centre publishes before missing neighbours finish while retaining every displayed height tile");
    check(fullWarm && waitGround(retained) && retained->TerrainCount()==18 && retained->TerrainRevision()==fullWarm->TerrainRevision(),
          "unavailable/fresh shared reads neither erase retained terrain nor count it twice");
    check(fullWarm && fullWarm->TerrainCount()==18 && fullWarm->EffectiveImageLevel()==17,
          "retaining terrain does not mutate or retain ownership of the old request snapshot");
    // The new overview can use the same L12 tile identities as the old fine
    // partition even though its former overview was L10. Match identities,
    // not layer numbers, and retain the complete 3x3 surface in both layers.
    auto repartitioned=shiftedImage;repartitioned.overviewTerrainLevel=12;
    auto sharedTerrain=TiandituGround::Request(service,0,0,true,17,12,repartitioned,fullWarm);
    check(fullWarm && waitGround(sharedTerrain) && sharedTerrain->TerrainCount()==18 &&
          sharedTerrain->EffectiveTerrainLevel()==12 && sharedTerrain->EffectiveTerrainLevel(true)==12 &&
          std::abs(sharedTerrain->Height(0,0,-1000)-fullWarm->Height(0,0,-1000))<0.001,
          "fine/overview repartition reuses the same real height tiles without a temporary surface downgrade");
    auto updatedCentre=valid->bytes[0];
    qToLittleEndian<qint16>(999,reinterpret_cast<uchar*>(updatedCentre.data()));
    check(cache(temporary.path(),true,2048,1024,qCompress(updatedCentre).mid(4),12),"cache a fresh changed retained height tile");
    auto refreshedTerrain=TiandituGround::Request(service,0,0,true,17,12,shiftedImage,fullWarm);
    check(fullWarm && waitGround(refreshedTerrain) && refreshedTerrain->TerrainCount()==18 &&
          refreshedTerrain->TerrainRevision()!=fullWarm->TerrainRevision() &&
          std::abs(refreshedTerrain->Height(0,0,-1000)-999)<0.001,
          "fresh changed content updates retained terrain identity without requiring tile-count growth");
    refreshedTerrain.reset();retained.reset();sharedTerrain.reset();warmGround.reset();
    service.reset();

    qputenv("VMAP_TEST_TIANDITU_DISABLE", "1");
    service = TiandituTiles::Acquire();
    auto disabled = std::make_shared<Results>(1);
    request(service, disabled, 0, true, 6, 52, 10);
    service->Start();
    check(disabled->wait(1), "disabled source request completes");
    service.reset();
    check(disabled->once() && disabled->bytes[0].isEmpty(), "disabled source yields no cached or remote data");
    qputenv("VMAP_TEST_TIANDITU_DISABLE", "0");

    auto cancelled = std::make_shared<Results>(64);
    service = TiandituTiles::Acquire();
    for (int i = 0; i < 64; ++i)
        request(service, cancelled, i, true, 6, 52, 10);
    service.reset(); // No Start: last release must drain pending callbacks and join.
    check(cancelled->wait(64) && cancelled->once(), "last release cancels all pre-start requests once");
    for (const auto& bytes : cancelled->bytes)
        check(bytes.isEmpty(), "cancelled request returns empty bytes");

    auto selfRelease = std::make_shared<Results>(1);
    service = TiandituTiles::Acquire();
    service->Request(true, 6, 52, 10, [&service, selfRelease](QByteArray bytes) {
        QObject::connect(QThread::currentThread(), &QThread::finished, [selfRelease] {
            std::lock_guard lock(selfRelease->mutex);
            selfRelease->threadFinished = true;
            selfRelease->changed.notify_all();
        });
        service.reset(); // Exercise destruction from the callback thread without self-join.
        selfRelease->record(0, std::move(bytes));
    });
    service->Start();
    check(selfRelease->wait(1), "callback can release last service owner");
    {
        std::unique_lock lock(selfRelease->mutex);
        check(selfRelease->changed.wait_for(lock, 5000ms, [&] { return selfRelease->threadFinished; }),
              "worker exits after last owner releases inside callback");
    }
    check(selfRelease->once() && selfRelease->bytes[0].size() == 45000, "self-release callback delivers once");
    app.processEvents();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

    std::printf("Tianditu offline checks: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

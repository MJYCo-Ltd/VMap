#include <ISceneCore.h>
#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapObserver.h>
#include <Plot/Map/IMapPoint.h>
#include <Plot/Map/IMapLocation.h>
#include <Plot/Map/IMapCoverImage.h>
#include <Plot/Map/ProjectTerrain.h>
#include <Plot/Map/WaterVolumes.h>
#include <Plot/SceneShape/ILabel.h>
#include <Ability/IFlashAbility.h>
#include <SceneGraph/IViewPort.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QDir>
#include <QImage>
#include <QColor>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>
#include <QDebug>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <functional>
#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

namespace
{
std::atomic<int> failedRequests{}, staleResults{};
std::atomic<int> timeoutFailures{};
std::atomic_bool replaceReady{}, replacementDone{};
std::atomic_bool delayNextRequest{};
IMap* supersedingMap{};
QtMessageHandler previousHandler{};
std::function<void(const QString&)> benchFrame;
std::atomic<int> benchInfoProbes{};
void ObserveMessages(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if(message.startsWith("VMap match bench "))
    {
        if(type == QtInfoMsg && message.startsWith("VMap match bench probe:")) ++benchInfoProbes;
        if(message.startsWith("VMap match bench frame:") && benchFrame) benchFrame(message);
        // The previous/default Qt handler may send info only to the debugger.
        // Persist raw diagnostics on stderr independently of that destination.
        std::fprintf(stderr, "%s\n", qPrintable(message));
        return;
    }
    if(message.startsWith("Map request failed:")) failedRequests.fetch_add(1);
    if(message.startsWith("Map request failed:") && message.contains("map load timed out")) timeoutFailures.fetch_add(1);
    if(message.startsWith("Ignored stale map completion:")) staleResults.fetch_add(1);
    if(message.startsWith("Map request started:") && delayNextRequest.exchange(false))
    {
        // The explicit lifecycle mode exercises the real 30-second deadline.
        // Only this render-thread request waits; the UI continues dispatching.
        QThread::msleep(30200);
    }
    if(message.startsWith("Map candidate ready:") && replaceReady.exchange(false, std::memory_order_acq_rel))
    {
        // Deterministically deliver a newer UI request after the renderer has
        // completed a candidate and before its next-frame business handoff.
        QMetaObject::invokeMethod(QCoreApplication::instance(), [map = supersedingMap]
        {
            map->ChangeMapType(MAP_2D);
            replacementDone.store(true, std::memory_order_release);
        }, Qt::QueuedConnection);
        QElapsedTimer deadline;
        deadline.start();
        while(!replacementDone.load(std::memory_order_acquire) && deadline.elapsed() < 1000) QThread::msleep(1);
    }
    if(previousHandler) previousHandler(type, context, message);
    else std::fprintf(stderr, "%s\n", qPrintable(message));
}

bool Wait(const std::function<bool()>& ready, int timeout = 15000)
{
    QElapsedTimer elapsed;
    elapsed.start();
    while(elapsed.elapsed() < timeout)
    {
        QApplication::processEvents(QEventLoop::AllEvents, 10);
        if(ready()) return true;
        QThread::msleep(5);
    }
    return ready();
}

struct Images : IViewPortMessageObserver
{
    std::atomic<int> frames{}, magenta{}, cyan{}, yellow{}, blue{};
    std::mutex imageMutex;
    QImage image;
    int imageFrame{}, imageMagenta{}, imageCyan{}, imageYellow{}, imageBlue{};
    void CaptureImage(const RGBAData* data) override
    {
        int m = 0, c = 0, y = 0, b = 0;
        if(data)
            for(size_t pixel = 0; pixel < data->ByteSize(); pixel += 4)
            {
                const auto* rgba = data->pRGBAData + pixel;
                m += rgba[0] > 120 && rgba[2] > 120 && rgba[1] < 100;
                c += rgba[1] > 120 && rgba[2] > 120 && rgba[0] < 100;
                y += rgba[0] > 120 && rgba[1] > 120 && rgba[2] < 100;
                b += rgba[2] > 120 && rgba[0] < 100 && rgba[1] < 100;
            }
        magenta.store(m);
        cyan.store(c);
        yellow.store(y);
        blue.store(b);
        {
            std::lock_guard lock(imageMutex);
            image = data && data->ByteSize() ? QImage(data->pRGBAData, data->unWidth, data->unHeight,
                data->unWidth * 4, QImage::Format_RGBA8888).copy() : QImage{};
            if(data && data->bFlipVertically) image = image.mirrored(false, true);
            imageFrame = frames.load() + 1;
            imageMagenta = m;
            imageCyan = c;
            imageYellow = y;
            imageBlue = b;
        }
        frames.fetch_add(1, std::memory_order_release);
    }
    void Report(const char* stage, bool passed)
    {
        const auto captureDirectory = qEnvironmentVariable("VMAP_TEST_WORLD_CAPTURE_DIR");
        const bool diagnostics = qEnvironmentVariableIsSet("VMAP_TEST_SCENE_DIAGNOSTICS") || !captureDirectory.isEmpty();
        if(passed && !diagnostics) return;
        std::lock_guard lock(imageMutex);
        std::fprintf(stderr, "Map world capture: %s %s frame=%d size=%dx%d magenta=%d cyan=%d yellow=%d blue=%d\n",
            stage, passed ? "PASS" : "FAIL", imageFrame, image.width(), image.height(),
            imageMagenta, imageCyan, imageYellow, imageBlue);
        if(!captureDirectory.isEmpty())
        {
            const QDir directory(captureDirectory);
            const auto path = directory.filePath(QString::fromLatin1(stage) + ".png");
            const bool saved = directory.exists() && !image.isNull() && image.save(path, "PNG");
            std::fprintf(stderr, "Map world representative image: %s %s\n", saved ? "saved" : "not saved", qPrintable(path));
        }
    }
};

struct MapEvents : IMapMessageObserver
{
    IMap* map{};
    QThread* ui{};
    std::atomic_bool wrongThread{};
    std::vector<MapType> types;
    void MapTypeChanged(MapType type) override
    {
        if(QThread::currentThread() != ui)
        {
            wrongThread.store(true);
            return;
        }
        // A notification may reenter reads and subscriptions without map locks.
        map->GetMapType();
        map->GetMapLayers();
        types.push_back(type);
    }
};

// This is a separate opt-in run of the real custom-scene rendering path. The
// per-frame message arrives after presentation; move the public view for the
// next frame, so phase boundaries do not depend on UI timer scheduling.
int MatchBench(ISceneGraphManager* manager)
{
    auto* category = QLoggingCategory::defaultCategory();
    const bool infoEnabled = category->isInfoEnabled();
    category->setEnabled(QtInfoMsg, true);
    const auto restoreInfo = qScopeGuard([&] { category->setEnabled(QtInfoMsg, infoEnabled); });
    qInfo("VMap match bench probe: QtInfoMsg delivery");
    std::fprintf(stderr, "VMap match bench handler: info_probe_received=%d\n", benchInfoProbes.load());
    QTemporaryDir resources;
    QImage icon(8, 8, QImage::Format_RGBA8888);
    icon.fill(QColor(255, 0, 255));
    const auto path = resources.filePath("match-icon.png");
    if(!resources.isValid() || !icon.save(path, "PNG")) return 2;
    auto* scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_USER);
    if(!scene || scene->GetMap()) return 2;
    const auto cleanup = qScopeGuard([&] { if(scene) manager->DeleteSceneGraph(scene); benchFrame = {}; });
    for(int i = 0; i < 1000; ++i)
    {
        auto* point = dynamic_cast<IMapPoint*>(scene->GetPlot()->CreateSceneNode("IMapPoint"));
        if(!point) return 2;
        point->SetTerrainType(IMapSceneNode::ABSOLUTE_TERRAIN);
        point->GetDrawPoint()->SetMultPos({{(i % 40 - 19.5) * 0.00042, (i / 40 - 12.0) * 0.00042, 8000.0}});
        point->GetDrawPoint()->SetPointSize(9.0f);
        point->GetDrawPoint()->SetColor({1.0f, 1.0f, 1.0f, 1.0f});
        point->GetDrawPoint()->SetImage(path.toStdString());
        if(!scene->GetRoot()->AddSceneNode(point)) return 2;
    }
    for(int i = 0; i < 36; ++i)
    {
        auto* label = dynamic_cast<ILabel*>(scene->GetPlot()->CreateSceneNode("ILabel"));
        if(!label) return 2;
        label->SetPos({(i % 6 - 2.5) * 0.0024, (i / 6 - 2.5) * 0.0015, 8100.0});
        label->SetText("B" + std::to_string(i));
        label->SetFontSize(16.0f);
        label->SetFontFillColor({0.0f, 1.0f, 1.0f, 1.0f});
        if(!scene->GetRoot()->AddSceneNode(label)) return 2;
    }
    auto* group = scene->GetPlot()->CreateSceneGroup(STANDARD_GROUP);
    auto* marker = dynamic_cast<IMapPoint*>(scene->GetPlot()->CreateSceneNode("IMapPoint"));
    if(!group || !marker) return 2;
    group->AlwasOnTop(true);
    marker->SetTerrainType(IMapSceneNode::ABSOLUTE_TERRAIN);
    marker->GetDrawPoint()->SetMultPos({{0.0, 0.0, 8200.0}});
    marker->GetDrawPoint()->SetPointSize(28.0f);
    marker->GetDrawPoint()->SetColor({1.0f, 1.0f, 0.0f, 1.0f});
    if(!group->AddSceneNode(marker) || !scene->GetRoot()->AddSceneNode(group)) return 2;
    qputenv("VMAP_TEST_MATCH_BENCH_GROUP", QByteArray::number(
        static_cast<qulonglong>(reinterpret_cast<std::uintptr_t>(static_cast<ISceneNode*>(group)))));
    SceneViewPoint home;
    home.stPos = {0.0, 0.0, 8000.0};
    home.fDistance = 3000.0f;
    home.fElev = 90.0f;
    auto* view = scene->GetMainWindow()->GetMainViewPoint();
    auto* window = scene->GetMainWindow()->ToWidget();
    scene->GetMainWindow()->SetFrameRate(60);
    view->SetViewPoint(home, 0);
    window->setFixedSize(720, 520);
    window->setWindowTitle("VMapWorldCheck match bench");
    window->show();
    Images images;
    view->SubMessage(&images);
    view->BeginCapture();
    struct Sample
    {
        unsigned long long frame{}, children{}, requests{}, labels{}, records{}, textures{}, compiles{}, compileTotal{}, textureTotal{}, labelTotal{};
        double match{}, constrain{}, cpu{};
    };
    std::vector<Sample> samples;
    samples.reserve(360);
    std::atomic_bool ready{}, done{};
    std::atomic<unsigned long long> receivedFrames{}, parsedFrames{}, presentedFrames{}, textureTotal{}, labelTotal{};
    unsigned long long first{};
    benchFrame = [&](const QString& message)
    {
        ++receivedFrames;
        Sample sample;
        const auto bytes = message.toLatin1();
        if(std::sscanf(bytes.constData(), "VMap match bench frame: %llu match_us=%lf constrain_us=%lf cpu_us=%lf children=%llu requests=%llu label_quads=%llu top_records=%llu texture_quads=%llu compile=%llu compile_total=%llu texture_total=%llu label_total=%llu",
            &sample.frame, &sample.match, &sample.constrain, &sample.cpu, &sample.children,
            &sample.requests, &sample.labels, &sample.records, &sample.textures, &sample.compiles,
            &sample.compileTotal, &sample.textureTotal, &sample.labelTotal) != 13) return;
        ++parsedFrames;
        textureTotal.store(sample.textureTotal);
        labelTotal.store(sample.labelTotal);
        presentedFrames.store(sample.frame);
        if(done.load()) return;
        if(first == 0 && sample.frame >= 240 && ready.load())
        {
            first = sample.frame + 1;
            std::fprintf(stderr, "VMap match bench stage: static first=%llu last=%llu\n", first, first + 179);
            return;
        }
        if(first == 0 || sample.frame < first) return;
        samples.push_back(sample);
        if(samples.size() == 180)
            std::fprintf(stderr, "VMap match bench stage: moving first=%llu last=%llu\n", first + 180, first + 359);
        if(samples.size() >= 180 && samples.size() < 360)
        {
            auto moving = home;
            moving.stPos.dX = (samples.size() - 179) * 0.000015;
            view->SetViewPoint(moving, 0);
        }
        if(samples.size() == 360) done.store(true, std::memory_order_release);
    };
    std::fprintf(stderr, "VMap match bench fixture: icons=1000 labels=36 top_groups=1 size=720x520 warmup_min=240 static=180 moving=180 offline=1\n");
    scene->Run();
    struct IconVisibility { int frame{-1}, pixels{}, patches{}; } icons;
    const auto visibleIcons = [&]
    {
        std::lock_guard lock(images.imageMutex);
        if(icons.frame == images.imageFrame) return icons.patches;
        icons = {images.imageFrame, 0, 0};
        const auto& image = images.image;
        const int width = image.width(), height = image.height();
        std::vector<unsigned char> pink(width * height);
        for(int y = 0; y < height; ++y)
            for(int x = 0; x < width; ++x)
            {
                const auto color = image.pixelColor(x, y);
                // PBR lighting makes the magenta PNG pale pink. Keep both a
                // bright red/blue bias and the real grid's small patch shape;
                // cyan labels, the yellow sphere and background do not qualify.
                const bool hit = color.red() > 180 && color.blue() > 180 &&
                    std::min(color.red(), color.blue()) - color.green() >= 4;
                pink[y * width + x] = hit;
                icons.pixels += hit;
            }
        std::vector<int> pending;
        pending.reserve(196);
        for(int origin = 0; origin < width * height; ++origin)
        {
            if(!pink[origin]) continue;
            pending.assign(1, origin);
            pink[origin] = 0;
            int minX = width, maxX = 0, minY = height, maxY = 0;
            for(size_t i = 0; i < pending.size(); ++i)
            {
                const int x = pending[i] % width, y = pending[i] / width;
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minY = std::min(minY, y); maxY = std::max(maxY, y);
                const int neighbors[] = {x > 0 ? pending[i] - 1 : -1, x + 1 < width ? pending[i] + 1 : -1,
                    y > 0 ? pending[i] - width : -1, y + 1 < height ? pending[i] + width : -1};
                for(const int next : neighbors)
                    if(next >= 0 && pink[next]) { pink[next] = 0; pending.push_back(next); }
            }
            const int patchWidth = maxX - minX + 1, patchHeight = maxY - minY + 1;
            if(pending.size() >= 16 && pending.size() <= 196 && patchWidth >= 4 && patchWidth <= 16 && patchHeight >= 4 && patchHeight <= 16)
                ++icons.patches;
        }
        return icons.patches;
    };
    const bool loaded = Wait([&] { return presentedFrames.load() >= 240 && images.frames.load() > 2 && visibleIcons() >= 850 &&
        images.cyan.load() > 100 && images.yellow.load() > 20 && textureTotal.load() >= 1000 && labelTotal.load() >= 36; }, 15000);
    visibleIcons();
    std::fprintf(stderr, "VMap match bench readiness: loaded=%d received=%llu parsed=%llu presented=%llu texture_total=%llu label_total=%llu icon_patches=%d icon_pixels=%d capture_frame=%d\n",
        loaded, receivedFrames.load(), parsedFrames.load(), presentedFrames.load(), textureTotal.load(), labelTotal.load(), icons.patches, icons.pixels, icons.frame);
    const auto centroid = [&]
    {
        std::lock_guard lock(images.imageMutex);
        double x = 0, count = 0;
        for(int row = 0; row < images.image.height(); ++row)
            for(int col = 0; col < images.image.width(); ++col)
            {
                const auto pixel = images.image.pixelColor(col, row);
                if(pixel.green() > 120 && pixel.blue() > 120 && pixel.red() < 100) { x += col; ++count; }
            }
        return count > 0 ? x / count : -1.0;
    };
    const double initialX = centroid();
    images.Report("match-bench-warmup", loaded);
    view->EndCapture();
    ready.store(loaded, std::memory_order_release);
    const bool measured = loaded && Wait([&] { return done.load(std::memory_order_acquire); }, 120000);
    const int before = images.frames.load();
    view->BeginCapture();
    const bool visible = measured && Wait([&] { return images.frames.load() > before + 2 && visibleIcons() >= 850 &&
        images.cyan.load() > 100 && images.yellow.load() > 20; });
    visibleIcons();
    const double finalX = centroid();
    view->EndCapture();
    view->UnSubMessage(&images);
    images.Report("match-bench-final", visible);
    // Joining the render worker publishes the complete samples vector.
    manager->DeleteSceneGraph(scene);
    benchFrame = {};
    const bool incremental = qEnvironmentVariableIntValue("VMAP_TEST_MATCH_INCREMENTAL") == 1;
    bool continuous = measured && samples.size() == 360;
    for(size_t i = 0; i < samples.size(); ++i)
        continuous = continuous && samples[i].frame == first + i;
    bool incrementalPassed = continuous;
    if(measured)
        for(int phase = 0; phase < 2; ++phase)
        {
            double sumMatch = 0, sumConstrain = 0, sumCpu = 0;
            unsigned long long children = 0, requests = 0, labels = 0, records = 0, compiles = 0;
            int badRecordFrames = 0, badLabelFrames = 0, badCompileFrames = 0;
            std::vector<double> matches, cpus;
            for(int i = phase * 180; i < (phase + 1) * 180; ++i)
            {
                const auto& s = samples[i];
                sumMatch += s.match; sumConstrain += s.constrain; sumCpu += s.cpu;
                children += s.children; requests += s.requests; labels += s.labels; records += s.records; compiles += s.compiles;
                badRecordFrames += s.records != 1;
                badLabelFrames += s.labels != 0;
                badCompileFrames += s.compiles != 0;
                matches.push_back(s.match); cpus.push_back(s.cpu);
            }
            std::sort(matches.begin(), matches.end());
            std::sort(cpus.begin(), cpus.end());
            std::fprintf(stderr, "VMap match bench summary: stage=%s n=180 first=%llu last=%llu match_mean_us=%.3f match_p95_us=%.3f constrain_mean_us=%.3f cpu_mean_us=%.3f cpu_p95_us=%.3f children=%llu requests=%llu label_quads=%llu top_records=%llu compile=%llu\n",
                phase ? "moving" : "static", samples[phase * 180].frame, samples[phase * 180 + 179].frame,
                sumMatch / 180, matches[170], sumConstrain / 180, sumCpu / 180, cpus[170], children, requests, labels, records, compiles);
            if(incremental)
            {
                const bool passed = badRecordFrames == 0 && badLabelFrames == 0 && badCompileFrames == 0 &&
                    children < 1000ULL * 180 && requests < 180;
                incrementalPassed = incrementalPassed && passed;
                std::fprintf(stderr, "VMap match bench incremental: stage=%s %s bad_top_record_frames=%d bad_label_quad_frames=%d bad_compile_frames=%d children=%llu children_limit_exclusive=180000 requests=%llu requests_limit_exclusive=180\n",
                    phase ? "moving" : "static", passed ? "PASS" : "FAIL", badRecordFrames, badLabelFrames, badCompileFrames, children, requests);
            }
        }
    const bool moved = visible && initialX >= 0 && finalX >= 0 && std::abs(finalX - initialX) > 5.0;
    const bool passed = loaded && measured && continuous && moved && (!incremental || incrementalPassed);
    std::fprintf(stderr, "VMap match bench result: %s loaded=%d measured=%d visible=%d moved=%d cyan_initial_x=%.3f cyan_final_x=%.3f received=%llu parsed=%llu presented=%llu texture_total=%llu label_total=%llu icon_patches=%d icon_pixels=%d info_probe_received=%d continuous=%d incremental=%d incremental_passed=%d\n",
        passed ? "PASS" : "FAIL", loaded, measured, visible, moved, initialX, finalX,
        receivedFrames.load(), parsedFrames.load(), presentedFrames.load(), textureTotal.load(), labelTotal.load(), icons.patches, icons.pixels, benchInfoProbes.load(), continuous, incremental, incremental && incrementalPassed);
    return passed ? 0 : 1;
}

// Exercise the public engineering source through a real native map window.
// The central hole changes only the mesh topology, never the camera or layers.
int ProjectTerrainWindowCheck(ISceneGraphManager* manager)
{
    int failures = 0;
    const auto check = [&](bool ok, const char* stage)
    {
        std::fprintf(stderr, "Map project terrain: %s %s\n", ok ? "PASS" : "FAIL", stage);
        if(!ok) ++failures;
    };
    auto* scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    auto* map = scene ? scene->GetMap() : nullptr;
    check(map != nullptr, "default 3D engineering window fixture");
    if(!map) { if(scene) manager->DeleteSceneGraph(scene); return failures; }
    const auto cleanup = qScopeGuard([&] { manager->DeleteSceneGraph(scene); });
    map->UpdateDate(61119.17); // Keep survey lighting independent of the local clock.
    constexpr double longitude = 121.125, latitude = 31.25;
    VMapTerrain::Grid grid;
    grid.metadata = {"world-check-civil-survey", 1, "EPSG:4326", "WGS84_ELLIPSOID_METRE", "world-check-civil-project"};
    grid.columns = grid.rows = 161;
    grid.longitudeStep = grid.latitudeStep = 0.000025; // Approximately 2.4 x 2.8 m.
    grid.westCenter = longitude - 80 * grid.longitudeStep;
    grid.southCenter = latitude - 80 * grid.latitudeStep;
    grid.noData = -9999.0;
    grid.elevations.assign(std::size_t(grid.columns) * grid.rows, -25.0);
    QTemporaryDir resources;
    const auto path = resources.filePath("civil-survey.asc");
    QFile raster(path);
    QByteArray ascii = "ncols 161\nnrows 161\nxllcenter " + QByteArray::number(grid.westCenter, 'f', 10) +
        "\nyllcenter " + QByteArray::number(grid.southCenter, 'f', 10) +
        "\ncellsize 0.000025\nNODATA_value -9999\n";
    for(unsigned row = 0; row < grid.rows; ++row)
    {
        for(unsigned col = 0; col < grid.columns; ++col) ascii += "-25 ";
        ascii += '\n';
    }
    const bool written = resources.isValid() && raster.open(QIODevice::WriteOnly) && raster.write(ascii) == ascii.size();
    raster.close();
    std::string error;
    const bool loaded = written && VMapTerrain::LoadAsciiGrid(map, path.toStdString(), grid.metadata, &error);
    check(loaded, "load a temporary signed civil ASCII survey through the public importer");
    if(!loaded) { std::fprintf(stderr, "Map project terrain source error: %s\n", error.c_str()); return failures; }
    const auto layers = map->GetMapLayers();
    SceneViewPoint home;
    home.stPos = {longitude, latitude, -25.0};
    home.fDistance = 300.0f;
    home.fElev = 90.0f;
    auto* view = scene->GetMainWindow()->GetMainViewPoint();
    auto* window = scene->GetMainWindow()->ToWidget();
    view->SetViewPoint(home, 0);
    window->setFixedSize(720, 520);
    window->setWindowTitle("VMapWorldCheck civil engineering terrain");
    window->show();
    Images images;
    view->SubMessage(&images);
    view->BeginCapture();
    const auto stopCapture = qScopeGuard([&] { view->EndCapture(); view->UnSubMessage(&images); });
    scene->Run();
    const auto snapshot = [&]
    {
        std::lock_guard lock(images.imageMutex);
        return images.image.copy();
    };
    const auto difference = [](const QImage& a, const QImage& b, bool center)
    {
        if(a.isNull() || a.size() != b.size()) return -1.0;
        const int x0 = center ? a.width() / 2 : a.width() / 4;
        const int y0 = a.height() / 2;
        double sum = 0;
        for(int y = y0 - 12; y < y0 + 12; ++y)
            for(int x = x0 - 12; x < x0 + 12; ++x)
            {
                const auto ca = a.pixelColor(x, y), cb = b.pixelColor(x, y);
                sum += std::abs(ca.red() - cb.red()) + std::abs(ca.green() - cb.green()) + std::abs(ca.blue() - cb.blue());
            }
        return sum / (24 * 24 * 3);
    };
    const auto pick = [&](ScenePos& position)
    {
        int x = int(window->width() * window->devicePixelRatioF() / 2);
        int y = int(window->height() * window->devicePixelRatioF() / 2);
        return map->ConvertCoord(x, y, position, 0);
    };
    const auto validPick = [&](double height, std::uint64_t version)
    {
        ScenePos position;
        if(!pick(position)) return false;
        const auto sample = VMapTerrain::Query(map, position.dX, position.dY);
        return sample.status == VMapTerrain::Status::Valid && sample.metadata.sourceId == grid.metadata.sourceId &&
            sample.metadata.version == version && std::abs(sample.height - height) < 0.02 &&
            std::abs(position.dZ - sample.height) < 0.02 && std::abs(position.dX - longitude) < 0.00001 &&
            std::abs(position.dY - latitude) < 0.00001;
    };
    const auto holePick = [&]
    {
        ScenePos position;
        return VMapTerrain::Query(map, longitude, latitude).status == VMapTerrain::Status::NoData && !pick(position);
    };
    // Require several distinct presented frames after every mutation. This
    // prevents a single transitional false pick from passing a hole assertion.
    const auto frameCheck = [&](const char* stage, const std::function<bool()>& expected)
    {
        const int initial = images.frames.load();
        int observed = initial, stable = 0;
        const bool passed = Wait([&]
        {
            const int frame = images.frames.load();
            if(frame <= initial + 3 || frame == observed) return false;
            observed = frame;
            stable = expected() ? stable + 1 : 0;
            return stable >= 3;
        });
        images.Report(stage, passed);
        check(passed, stage);
        return passed;
    };
    const auto replace = [&](double height, bool hole)
    {
        ++grid.metadata.version;
        std::fill(grid.elevations.begin(), grid.elevations.end(), height);
        if(hole)
            for(unsigned row = 68; row <= 92; ++row)
                for(unsigned col = 68; col <= 92; ++col)
                    grid.elevations[std::size_t(row) * grid.columns + col] = *grid.noData;
        const bool accepted = VMapTerrain::SetGrid(map, grid, &error);
        check(accepted, "replace authoritative source without modifying map layers or camera");
        if(!accepted) std::fprintf(stderr, "Map project terrain source error: %s\n", error.c_str());
        check(map->GetMapLayers() == layers, "engineering source replacement preserves map layers");
    };
    frameCheck("civil-3d-negative-height", [&] { return validPick(-25.0, 1); });
    frameCheck("civil-3d-negative-height-projects-to-center", [&]
    {
        ScenePos position{longitude, latitude, -25.0};
        int x = -123, y = -456;
        return map->ConvertCoord(x, y, position, 1) &&
            std::abs(x - window->width() * window->devicePixelRatioF() / 2) < 3.0 &&
            std::abs(y - window->height() * window->devicePixelRatioF() / 2) < 3.0;
    });
    replace(0.0, false);
    frameCheck("civil-3d-real-zero", [&] { return validPick(0.0, grid.metadata.version); });
    const auto solid = snapshot();
    replace(0.0, true);
    frameCheck("civil-3d-nodata-hole", holePick);
    frameCheck("civil-nodata-height-rejected-with-screen-output-preserved", [&]
    {
        const auto sample = VMapTerrain::Query(map, longitude, latitude);
        ScenePos position{longitude, latitude, sample.height};
        int x = -123, y = -456;
        return sample.status == VMapTerrain::Status::NoData && std::isnan(sample.height) &&
            !map->ConvertCoord(x, y, position, 1) && x == -123 && y == -456;
    });
    frameCheck("civil-3d-hole-visible-neighbor-unchanged", [&]
    {
        const auto current = snapshot();
        const double center = difference(solid, current, true), neighbor = difference(solid, current, false);
        return center > 8.0 && neighbor >= 0 && center > neighbor * 3 + 2;
    });
    const auto bareHole = snapshot();
    replace(0.0, false);
    frameCheck("civil-3d-solid-restored", [&]
    {
        return validPick(0.0, grid.metadata.version) && difference(solid, snapshot(), true) < 3.0;
    });

    auto* cover = dynamic_cast<IMapCoverImage*>(scene->GetPlot()->CreateSceneNode("IMapCoverImage"));
    check(cover != nullptr, "public engineering thematic grid fixture");
    if(cover)
    {
        CoverInfo info;
        info.nXNum = int(grid.columns); info.nYNum = int(grid.rows);
        info.dMin = 0.0; info.dMax = 1.0;
        for(unsigned row = 0; row < grid.rows; ++row)
            for(unsigned col = 0; col < grid.columns; ++col)
                info.vPosInfo.push_back({grid.westCenter + col * grid.longitudeStep,
                    grid.southCenter + (grid.rows - 1 - row) * grid.latitudeStep, 1.0});
        cover->SetMinValueColor({0.0f, 1.0f, 1.0f, 1.0f});
        cover->SetMaxValueColor({1.0f, 0.0f, 1.0f, 1.0f});
        cover->SetCoverInfo(info);
        check(scene->GetRoot()->AddSceneNode(cover), "attach a co-registered north-first thematic survey");
        frameCheck("civil-cover-visible", [&] { return difference(solid, snapshot(), true) > 8.0; });
        const auto firstCover = snapshot();
        for(auto& point : info.vPosInfo) point.dValue = 0.0;
        cover->SetCoverInfo(info);
        frameCheck("civil-cover-value-update", [&] { return difference(firstCover, snapshot(), true) > 8.0; });
        const auto fullCover = snapshot();
        replace(0.0, true); // No cover setters: source revision must invalidate its mesh.
        frameCheck("civil-cover-source-hole-update", [&]
        {
            const auto current = snapshot();
            return holePick() && difference(bareHole, current, true) < 3.0 &&
                difference(fullCover, current, true) > 8.0 && difference(fullCover, current, false) < 3.0;
        });
        const auto coveredHole = snapshot();
        cover->SetVisible(false);
        frameCheck("civil-cover-hidden-with-hole", [&]
        {
            const auto current = snapshot();
            return holePick() && difference(bareHole, current, true) < 3.0 &&
                difference(coveredHole, current, false) > 8.0;
        });
        cover->SetVisible(true);
        frameCheck("civil-cover-shown-with-hole", [&]
        {
            const auto current = snapshot();
            return holePick() && difference(coveredHole, current, true) < 3.0 && difference(coveredHole, current, false) < 3.0;
        });
        // Change only coordinates, preserving dimensions, values, visibility
        // and the source: a half-cell shift must omit the whole cover mesh.
        for(auto& point : info.vPosInfo) point.dX += grid.longitudeStep / 2;
        cover->SetCoverInfo(info);
        frameCheck("civil-cover-misaligned-grid-omitted-with-hole", [&]
        {
            const auto current = snapshot();
            return holePick() && difference(bareHole, current, true) < 3.0 &&
                difference(bareHole, current, false) < 3.0 && difference(coveredHole, current, false) > 8.0;
        });
        // Restore alignment using the other supported row order. No visibility
        // toggle or source update may hide a missing cover-coordinate refresh.
        for(unsigned row = 0; row < grid.rows; ++row)
            for(unsigned col = 0; col < grid.columns; ++col)
            {
                auto& point = info.vPosInfo[std::size_t(row) * grid.columns + col];
                point.dX = grid.westCenter + col * grid.longitudeStep;
                point.dY = grid.southCenter + row * grid.latitudeStep;
            }
        cover->SetCoverInfo(info);
        frameCheck("civil-cover-south-first-alignment-restored-with-hole", [&]
        {
            const auto current = snapshot();
            return holePick() && difference(coveredHole, current, true) < 3.0 && difference(coveredHole, current, false) < 3.0;
        });
    }
    else replace(0.0, true);

    // Establish the bare 3D hole before switching projection. Business map
    // state and picking may advance before the capture has presented 2D.
    if(cover) cover->SetVisible(false);
    frameCheck("civil-3d-bare-hole-before-2d", [&]
    {
        const auto current = snapshot();
        return holePick() && difference(bareHole, current, true) < 3.0 && difference(bareHole, current, false) < 3.0;
    });
    const auto globeHole = snapshot();
    auto blackBackground = globeHole.copy();
    blackBackground.fill(Qt::black);
    map->ChangeMapType(MAP_2D);
    frameCheck("civil-2d-keeps-source-and-hole", [&]
    {
        const auto source = VMapTerrain::Source(map);
        const auto current = snapshot();
        return map->GetMapType() == MAP_2D && source && source->version == grid.metadata.version && holePick() &&
            difference(blackBackground, current, true) < 3.0 && difference(globeHole, current, false) > 8.0;
    });
    const auto flatHole = snapshot();
    replace(0.0, false);
    frameCheck("civil-2d-zero-and-visible-face", [&]
    {
        const auto current = snapshot();
        return validPick(0.0, grid.metadata.version) && difference(flatHole, current, true) > 8.0 &&
            difference(flatHole, current, false) < 3.0;
    });
    const auto flatSolid = snapshot();
    if(cover) cover->SetVisible(false);

    // Synthetic horizontal triangle areas are supplied independently of this
    // display grid. These 3/6 m2 values do not assert survey area accuracy or
    // convert degree spacing into metres; they make the public adapter's
    // integration, masking and source ownership independently checkable.
    frameCheck("civil-water-bare-terrain", [&]
    {
        const auto current = snapshot();
        return map->GetMapType() == MAP_2D && validPick(0.0, grid.metadata.version) &&
            difference(flatSolid, current, true) < 3.0 && difference(flatSolid, current, false) < 3.0;
    });
    const auto waterBare = snapshot();
    Hydrology::Domain domain;
    domain.projectId = grid.metadata.projectId;
    domain.boundaryId = "synthetic-civil-mask";
    domain.boundaryVersion = 1;
    domain.areaSourceId = "synthetic-test-areas";
    domain.areaVersion = 1;
    domain.areaUnit = "m2";
    domain.layout = {grid.columns, grid.rows, grid.westCenter, grid.southCenter,
        grid.longitudeStep, grid.latitudeStep, grid.metadata.horizontalCrs};
    for(unsigned row = 0; row + 1 < grid.rows; ++row)
        for(unsigned col = 0; col + 1 < grid.columns; ++col)
            domain.cells.push_back({!(row >= 68 && row < 92 && col >= 68 && col < 92), 3.0, 6.0});
    constexpr double maskedArea = (160 * 160 - 24 * 24) * 9.0;
    Hydrology::Levels levels;
    levels.projectId = grid.metadata.projectId;
    levels.sourceId = "synthetic-civil-levels";
    levels.version = 1;
    levels.verticalDatum = grid.metadata.verticalDatum;
    levels.unit = "m";
    levels.values = {1.0, 2.0};
    const auto storage = VMapWater::Storage(map, domain, levels);
    check(storage.status == Hydrology::Status::Complete && storage.points.size() == 2 &&
        storage.current.projectId == grid.metadata.projectId && storage.current.sourceId == grid.metadata.sourceId &&
        storage.current.version == grid.metadata.version && std::abs(storage.coverage.boundaryAreaM2 - maskedArea) < 1e-6 &&
        std::abs(storage.coverage.validAreaM2 - maskedArea) < 1e-6 && storage.coverage.missingAreaM2 == 0.0 &&
        storage.coverage.coverageFraction == 1.0 &&
        std::abs(storage.points[0].levelM - 1.0) < 1e-9 && std::abs(storage.points[1].levelM - 2.0) < 1e-9 &&
        std::abs(storage.points[0].waterAreaM2 - maskedArea) < 1e-6 &&
        std::abs(storage.points[1].waterAreaM2 - maskedArea) < 1e-6 &&
        std::abs(storage.points[0].volumeM3 - maskedArea) < 1e-6 &&
        std::abs(storage.points[1].volumeM3 - 2 * maskedArea) < 1e-6,
        "public storage uses explicit masked triangle areas and signed terrain at supplied water levels");
    auto previous = grid;
    previous.metadata.sourceId = "synthetic-previous-civil-survey";
    previous.metadata.version = 1;
    std::fill(previous.elevations.begin(), previous.elevations.end(), -2.0);
    auto* changeCover = dynamic_cast<IMapCoverImage*>(scene->GetPlot()->CreateSceneNode("IMapCoverImage"));
    check(changeCover && scene->GetRoot()->AddSceneNode(changeCover), "attach independent public civil change cover");
    if(changeCover)
    {
        const auto deposition = VMapWater::Compare(map, previous, domain, changeCover);
        check(deposition.status == Hydrology::Status::Complete && deposition.covered &&
            deposition.previous.projectId == previous.metadata.projectId && deposition.current.projectId == grid.metadata.projectId &&
            deposition.previous.sourceId == previous.metadata.sourceId && deposition.previous.version == previous.metadata.version &&
            deposition.current.sourceId == grid.metadata.sourceId && deposition.current.version == grid.metadata.version &&
            std::abs(deposition.coverage.validAreaM2 - maskedArea) < 1e-6 &&
            std::abs(deposition.covered->depositionM3 - 2 * maskedArea) < 1e-6 &&
            std::abs(deposition.covered->erosionM3) < 1e-6 &&
            std::abs(deposition.covered->netM3 - 2 * maskedArea) < 1e-6,
            "public comparison reports deposition for a uniform two-metre rise");
        frameCheck("civil-water-deposition-visible-with-mask", [&]
        {
            const auto current = snapshot();
            return validPick(0.0, grid.metadata.version) && difference(waterBare, current, true) < 3.0 &&
                difference(waterBare, current, false) > 8.0;
        });
        const auto depositionImage = snapshot();
        replace(-4.0, false); // No change-cover setter: the old result is stale.
        frameCheck("civil-water-new-source-hides-old-result", [&]
        {
            const auto current = snapshot();
            return validPick(-4.0, grid.metadata.version) && difference(waterBare, current, true) < 3.0 &&
                difference(waterBare, current, false) < 3.0 && difference(depositionImage, current, false) > 8.0;
        });
        const auto erosionBare = snapshot();
        const auto erosion = VMapWater::Compare(map, previous, domain, changeCover);
        check(erosion.status == Hydrology::Status::Complete && erosion.covered &&
            erosion.previous.sourceId == previous.metadata.sourceId && erosion.previous.version == previous.metadata.version &&
            erosion.current.sourceId == grid.metadata.sourceId && erosion.current.version == grid.metadata.version &&
            std::abs(erosion.coverage.validAreaM2 - maskedArea) < 1e-6 &&
            std::abs(erosion.covered->depositionM3) < 1e-6 &&
            std::abs(erosion.covered->erosionM3 - 2 * maskedArea) < 1e-6 &&
            std::abs(erosion.covered->netM3 + 2 * maskedArea) < 1e-6,
            "public comparison reports erosion and negative net change after the new survey");
        frameCheck("civil-water-erosion-color-flips-with-mask", [&]
        {
            const auto current = snapshot();
            return difference(erosionBare, current, true) < 3.0 && difference(erosionBare, current, false) > 8.0 &&
                difference(depositionImage, current, false) > 8.0;
        });
        const auto erosionImage = snapshot();

        // Keep the exact same calculated result and layer across projections;
        // only visibility changes provide same-projection bare references.
        changeCover->SetVisible(false);
        frameCheck("civil-water-2d-bare-before-3d", [&]
        {
            const auto current = snapshot();
            return difference(erosionBare, current, true) < 3.0 && difference(erosionBare, current, false) < 3.0;
        });
        map->ChangeMapType(MAP_3D);
        frameCheck("civil-water-3d-bare-arrived", [&]
        {
            const auto source = VMapTerrain::Source(map);
            return map->GetMapType() == MAP_3D && source && source->version == erosion.current.version &&
                validPick(-4.0, grid.metadata.version) && difference(erosionBare, snapshot(), false) > 8.0;
        });
        const auto globeWaterBare = snapshot();
        changeCover->SetVisible(true);
        frameCheck("civil-water-3d-same-result-visible-with-mask", [&]
        {
            const auto current = snapshot();
            return validPick(-4.0, grid.metadata.version) && difference(globeWaterBare, current, true) < 3.0 &&
                difference(globeWaterBare, current, false) > 8.0;
        });
        changeCover->SetVisible(false);
        frameCheck("civil-water-3d-same-result-hidden", [&]
        {
            const auto current = snapshot();
            return difference(globeWaterBare, current, true) < 3.0 && difference(globeWaterBare, current, false) < 3.0;
        });
        map->ChangeMapType(MAP_2D);
        frameCheck("civil-water-2d-bare-returned", [&]
        {
            const auto current = snapshot();
            return map->GetMapType() == MAP_2D && validPick(-4.0, grid.metadata.version) &&
                difference(erosionBare, current, true) < 3.0 && difference(erosionBare, current, false) < 3.0;
        });
        changeCover->SetVisible(true);
        frameCheck("civil-water-2d-same-result-restored", [&]
        {
            const auto current = snapshot();
            return difference(erosionImage, current, true) < 3.0 && difference(erosionImage, current, false) < 3.0;
        });
        auto incompatible = previous;
        incompatible.metadata.projectId = "another-civil-project";
        const auto rejected = VMapWater::Compare(map, incompatible, domain, changeCover);
        check(rejected.status == Hydrology::Status::Incompatible && !rejected.covered,
            "public comparison rejects different project provenance without a volume result");
        const auto waterCoverCleared = [&]
        {
            const auto current = snapshot();
            return difference(erosionBare, current, true) < 3.0 && difference(erosionBare, current, false) < 3.0 &&
                difference(erosionImage, current, false) > 8.0;
        };
        frameCheck("civil-water-error-clears-old-cover", waterCoverCleared);
        check(VMapWater::Compare(map, previous, domain, changeCover).status == Hydrology::Status::Complete,
            "valid comparison recovers after rejected provenance");
        const auto waterResultRestored = [&]
        {
            return difference(erosionImage, snapshot(), true) < 3.0 && difference(erosionImage, snapshot(), false) < 3.0;
        };
        frameCheck("civil-water-valid-result-restored", waterResultRestored);
        const auto waterSourceUnchanged = [&]
        {
            const auto source = VMapTerrain::Source(map);
            return source && source->projectId == grid.metadata.projectId && source->sourceId == grid.metadata.sourceId &&
                source->version == grid.metadata.version && validPick(-4.0, grid.metadata.version);
        };
        auto outOfRange = previous;
        outOfRange.elevations.front() = -32768.0; // Not the declared -9999 NoData marker.
        const auto rejectedHeight = VMapWater::Compare(map, outOfRange, domain, changeCover);
        check(rejectedHeight.status == Hydrology::Status::InvalidInput && !rejectedHeight.covered && rejectedHeight.indices.empty(),
            "undeclared out-of-range previous height is rejected without volume or triangle results");
        frameCheck("civil-water-out-of-range-height-clears-old-cover", [&]
        {
            return waterSourceUnchanged() && waterCoverCleared();
        });
        check(VMapWater::Compare(map, previous, domain, changeCover).status == Hydrology::Status::Complete,
            "valid comparison recovers after rejected out-of-range previous height");
        frameCheck("civil-water-out-of-range-height-valid-retry-restored", [&]
        {
            return waterSourceUnchanged() && waterResultRestored();
        });
        auto missing = previous;
        std::fill(missing.elevations.begin(), missing.elevations.end(), *missing.noData);
        const auto uncovered = VMapWater::Compare(map, missing, domain, changeCover);
        check(uncovered.status == Hydrology::Status::NoCoverage && !uncovered.covered,
            "all-missing previous survey produces explicit no coverage without invented zero volumes");
        frameCheck("civil-water-no-coverage-clears-old-cover", [&]
        {
            const auto current = snapshot();
            return validPick(-4.0, grid.metadata.version) && difference(erosionBare, current, true) < 3.0 &&
                difference(erosionBare, current, false) < 3.0 && difference(erosionImage, current, false) > 8.0;
        });
    }
    check(VMapTerrain::Clear(map), "clear engineering source");
    frameCheck("civil-clear-restores-reference-ellipsoid", [&]
    {
        ScenePos position;
        return !VMapTerrain::Source(map) && VMapTerrain::Query(map, longitude, latitude).status == VMapTerrain::Status::NotConfigured &&
            pick(position) && std::abs(position.dZ) < 0.02;
    });
    std::fprintf(stderr, "Map project terrain window regression: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures;
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    previousHandler = qInstallMessageHandler(ObserveMessages);
    const auto restoreMessages = qScopeGuard([] { qInstallMessageHandler(previousHandler); });
    app.setQuitOnLastWindowClosed(false);
    if(!CheckPC(argv)) return 2;
    auto* core = GetSceneCore();
    if(!core) return 2;
    auto* manager = core->GetSceneGraphManager();
    if(qEnvironmentVariableIntValue("VMAP_TEST_MATCH_BENCH") == 1)
    {
        const int result = MatchBench(manager);
        CloseSceneCore();
        return result;
    }
    int failures = 0;
    const auto check = [&](bool ok, const char* message)
    {
        if(!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", message); }
    };
    failures += ProjectTerrainWindowCheck(manager);
    if(qEnvironmentVariableIntValue("VMAP_TEST_PROJECT_TERRAIN_ONLY") == 1)
    {
        CloseSceneCore();
        std::printf("Map world regression: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
        return failures ? 1 : 0;
    }

    // This scene has no IMap or Cesium world. The real render path must still
    // match plots, inherited on-top, node abilities and screen labels.
    auto* custom = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_USER);
    check(custom && !custom->GetMap() && custom->GetRoot(), "ordinary custom scene has an independent root and no map");
    if(!custom) { CloseSceneCore(); return 2; }
    auto* point = dynamic_cast<IMapPoint*>(custom->GetPlot()->CreateSceneNode("IMapPoint"));
    auto* label = dynamic_cast<ILabel*>(custom->GetPlot()->CreateSceneNode("ILabel"));
    auto* group = custom->GetPlot()->CreateSceneGroup(STANDARD_GROUP);
    check(point && label && group, "custom scene plot fixtures");
    if(!point || !label || !group) { CloseSceneCore(); return 2; }
    const ScenePos center{0.0, 0.0, 8000.0};
    point->SetTerrainType(IMapSceneNode::ABSOLUTE_TERRAIN);
    point->GetDrawPoint()->SetMultPos({center});
    point->GetDrawPoint()->SetPointSize(60.0f);
    point->GetDrawPoint()->SetColor({1.0f, 0.0f, 1.0f, 1.0f});
    label->SetPos({0.004, 0.0, 8000.0});
    label->SetText("CUSTOM WORLD");
    label->SetFontSize(24.0f);
    label->SetFontFillColor({0.0f, 1.0f, 1.0f, 1.0f});
    group->AlwasOnTop(true);
    check(group->AddSceneNode(point) && custom->GetRoot()->AddSceneNode(group) && custom->GetRoot()->AddSceneNode(label),
        "custom scene attaches marker and label through the public tree");
    SceneViewPoint home;
    home.stPos = center;
    home.fDistance = 3000.0f;
    home.fElev = 90.0f;
    auto* customView = custom->GetMainWindow()->GetMainViewPoint();
    customView->SetViewPoint(home, 0);
    auto* customWindow = custom->GetMainWindow()->ToWidget();
    customWindow->resize(720, 520);
    customWindow->setWindowTitle("VMapWorldCheck custom scene");
    customWindow->show();
    auto* flashStructure = custom->GetPlot()->CreateSceneGroup(STANDARD_GROUP);
    check(flashStructure != nullptr, "flash removal structural-change fixture");
    std::atomic_bool removeFlashRequested{}, removeFlashCompleted{}, removeFlashSucceeded{};
    struct CustomImages : Images
    {
        explicit CustomImages(std::function<void()> action) : afterCapture(std::move(action)) {}
        void CaptureImage(const RGBAData* data) override
        {
            Images::CaptureImage(data);
            afterCapture(); // The image lock has been released before changing the scene.
        }
        const std::function<void()> afterCapture;
    } images([&]
    {
        if(!removeFlashRequested.exchange(false, std::memory_order_acq_rel)) return;
        const bool removed = group->RemoveAbility(FLASH_ABILITY);
        const bool attached = flashStructure && custom->GetRoot()->AddSceneNode(flashStructure);
        removeFlashSucceeded.store(removed && attached);
        removeFlashCompleted.store(true, std::memory_order_release);
    });
    customView->SubMessage(&images);
    customView->BeginCapture();
    custom->Run();
    const bool initialVisible = Wait([&] { return images.frames.load() > 2 && images.magenta.load() > 100 && images.cyan.load() > 20; });
    images.Report("custom-initial", initialVisible);
    check(initialVisible,
        "map-free scene renders its elevated marker and label using the full plot chain");
    auto* ability = group->GetOrCreateAbility(FLASH_ABILITY);
    auto* flash = ability ? ability->AsFlashAbility() : nullptr;
    check(flash != nullptr, "custom scene flash ability");
    if(flash)
    {
        flash->SetFlashColor({1.0f, 1.0f, 0.0f, 1.0f});
        flash->SetFlashFreq(0);
        flash->SetFlash(true);
        const bool flashVisible = Wait([&] { return images.yellow.load() > 100; });
        images.Report("custom-flash", flashVisible);
        check(flashVisible, "map-free scene applies inherited node abilities");
    }
    group->SetVisible(false);
    const auto hiddenFrame = images.frames.load();
    const bool hidden = Wait([&] { return images.frames.load() > hiddenFrame + 2 && images.yellow.load() == 0 && images.magenta.load() == 0 && images.cyan.load() > 20; });
    images.Report("custom-hidden", hidden);
    check(hidden,
        "custom scene hides real rendered descendants without hiding an independent label");
    const auto checkImage = [&](const char* stage, const std::function<bool()>& expected)
    {
        const int frame = images.frames.load();
        const bool passed = Wait([&] { return images.frames.load() > frame + 2 && expected(); });
        images.Report(stage, passed);
        check(passed, stage);
    };
    const auto markerVisible = [&] { return images.yellow.load() > 100 && images.cyan.load() > 20; };
    const auto markerHidden = [&] { return images.yellow.load() == 0 && images.magenta.load() == 0 && images.cyan.load() > 20; };
    group->AlwasOnTop(false);
    group->SetVisible(true);
    checkImage("custom-normal-restored", markerVisible);
    point->GetDrawPoint()->SetVisible(false);
    checkImage("custom-draw-child-hidden", markerHidden);
    point->GetDrawPoint()->SetVisible(true);
    checkImage("custom-draw-child-restored", markerVisible);
    group->SetVisible(false);
    checkImage("custom-normal-hidden", markerHidden);
    auto* ordinary = custom->GetPlot()->CreateSceneGroup(STANDARD_GROUP);
    check(ordinary && ordinary->AddSceneNode(point) && custom->GetRoot()->AddSceneNode(ordinary),
        "a second ordinary path shares the same rendered marker");
    if(!ordinary) { CloseSceneCore(); return 2; }
    checkImage("custom-shared-visible-path", markerVisible);
    group->SetVisible(true);
    ordinary->SetVisible(false);
    checkImage("custom-shared-first-path", markerVisible);
    group->SetVisible(false);
    checkImage("custom-shared-last-path-hidden", markerHidden);
    ordinary->SetVisible(true);
    checkImage("custom-shared-path-restored", markerVisible);
    point->SetVisible(false);
    checkImage("custom-shared-node-hidden", markerHidden);
    point->SetVisible(true);
    checkImage("custom-shared-node-restored", markerVisible);
    custom->GetRoot()->SetVisible(false);
    checkImage("custom-root-hidden", [&] { return images.yellow.load() == 0 && images.magenta.load() == 0 && images.cyan.load() == 0; });
    custom->GetRoot()->SetVisible(true);
    checkImage("custom-root-restored", markerVisible);
    auto* blocker = dynamic_cast<IMapPoint*>(custom->GetPlot()->CreateSceneNode("IMapPoint"));
    check(blocker != nullptr, "shared-path depth occluder fixture");
    if(blocker)
    {
        blocker->SetTerrainType(IMapSceneNode::ABSOLUTE_TERRAIN);
        blocker->GetDrawPoint()->SetMultPos({{0.0, 0.0, 8500.0}});
        blocker->GetDrawPoint()->SetPointSize(110.0f);
        blocker->GetDrawPoint()->SetColor({0.0f, 0.0f, 1.0f, 1.0f});
        custom->GetRoot()->AddSceneNode(blocker);
        group->AlwasOnTop(true); // Hidden path must not promote the ordinary path.
        const auto occluded = [&] { return markerHidden() && images.blue.load() > 100; };
        checkImage("custom-hidden-top-path-occluded", occluded);
        ordinary->AlwasOnTop(true);
        checkImage("custom-visible-top-path-promoted", markerVisible);
        ordinary->AlwasOnTop(false);
        checkImage("custom-last-top-path-hidden", occluded);
        blocker->SetVisible(false);
        checkImage("custom-occluder-hidden", markerVisible);
    }
    if(flash && flashStructure)
    {
        group->SetVisible(true);
        checkImage("custom-flash-removal-before", markerVisible);
        removeFlashRequested.store(true, std::memory_order_release);
        check(Wait([&] { return removeFlashCompleted.load(std::memory_order_acquire); }) &&
            removeFlashSucceeded.load(), "frame-end flash removal and unrelated structural change complete");
        checkImage("custom-flash-removal-restored", [&]
        {
            return images.magenta.load() > 100 && images.yellow.load() == 0 && images.cyan.load() > 20;
        });
    }

    // Calibrate with the independent label itself, then change only its hosts.
    // No camera or label property update may mask a missing host invalidation.
    struct CyanSample
    {
        int frame{}, pixels{};
        double x{}, y{};
    };
    const auto cyanSample = [&]
    {
        CyanSample sample;
        std::lock_guard lock(images.imageMutex);
        sample.frame = images.imageFrame;
        for(int y = 0; y < images.image.height(); ++y)
        {
            const auto* row = images.image.constScanLine(y);
            for(int x = 0; x < images.image.width(); ++x)
            {
                const auto* rgba = row + x * 4;
                if(rgba[1] > 120 && rgba[2] > 120 && rgba[0] < 100)
                {
                    ++sample.pixels;
                    sample.x += x;
                    sample.y += y;
                }
            }
        }
        if(sample.pixels)
        {
            sample.x /= sample.pixels;
            sample.y /= sample.pixels;
        }
        return sample;
    };
    const auto cyanDistance = [](const CyanSample& a, const CyanSample& b)
    {
        return std::hypot(a.x - b.x, a.y - b.y);
    };
    const auto checkCyan = [&](const char* stage, const std::function<bool(const CyanSample&)>& expected)
    {
        const int frame = images.frames.load();
        int observedFrame = frame, stable = 0;
        CyanSample sample;
        const bool passed = Wait([&]
        {
            sample = cyanSample();
            if(sample.frame <= frame + 2 || sample.frame == observedFrame) return false;
            observedFrame = sample.frame;
            stable = sample.pixels > 20 && expected(sample) ? stable + 1 : 0;
            return stable >= 3;
        });
        images.Report(stage, passed);
        if(!passed || qEnvironmentVariableIsSet("VMAP_TEST_SCENE_DIAGNOSTICS"))
            std::fprintf(stderr, "Map world label centroid: %s frame=%d pixels=%d x=%.3f y=%.3f\n",
                stage, sample.frame, sample.pixels, sample.x, sample.y);
        check(passed, stage);
        return sample;
    };
    const auto checkCyanAt = [&](const char* stage, const CyanSample& position)
    {
        checkCyan(stage, [&](const CyanSample& sample) { return cyanDistance(sample, position) < 2.0; });
    };
    const auto fallbackCyan = cyanSample();
    const ScenePos hostA{-0.004, 0.0, 8000.0}, hostB{0.0, 0.004, 8000.0};
    label->SetPos(hostA);
    const auto cyanA = checkCyan("custom-label-host-reference-a", [&](const CyanSample& sample)
    {
        return cyanDistance(sample, fallbackCyan) > 20.0;
    });
    label->SetPos(hostB);
    const auto cyanB = checkCyan("custom-label-host-reference-b", [&](const CyanSample& sample)
    {
        return cyanDistance(sample, cyanA) > 20.0 && cyanDistance(sample, fallbackCyan) > 20.0;
    });
    label->SetPos({0.004, 0.0, 8000.0});
    checkCyanAt("custom-label-host-reference-fallback", fallbackCyan);
    auto* independentHost = dynamic_cast<IPoint*>(custom->GetPlot()->CreateSceneNode("IPoint"));
    auto* proxyOwner = dynamic_cast<IMapPoint*>(custom->GetPlot()->CreateSceneNode("IMapPoint"));
    check(independentHost && proxyOwner, "unattached label host and private drawing proxy fixtures");
    if(independentHost && proxyOwner)
    {
        independentHost->SetMultPos({hostA});
        proxyOwner->SetTerrainType(IMapSceneNode::ABSOLUTE_TERRAIN);
        proxyOwner->GetDrawPoint()->SetMultPos({hostA});
        check(label->SetAttachNode(independentHost) && label->AttachNode() == independentHost,
            "ILabel public attachment getter agrees with the independent host binding");
        checkCyanAt("custom-label-host-attached", cyanA);
        independentHost->SetMultPos({hostB});
        checkCyanAt("custom-label-host-moved", cyanB);
        auto* proxyHost = proxyOwner->GetDrawPoint();
        check(label->SetAttachNode(proxyHost) && label->AttachNode() == proxyHost,
            "ILabel public attachment getter agrees after rebinding to a private drawing proxy");
        check(!label->DisAttachNode(independentHost) && label->AttachNode() == proxyHost,
            "detaching the former host cannot clear the current public binding");
        checkCyanAt("custom-label-host-rebound", cyanA);
        proxyHost->SetMultPos({hostB});
        checkCyanAt("custom-label-proxy-host-moved", cyanB);
        check(label->DisAttachNode(proxyHost) && label->AttachNode() == nullptr,
            "ILabel public attachment getter clears when its current host is detached");
        checkCyanAt("custom-label-host-detached", fallbackCyan);
        independentHost->SetMultPos({hostA});
        proxyHost->SetMultPos({hostA});
        checkCyanAt("custom-label-former-hosts-moved", fallbackCyan);
        check(label->SetAttachNode(proxyOwner) && label->AttachNode() == proxyOwner,
            "ILabel can bind the map-point owner independently of its drawing proxy");
        checkCyanAt("custom-label-map-point-attached", cyanA);
        proxyOwner->GetDrawPoint()->SetMultPos({hostB});
        checkCyanAt("custom-label-map-point-host-moved", cyanB);
        check(label->DisAttachNode(proxyOwner) && label->AttachNode() == nullptr,
            "detaching a map-point owner clears the public binding");
        checkCyanAt("custom-label-map-point-detached", fallbackCyan);
    }
    auto* locationHost = dynamic_cast<IMapLocation*>(custom->GetPlot()->CreateSceneNode("IMapLocation"));
    check(locationHost != nullptr, "unattached map-location label host fixture");
    if(locationHost)
    {
        locationHost->SetGeoPos(hostA);
        check(label->SetAttachNode(locationHost) && label->AttachNode() == locationHost,
            "ILabel public attachment getter agrees with a map-location host");
        checkCyanAt("custom-label-location-attached", cyanA);
        locationHost->SetGeoPos(hostB);
        checkCyanAt("custom-label-location-host-moved", cyanB);
        check(label->DisAttachNode(locationHost) && label->AttachNode() == nullptr,
            "detaching a map-location clears the public binding");
        checkCyanAt("custom-label-location-detached", fallbackCyan);
    }
    customView->EndCapture();
    customView->UnSubMessage(&images);
    check(manager->DeleteSceneGraph(custom) && !custom, "custom scene shutdown");

    QTemporaryDir resources;
    const auto save = [&](const char* name, const QByteArray& bytes)
    {
        QFile file(resources.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
    };
    check(resources.isValid() && save("valid.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n") &&
        save("broken.vsgt", "not a VSG scene") && save("broken.json", "{not json") &&
        save("legacy.EARTH.TEMPLATE", "legacy") && save("tileset.json",
        R"({"asset":{"version":"1.0"},"geometricError":0,"root":{"boundingVolume":{"sphere":[6378137,0,0,10]},"geometricError":0,"refine":"ADD"}})"),
        "map switch resource fixtures");
    auto* scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_USER_EARTH);
    auto* map = scene ? scene->GetMap() : nullptr;
    check(map && map->GetMapType() == MAP_USER, "custom Earth begins without a default map");
    if(!map) { CloseSceneCore(); return 2; }
    MapEvents events;
    events.map = map;
    events.ui = QThread::currentThread();
    map->SubMessage(&events);
    const auto valid = resources.filePath("valid.obj").toStdString();
    check(!map->LoadUserMap(resources.filePath("legacy.EARTH.TEMPLATE").toStdString(), false), "reject earth template case insensitively");
    check(map->LoadUserMap(valid, false), "accept model request before rendering starts");
    check(events.types.empty() && map->GetMapType() == MAP_USER, "request acceptance emits no applied-map event");
    map->ChangeMapType(MAP_2D); // Supersedes the unprocessed model request.
    auto* window = scene->GetMainWindow()->ToWidget();
    window->resize(720, 520);
    window->setWindowTitle("VMapWorldCheck switching");
    window->show();
    scene->Run();
    check(Wait([&] { return map->GetMapType() == MAP_2D && !events.types.empty(); }), "latest request wins while a user scene is pending");
    check(events.types.size() == 1 && events.types.front() == MAP_2D, "superseded user request never announces application");
    const auto initialEvents = events.types.size();
    check(map->LoadUserMap(valid, false), "load user model from active default Earth");
    check(Wait([&] { return map->GetMapType() == MAP_USER && events.types.size() > initialEvents; }), "decoded user model becomes active asynchronously");
    const auto userEvents = events.types.size();
    check(map->LoadUserMap(valid, false, true), "explicitly force model reread");
    check(Wait([&] { return events.types.size() > userEvents; }), "force refresh publishes a new completed generation");
    const auto refreshEvents = events.types.size();
    check(map->LoadUserMap(valid, false), "unchanged active user model is reusable");
    const auto failedModels = failedRequests.load();
    check(map->LoadUserMap(resources.filePath("broken.vsgt").toStdString(), false), "an existing malformed model is accepted for background decoding");
    check(Wait([&] { return failedRequests.load() > failedModels; }), "background model reader reports the failed request");
    check(map->GetMapType() == MAP_USER && events.types.size() == refreshEvents,
        "malformed model preserves the previous active map without announcing a replacement");
    auto* mapView = scene->GetMainWindow()->GetMainViewPoint();
    const auto projectsToCenter = [&](const ScenePos& position)
    {
        int x = 0, y = 0;
        auto copy = position;
        const double ratio = window->devicePixelRatioF();
        return map->ConvertCoord(x, y, copy, 1) &&
            std::abs(x - window->width() * ratio * 0.5) < 6.0 &&
            std::abs(y - window->height() * ratio * 0.5) < 6.0;
    };
    mapView->SetViewPoint(home, 0);
    check(Wait([&] { return projectsToCenter(center); }), "model-world fallback control retains target altitude");
    auto* tracked = dynamic_cast<IMapPoint*>(scene->GetPlot()->CreateSceneNode("IMapPoint"));
    check(tracked != nullptr, "fallback tracking fixture");
    if(tracked)
    {
        tracked->SetTerrainType(IMapSceneNode::ABSOLUTE_TERRAIN);
        ScenePos target{0.003, 0.0, 8500.0};
        tracked->GetDrawPoint()->SetMultPos({target});
        scene->GetRoot()->AddSceneNode(tracked);
        mapView->SetTrackNode(tracked);
        check(Wait([&] { return projectsToCenter(target); }), "model-world fallback follows a real rendered track node");
        map->SetLockView(true);
        target.dX = 0.006;
        tracked->GetDrawPoint()->SetMultPos({target});
        check(Wait([&] { return projectsToCenter(target); }), "locked fallback camera keeps following moving targets");
        mapView->SetTrackNode(nullptr);
        map->SetLockView(false);
    }
    Images rotationFrames;
    mapView->SubMessage(&rotationFrames);
    mapView->BeginCapture();
    mapView->SetViewPoint(home, 0);
    map->UpdateDate(61119.25);
    map->SetEarthSelfRotate(true);
    check(Wait([&] { return rotationFrames.frames.load() > 2 && projectsToCenter(center); }),
        "fallback self-rotation establishes one fixed-time baseline");
    map->UpdateDate(61119.27);
    check(Wait([&] { return !projectsToCenter(center); }), "model-world fallback rotates from the shared frame simulation time");
    map->SetEarthSelfRotate(false);
    mapView->EndCapture();
    mapView->UnSubMessage(&rotationFrames);
    map->ChangeMapType(MAP_3D);
    check(Wait([&] { return map->GetMapType() == MAP_3D && events.types.size() > refreshEvents; }), "switching back to default Earth applies a new generation");
    const auto defaultEvents = events.types.size();
    const auto failedTilesets = failedRequests.load();
    check(map->LoadUserMap(resources.filePath("broken.json").toStdString(), false), "accept malformed tileset for background validation");
    check(Wait([&] { return failedRequests.load() > failedTilesets; }), "background tileset validator reports malformed JSON");
    check(map->GetMapType() == MAP_3D && events.types.size() == defaultEvents, "malformed tileset preserves default Earth");
    check(map->LoadUserMap(resources.path().toStdString(), false), "directory resolves to tileset.json");
    check(Wait([&] { return map->GetMapType() == MAP_USER && events.types.size() > defaultEvents; }), "tileset root loads before user map becomes active");
    const auto tilesetEvents = events.types.size();
    const auto priorStale = staleResults.load();
    supersedingMap = map;
    replaceReady.store(true, std::memory_order_release);
    check(map->LoadUserMap(valid, false, true), "prepare a model replacement of the live user tileset");
    check(Wait([&] { return replacementDone.load() && staleResults.load() > priorStale &&
        map->GetMapType() == MAP_2D && events.types.size() > tilesetEvents; }),
        "a newer UI request rejects an already completed late candidate");
    check(events.types.size() == tilesetEvents + 1 && events.types.back() == MAP_2D,
        "late model completion neither replaces the world nor announces a stale user-map event");
    replaceReady.store(false);
    if(qEnvironmentVariable("VMAP_TEST_SCENE_LIFECYCLE") == "1")
    {
        const bool hadDiagnostics = qEnvironmentVariableIsSet("VMAP_TEST_SCENE_DIAGNOSTICS");
        const auto previousDiagnostics = qgetenv("VMAP_TEST_SCENE_DIAGNOSTICS");
        const auto restoreDiagnostics = qScopeGuard([&]
        {
            if(hadDiagnostics) qputenv("VMAP_TEST_SCENE_DIAGNOSTICS", previousDiagnostics);
            else qunsetenv("VMAP_TEST_SCENE_DIAGNOSTICS");
        });
        qputenv("VMAP_TEST_SCENE_DIAGNOSTICS", "1");
        Images timeoutFrames;
        mapView->SubMessage(&timeoutFrames);
        mapView->BeginCapture();
        check(Wait([&] { return timeoutFrames.frames.load() > 1; }), "timeout test begins from a presented old world");
        const auto beforeTimeout = timeoutFailures.load();
        const auto beforeEvents = events.types.size();
        delayNextRequest.store(true);
        check(map->LoadUserMap(valid, false, true), "accept deliberately delayed lifecycle request");
        check(Wait([&] { return timeoutFailures.load() > beforeTimeout; }, 45000),
            "the actual map deadline reports its timeout reason");
        delayNextRequest.store(false);
        const auto afterFailureFrame = timeoutFrames.frames.load();
        check(Wait([&] { return timeoutFrames.frames.load() > afterFailureFrame + 2; }),
            "old world continues presenting after the timeout and failure handoff");
        check(map->GetMapType() == MAP_2D && events.types.size() == beforeEvents,
            "timeout preserves the old map and emits no successful replacement");
        check(map->LoadUserMap(valid, false), "retry the same resource after the timed-out generation");
        check(Wait([&] { return map->GetMapType() == MAP_USER && events.types.size() > beforeEvents; }),
            "a new request succeeds after an actual timeout");
        mapView->EndCapture();
        mapView->UnSubMessage(&timeoutFrames);
    }
    check(!events.wrongThread.load(), "applied-map events run on the owning UI thread");
    map->UnSubMessage(&events);
    check(manager->DeleteSceneGraph(scene) && !scene, "map switching scene shutdown");
    CloseSceneCore();
    std::printf("Map world regression: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

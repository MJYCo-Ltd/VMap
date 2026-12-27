#include <ISceneCore.h>
#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapObserver.h>
#include <Plot/Map/IMapPoint.h>
#include <Plot/SceneShape/ILabel.h>
#include <Ability/IFlashAbility.h>
#include <SceneGraph/IViewPort.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QDir>
#include <QImage>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>
#include <QDebug>
#include <QScopeGuard>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <functional>
#include <mutex>
#include <vector>

namespace
{
std::atomic<int> failedRequests{}, staleResults{};
std::atomic<int> timeoutFailures{};
std::atomic_bool replaceReady{}, replacementDone{};
std::atomic_bool delayNextRequest{};
IMap* supersedingMap{};
QtMessageHandler previousHandler{};
void ObserveMessages(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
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
    int failures = 0;
    const auto check = [&](bool ok, const char* message)
    {
        if(!ok) { ++failures; std::fprintf(stderr, "FAIL: %s\n", message); }
    };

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
    Images images;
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

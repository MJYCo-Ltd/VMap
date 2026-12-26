#include "EarthLightingTest.h"
#include "EarthLightingCamera.h"
#include "EarthLightingSky.h"
#include <QApplication>
#include <QDir>
#include <QImage>
#include <QImageReader>
#include <QStringList>
#include <QTimer>
#include <QWidget>
#include <ISceneCore.h>
#include <SceneGraph/ISceneGraph.h>
#include <SceneGraph/IWindow.h>
#include <SceneGraph/IViewPort.h>
#include <Plot/Map/IMap.h>
#include <Plot/NodeCreate.h>
#include <Plot/Map/IMapLayer.h>
#include <Plot/Map/IMapLocation.h>
#include <Plot/Common/ISceneScaleGroup.h>
#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Plot/Map/SpaceEnv/ISpaceBackGround.h>
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace EarthLightingTest;

int main(int argc, char** argv)
{
    QApplication::setAttribute(Qt::AA_Use96Dpi);
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    constexpr int CAPTURE_COUNT = 25;
    constexpr std::array modelLabels = {
        "SJ-2", "SJ-2-oblique", "morning", "afternoon", "night", "morning-restored",
        "metal-top", "metal-oblique", "metal-dusk", "model-2D", "metal-restored",
        "mirror-clear", "mirror-west", "mirror-east", "mirror-restored",
        "water-clear", "water-east", "water-west", "water-restored",
        "water-resized", "water-back", "overlay", "overlay-restored", "no-model",
        "outside-west", "outside-east", "sea-outside-east", "sea-outside-west", "sea-removed",
        "camera-blocked", "both-blocked", "camera-blocked-again", "removed-behind-wall",
        "center-blocked-east", "center-blocked-west", "path-blocked",
        "strip-east", "strip-west", "dense-and-strip", "dense-west", "dense-removed",
        "blind-east", "blind-west", "blind-wall", "blind-restored", "blind-removed",
        "overflow", "overflow-restored", "growth-combined", "oversize-east", "oversize-west",
        "growth-blind-east", "growth-blind-west", "growth-blind-wall", "growth-blind-restored", "growth-blind-removed",
        "growth-resized-instances", "growth-restored-instances", "growth-removed", "user-OBJ"
    };
    static_assert(modelLabels.size() == 60);
    constexpr std::array instanceLabels = {
        "instance-far", "instance-clear", "instance-east", "instance-west", "instance-wall", "instance-restored", "instance-removed"
    };
    const auto fixture = qEnvironmentVariable("VMAP_TEST_MODEL");
    const bool models = !fixture.isEmpty();
    const bool benchmark = models && qEnvironmentVariableIsSet("VMAP_TEST_MODEL_FPS");
    const bool instancePages = qEnvironmentVariable("VMAP_TEST_INSTANCE_PAGES") == "1";
    const bool tiandituCases = qEnvironmentVariable("VMAP_TEST_TIANDITU_SCENE") == "1";
    const bool terrainLodCases = qEnvironmentVariable("VMAP_TEST_TERRAIN_LOD") == "1";
    const bool terrainViewCases = qEnvironmentVariable("VMAP_TEST_TERRAIN_VIEW") == "1";
    const bool cameraCases = qEnvironmentVariable("VMAP_TEST_CAMERA") == "1" && !tiandituCases && !terrainLodCases && !terrainViewCases;
    const bool skyCases = qEnvironmentVariable("VMAP_TEST_SKY") == "1";
    const bool skyBenchmark = qEnvironmentVariable("VMAP_TEST_SKY") == "fps";
    const bool weatherCases = qEnvironmentVariable("VMAP_TEST_WEATHER") == "1";
    const bool weatherBenchmark = qEnvironmentVariable("VMAP_TEST_WEATHER") == "fps";
    const bool checkGfs = qEnvironmentVariable("VMAP_TEST_GFS") == "1";
    const bool checkGfsProfile = qEnvironmentVariable("VMAP_TEST_GFS_PROFILE") == "1";
    if (checkGfsProfile && !checkGfs)
    {
        std::fprintf(stderr, "FAIL: VMAP_TEST_GFS_PROFILE requires VMAP_TEST_GFS=1\n");
        return 2;
    }
    if (((skyCases || skyBenchmark) && (weatherCases || weatherBenchmark)) ||
        ((weatherCases || weatherBenchmark) && (models || benchmark || instancePages || cameraCases || tiandituCases || terrainLodCases || terrainViewCases)))
    {
        std::fprintf(stderr, "FAIL: VMAP_TEST_WEATHER requires a standalone weather scene\n");
        return 2;
    }
    if ((skyCases || skyBenchmark) && (models || benchmark || instancePages || cameraCases || tiandituCases || terrainLodCases || terrainViewCases))
    {
        std::fprintf(stderr, "FAIL: VMAP_TEST_SKY requires a standalone sky scene\n");
        return 2;
    }
    if (cameraCases && (models || benchmark || instancePages || tiandituCases || terrainLodCases || terrainViewCases))
    {
        std::fprintf(stderr, "FAIL: VMAP_TEST_CAMERA=1 requires the standalone camera sequence\n");
        return 2;
    }
    if (tiandituCases && (models || benchmark || instancePages || skyCases || skyBenchmark || weatherCases || weatherBenchmark))
    {
        std::fprintf(stderr, "FAIL: VMAP_TEST_TIANDITU_SCENE=1 requires the standalone Tianditu sequence\n");
        return 2;
    }
    if (terrainLodCases && (models || benchmark || instancePages || skyCases || skyBenchmark || weatherCases || weatherBenchmark || tiandituCases))
    {
        std::fprintf(stderr, "FAIL: VMAP_TEST_TERRAIN_LOD=1 requires the standalone terrain LOD sequence\n");
        return 2;
    }
    if (terrainViewCases && (models || benchmark || instancePages || skyCases || skyBenchmark || weatherCases || weatherBenchmark || tiandituCases || terrainLodCases))
    {
        std::fprintf(stderr, "FAIL: VMAP_TEST_TERRAIN_VIEW=1 requires the standalone terrain view sequence\n");
        return 2;
    }
    if (instancePages && (!models || benchmark))
    {
        std::fprintf(stderr, "FAIL: VMAP_TEST_INSTANCE_PAGES=1 requires VMAP_TEST_MODEL and no FPS mode\n");
        return 2;
    }
    const bool denseBenchmark = benchmark && qEnvironmentVariable("VMAP_TEST_MODEL_FPS") == "dense";
    const bool oversizeBenchmark = benchmark && qEnvironmentVariable("VMAP_TEST_MODEL_FPS") == "oversize";
    const bool movingBenchmark = denseBenchmark || oversizeBenchmark || (benchmark && qEnvironmentVariable("VMAP_TEST_MODEL_FPS") == "moving");
    const bool limitedStorage = qEnvironmentVariable("VMAP_TEST_STORAGE_LIMIT") == "4";
    const bool reflectionBenchmark = movingBenchmark || (benchmark && qEnvironmentVariable("VMAP_TEST_MODEL_FPS") == "reflections");
    const int captureCount = benchmark || skyBenchmark || weatherBenchmark ? 0 : terrainViewCases ? TerrainViewCaptureCount : terrainLodCases ? TerrainLodCaptureCount : tiandituCases ? TiandituCaptureCount : weatherCases ? (checkGfsProfile ? GfsProfileWeatherCaptureCount : checkGfs ? GfsWeatherCaptureCount : WeatherCaptureCount) : skyCases ? SkyCaptureCount : cameraCases ? CameraCaptureCount : instancePages ? int(instanceLabels.size()) : models ? int(modelLabels.size()) : CAPTURE_COUNT;
    const auto screenshotFrames = benchmark || skyBenchmark || weatherBenchmark ? QStringList{} : qEnvironmentVariable("VK_SCREENSHOT_FRAMES").split(',');
    // Extra return snapshots must not advance the viewpoint stages.
    const auto frameNumbers = terrainViewCases ? QStringList{"420", "840", "1260", "1680", "2100"} : screenshotFrames;
    constexpr auto maxFrames = std::max(size_t(CAPTURE_COUNT), modelLabels.size());
    static_assert(maxFrames == CaptureResults::Capacity);
    CaptureResults captures;
    auto& captureFrames = captures.frames;
    if (frameNumbers.size() != captureCount)
    {
        std::fprintf(stderr, "FAIL: VK_SCREENSHOT_FRAMES must contain %d strictly increasing positive integers\n",
            captureCount);
        return 2;
    }
    for (int i = 0; i < captureCount; ++i)
    {
        bool valid = false;
        captureFrames[i] = frameNumbers[i].toInt(&valid);
        if (!valid || (terrainViewCases && !screenshotFrames.contains(frameNumbers[i])) || captureFrames[i] <= (i == 0 ? 0 : captureFrames[i - 1]))
        {
            std::fprintf(stderr, "FAIL: invalid VK_SCREENSHOT_FRAMES entry %d: %s\n",
                i + 1, qPrintable(frameNumbers[i]));
            return 2;
        }
    }
    std::printf("Screenshot frames: %s\n", qPrintable(screenshotFrames.join(',')));
    const QString directory = qEnvironmentVariable("VK_SCREENSHOT_DIR");
    const QDir output(directory);
    if (!benchmark && !skyBenchmark && !weatherBenchmark && (directory.isEmpty() || !output.exists() ||
        !output.entryList({QStringLiteral("*.ppm")}, QDir::Files).isEmpty()))
    {
        std::fprintf(stderr, "FAIL: VK_SCREENSHOT_DIR must name an existing directory without PPM files\n");
        return 2;
    }
    if (!CheckPC(argv))
    {
        std::fprintf(stderr, "FAIL: CheckPC(argv)\n");
        CloseSceneCore();
        return 2;
    }

    auto* scene = GetSceneCore()->GetSceneGraphManager()->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    if (!scene)
    {
        std::fprintf(stderr, "FAIL: CreateSceneGraph\n");
        CloseSceneCore();
        return 2;
    }
    auto* view = scene->GetMainWindow()->GetMainViewPoint();
    auto* window = scene->GetMainWindow()->ToWidget();
    auto* map = scene->GetMap();
    window->resize(1000, 700);
    if (benchmark || skyBenchmark || weatherBenchmark)
    {
        window->setWindowTitle("VMap VMapEarthLighting");
        app.setQuitOnLastWindowClosed(true);
    }
    window->show();
    map->SetEarthSelfRotate(false);
    map->SetShowAtmosphere(true);
    map->GetSpaceEnv()->GetSpaceBackGround()->SetConstellationLinesVisible(false);
    map->UpdateDate(61119.25);
    const auto angle = [&](double lon, double lat, float distance, float elevation, float azimuth = 0.0f)
    {
        SceneViewPoint point;
        point.stPos.dX = lon;
        point.stPos.dY = lat;
        point.fDistance = distance;
        point.fElev = elevation;
        point.fAzimuth = azimuth;
        view->SetViewPoint(point, 0);
    };
    IMapPoint* cameraTracked = nullptr;
    IMapLocation* location = nullptr;
    ISceneNode* board = nullptr;
    ISceneNode* metals = nullptr;
    IMapLocation* beacon = nullptr;
    IMapLocation* wall = nullptr;
    IMapLocation* denseObject = nullptr;
    IMapLocation* oversizeObject = nullptr;
    IMapLocation* instancesObject = nullptr;
    IMapLocation* baffles = nullptr;
    ISceneNode* marker = nullptr;
    ISceneNode* broadWall = nullptr;
    ISceneNode* screen = nullptr;
    ISceneNode* strip = nullptr;
    ISceneNode* mirror = nullptr;
    IMapLayer* modelLayer = nullptr;
    const auto moveBeacon = [&](double longitude, double altitude = 20.0)
    {
        ScenePos pose;
        pose.dX = longitude;
        pose.dY = 0.00065;
        pose.dZ = altitude;
        beacon->SetGeoPos(pose);
    };
    const auto moveWall = [&](bool blockReflection)
    {
        // At -387 m north, the wall intercepts only rays from the main camera.
        // At +50 m it lies in front of the beacon for both the camera and mirror.
        ScenePos pose;
        pose.dX = 90;
        pose.dY = blockReflection ? 0.00045 : -0.0035;
        pose.dZ = blockReflection ? 0 : 125;
        wall->SetGeoPos(pose);
    };
    const auto placeMirror = [&](bool outside)
    {
        ScenePos center;
        center.dX = 90;
        center.dY = outside ? -0.0038 : -0.00194;
        center.dZ = 20;
        location->SetGeoPos(center);
        location->SetSceneNode(mirror);
        modelLayer->AddSceneNode(beacon);
        map->UpdateDate(61119.20);
        angle(90, outside ? -0.002 : 0.0, 1250, outside ? 30 : 18);
    };
    QTimer motion;
    int moves = 0;
    if (models)
    {
        auto* plot = scene->GetPlot();
        auto* layer = map->CreateLayer("lighting");
        modelLayer = layer;
        location = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
        if (!plot || !layer || !location) { CloseSceneCore(); return 2; }
        if (!benchmark && !instancePages)
        {
            board = plot->LoadSceneNode(fixture.toStdString(), false);
            metals = reflectionProbe(plot, output);
            if (!board || !metals) { CloseSceneCore(); return 2; }
        }
        if (!benchmark || reflectionBenchmark)
        {
            if (directory.isEmpty() || !output.exists()) { CloseSceneCore(); return 2; }
            mirror = movingReflectionFixture(plot, output, fixture, "mirror");
            marker = denseBenchmark || oversizeBenchmark ? reflectionProbe(plot, output, oversizeBenchmark ? 352 : 256) :
                movingReflectionFixture(plot, output, fixture, "marker");
            beacon = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
            if (!mirror || !marker || !beacon) { CloseSceneCore(); return 2; }
            beacon->SetSceneNode(marker);
            moveBeacon(reflectionBenchmark ? 89.9987 : 90.012);
            if (!benchmark)
            {
                broadWall = movingReflectionFixture(plot, output, fixture, "wall");
                auto* instances = movingReflectionFixture(plot, output, fixture, "instances");
                instancesObject = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
                wall = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
                if (!wall || !broadWall || !instancesObject || !instances)
                { CloseSceneCore(); return 2; }
                wall->SetSceneNode(broadWall);
                instancesObject->SetSceneNode(instances);
                ScenePos farSide;
                farSide.dX = 90.016; farSide.dY = 0.00065; farSide.dZ = 360;
                instancesObject->SetGeoPos(farSide);
                if (!instancePages)
                {
                    screen = movingReflectionFixture(plot, output, fixture, "screen");
                    strip = movingReflectionFixture(plot, output, fixture, "strip");
                    auto* dense = reflectionProbe(plot, output, 256);
                    auto* oversize = reflectionProbe(plot, output, 352);
                    auto* panels = movingReflectionFixture(plot, output, fixture, "baffles");
                    denseObject = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
                    oversizeObject = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
                    baffles = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
                    if (!screen || !strip || !denseObject || !dense || !baffles || !panels || !oversizeObject || !oversize)
                    { CloseSceneCore(); return 2; }
                    baffles->SetSceneNode(panels);
                    ScenePos origin;
                    origin.dX = 90; origin.dY = origin.dZ = 0;
                    baffles->SetGeoPos(origin);
                    denseObject->SetSceneNode(dense);
                    oversizeObject->SetSceneNode(oversize);
                }
            }
        }
        map->SetShowAtmosphere(false);
        if (reflectionBenchmark)
        {
            placeMirror(movingBenchmark);
            if (movingBenchmark)
            {
                motion.setTimerType(Qt::PreciseTimer);
                QObject::connect(&motion, &QTimer::timeout, &app, [&] {
                    moveBeacon(90.0 + 0.0013 * std::sin(++moves * 0.04), denseBenchmark || oversizeBenchmark ? 366 : 300);
                });
                motion.start(16);
            }
        }
        else if (instancePages)
        {
            placeMirror(true);
            modelLayer->RemoveSceneNode(beacon);
            modelLayer->AddSceneNode(instancesObject);
            ScenePos blocker;
            blocker.dX = 90; blocker.dY = 0.00045; blocker.dZ = 250;
            wall->SetGeoPos(blocker);
            // Start beyond the reflection range, then first request the probe
            // during rendering when the capture sequence returns to the near view.
            angle(90, -0.002, 25000, 30);
            std::printf("instance-pages mode nodes=700 instance-page-capacity=682 marker-after-instances=1 captures=%d\n", captureCount);
        }
        else
        {
            auto* scale = plot->CreateSceneGroup(SCALE_GROUP);
            auto* satellite = plot->LoadSceneNode("Model/SJ-2/shixian-2.flt");
            if (!scale || !scale->AsSceneScaleGroup() || !satellite || !scale->AddSceneNode(satellite))
            {
                std::fprintf(stderr, "FAIL: cannot construct model scene\n");
                CloseSceneCore();
                return 2;
            }
            scale->AsSceneScaleGroup()->SetScal(30.0);
            ScenePos pos;
            pos.dX = 90.0;
            pos.dY = 0.0;
            pos.dZ = 200.0;
            location->SetGeoPos(pos);
            location->SetSceneNode(scale);
            map->UpdateDate(61119.20);
            angle(90, 0, 1050, 90);
        }
        layer->AddSceneNode(location);
    }
    else if (weatherCases || weatherBenchmark)
    {
        ApplyWeatherCase(weatherBenchmark ? 5 : 0, map, view);
        if (weatherBenchmark)
        {
            std::printf("VMapWeather FPS scene: realtime sunlit sea-level clouds atmosphere on\n");
            std::fflush(stdout);
        }
    }
    else if (skyCases || skyBenchmark)
    {
        ApplySkyCase(0, map, view);
        if (skyBenchmark)
        {
            std::printf("VMapSky FPS scene: sea-level daylight longitude 91.85 latitude -0.1 distance 20 elevation 0 MJD 61119.25 atmosphere on\n");
            std::fflush(stdout);
        }
    }
    else if (cameraCases)
    {
        map->SetShowAtmosphere(false);
        if (!ApplyCameraCase(0, map, view, scene->GetPlot(), cameraTracked, scene->GetMainWindow()->ToWindow()))
        {
            std::fprintf(stderr, "FAIL: camera sequence initialization\n");
            CloseSceneCore();
            return 2;
        }
    }
    else if (tiandituCases)
    {
        ApplyTiandituCase(0, map, view);
    }
    else if (terrainViewCases)
    {
        ApplyTerrainViewCase(0, map, view);
    }
    else if (terrainLodCases)
    {
        ApplyTerrainLodCase(0, map, view);
    }
    else
        angle(115, 18, 23000000, 89.9f);

    // Keep the fixed date/view sequence; the launch environment supplies all capture boundaries.
    constexpr std::array<const char*, CAPTURE_COUNT> labels = {
        "day-atmosphere", "day-no-atmosphere", "twilight", "night", "2D",
        "3D-resized", "near-oblique", "3D-restored", "night-equator",
        "night-later", "night-no-atmosphere", "day-clouds-next-day",
        "Shanghai-night-clear", "Pacific-night-clear", "Himalaya-clear", "Himalaya-clouds",
        "2D-after-local-terrain", "3D-after-local-terrain", "Indian-Ocean-sunglint",
        "Indian-Ocean-plus-6s", "Indian-Ocean-frozen", "Ocean-above-cloud-day", "Ocean-above-cloud-dusk",
        "Ocean-below-cloud-dusk", "Ocean-below-cloud-plus-6s"
    };
    auto& images = captures.images;
    auto& means = captures.means;
    int stage = 0;
    auto& failures = captures.failures;
    const auto check = [&](bool passed, const char* name)
    {
        captures.Check(passed, name);
    };
    QString readError;
    QTimer timeout, monitor;
    timeout.setSingleShot(true);
    QObject::connect(&timeout, &QTimer::timeout, &app, [&]
    {
        std::fprintf(stderr, "FAIL: timeout waiting for frame %d; decoder: %s\n",
            captureFrames[stage], qPrintable(readError));
        app.exit(7);
    });
    QObject::connect(&monitor, &QTimer::timeout, &app, [&]
    {
        const int frame = captureFrames[stage];
        QImageReader reader(output.filePath(QString::number(frame) + QStringLiteral(".ppm")));
        QImage image = reader.read();
        if (image.isNull())
        {
            readError = reader.errorString();
            return; // The SDK may still be writing the PPM; retry decoding it.
        }
        const qreal scale = window->devicePixelRatioF();
        const QSize expected(qRound(window->width() * scale), qRound(window->height() * scale));
        std::printf("frame %d %-21s image=%dx%d expected=%dx%d DPR=%.2f\n", frame,
        weatherCases ? WeatherCaseLabel(stage) : skyCases ? SkyCaseLabel(stage) : terrainViewCases ? TerrainViewCaseLabel(stage) : terrainLodCases ? TerrainLodCaseLabel(stage) : tiandituCases ? TiandituCaseLabel(stage) : cameraCases ? CameraCaseLabel(stage) : instancePages ? instanceLabels[stage] : models ? modelLabels[stage] : labels[stage],
            image.width(), image.height(), expected.width(), expected.height(), double(scale));
        if (image.size() != expected)
        {
            std::fprintf(stderr, "FAIL: screenshot dimensions do not match the current render window\n");
            app.exit(1);
            return;
        }
        images[stage] = image.convertToFormat(QImage::Format_RGB888);
        // Bound a stalled capture, independently of the length of the sequence.
        timeout.start(15000);
        means[stage] = centralLuminance(images[stage]);
        std::printf("  central40 luminance=%.4f /255\n", means[stage]);
        std::fflush(stdout);
        if (weatherCases)
        {
            ++stage;
            if (stage == captureCount)
            {
                monitor.stop();
                timeout.stop();
                CheckWeatherImages(captures, checkGfs, checkGfsProfile);
                QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
            }
            else ApplyWeatherCase(stage, map, view);
            return;
        }
        if (skyCases)
        {
            ++stage;
            if (stage == SkyCaptureCount)
            {
                monitor.stop();
                timeout.stop();
                CheckSkyImages(captures);
                QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
            }
            else ApplySkyCase(stage, map, view);
            return;
        }
        if (cameraCases)
        {
            // The renderer writes the completed frame's ground/projection facts
            // before this boundary. Keep these markers in the same stderr stream.
            std::fprintf(stderr, "Camera capture: index %d frame %d label %s\n", stage, frame, CameraCaseLabel(stage));
            std::fflush(stderr);
            ++stage;
            if (stage == CameraCaptureCount)
            {
                monitor.stop();
                timeout.stop();
                CheckCameraImages(captures);
                QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
            }
            else if (!ApplyCameraCase(stage, map, view, scene->GetPlot(), cameraTracked, scene->GetMainWindow()->ToWindow()))
            {
                std::fprintf(stderr, "FAIL: camera tracking fixture\n");
                app.exit(1);
            }
            return;
        }
        if (tiandituCases)
        {
            std::fprintf(stderr, "Tianditu capture: index %d frame %d label %s\n", stage, frame, TiandituCaseLabel(stage));
            std::fflush(stderr);
            ++stage;
            if (stage == TiandituCaptureCount)
            {
                monitor.stop();
                timeout.stop();
                CheckTiandituImages(captures);
                QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
            }
            else ApplyTiandituCase(stage, map, view);
            return;
        }
        if (terrainViewCases)
        {
            std::fprintf(stderr, "Terrain view capture: index %d frame %d label %s\n", stage, frame, TerrainViewCaseLabel(stage));
            std::fflush(stderr);
            ++stage;
            if (stage == TerrainViewCaptureCount)
            {
                monitor.stop();
                timeout.stop();
                CheckTerrainViewImages(captures);
                std::fflush(stdout);
                QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
            }
            else ApplyTerrainViewCase(stage, map, view);
            return;
        }
        if (terrainLodCases)
        {
            std::fprintf(stderr, "Terrain LOD capture: index %d frame %d label %s\n", stage, frame, TerrainLodCaseLabel(stage));
            std::fflush(stderr);
            ++stage;
            if (stage == TerrainLodCaptureCount)
            {
                monitor.stop();
                timeout.stop();
                CheckTerrainLodImages(captures);
                QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
            }
            else ApplyTerrainLodCase(stage, map, view);
            return;
        }
        if (instancePages)
        {
            // Populate the first instance page before appending the receiver,
            // marker and real blocker; the target cannot fit in that first page.
            switch (stage++)
            {
            case 0: angle(90, -0.002, 1250, 30); break;
            case 1:
                moveBeacon(90.0013, 300);
                modelLayer->AddSceneNode(beacon);
                break;
            case 2: moveBeacon(89.9987, 300); break;
            case 3: modelLayer->AddSceneNode(wall); break;
            case 4: modelLayer->RemoveSceneNode(wall); break;
            case 5: modelLayer->RemoveSceneNode(beacon); break;
            case 6:
            {
                monitor.stop();
                timeout.stop();
                CheckInstancePages(captures, int(instanceLabels.size()));
                std::fflush(stdout);
                QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
                break;
            }
            }
            return;
        }
        if (models)
        {
            switch (stage++)
            {
            case 0: angle(90, 0.00113, 1140, 58); break;
            case 1:
                location->SetSceneNode(board);
                angle(90, 0, 1150, 90);
                map->UpdateDate(61119.11);
                break;
            case 2: map->UpdateDate(61119.39); break;
            case 3: map->UpdateDate(61119.75); break;
            case 4: map->UpdateDate(61119.11); break;
            case 5:
                location->SetSceneNode(metals);
                map->UpdateDate(61119.18);
                break;
            case 6: angle(90, 0.0024, 1320, 37); break;
            // At 90 E near the March equinox, sunset is close to 12:07 UTC.
            case 7: map->UpdateDate(61119.505); break;
            case 8: map->ChangeMapType(MAP_2D); break;
            case 9:
                map->ChangeMapType(MAP_3D);
                map->UpdateDate(61119.18);
                angle(90, 0, 1150, 90);
                break;
            case 10: placeMirror(false); break;
            case 11: moveBeacon(89.9987); break;
            case 12: moveBeacon(90.0013); break;
            case 13: moveBeacon(90.012); break;
            case 14: modelLayer->RemoveSceneNode(location); break;
            case 15: moveBeacon(90.0013); break;
            case 16: moveBeacon(89.9987); break;
            case 17: moveBeacon(90.012); break;
            case 18: window->resize(1150, 805); moveBeacon(90.0013); break;
            case 19: window->resize(1000, 700); break;
            case 20: map->AlwasOnTop(true); break;
            case 21: map->AlwasOnTop(false); break;
            case 22: modelLayer->RemoveSceneNode(beacon); break;
            case 23:
            {
                // The entire beacon is above the upper frustum plane at this pitch.
                // Its virtual image is inside the frame, on the near half of the sea.
                moveBeacon(89.9987, 300);
                placeMirror(true);
                modelLayer->AddSceneNode(location);
                break;
            }
            case 24: moveBeacon(90.0013, 300); break;
            case 25:
                // The smaller elevation increases water's Fresnel reflection. The
                // beacon's base remains above the upper plane of the 30-degree FOV.
                modelLayer->RemoveSceneNode(location);
                angle(90, -0.0065, 1250, 20);
                moveBeacon(90.00185, 310);
                break;
            case 26: moveBeacon(89.99815, 310); break;
            case 27: modelLayer->RemoveSceneNode(beacon); break;
            case 28:
                moveBeacon(90.0013);
                placeMirror(false);
                modelLayer->AddSceneNode(location);
                moveWall(false);
                modelLayer->AddSceneNode(wall);
                break;
            case 29: moveWall(true); break;
            case 30: moveWall(false); break;
            case 31: modelLayer->RemoveSceneNode(beacon); break;
            case 32:
            {
                // This screen intercepts the focus-to-beacon line at about 33 m,
                // while the actual reflected ray passes to the side, well above it.
                ScenePos pose;
                pose.dX = 90; pose.dY = -0.0017; pose.dZ = 20;
                wall->SetSceneNode(screen);
                wall->SetGeoPos(pose);
                moveBeacon(90.0013, 300);
                placeMirror(true);
                break;
            }
            case 33: moveBeacon(89.9987, 300); break;
            case 34:
            {
                ScenePos pose;
                pose.dX = 90; pose.dY = 0.00045; pose.dZ = 250;
                wall->SetSceneNode(broadWall);
                wall->SetGeoPos(pose);
                break;
            }
            case 35:
                modelLayer->RemoveSceneNode(wall);
                beacon->SetSceneNode(strip);
                moveBeacon(90.00136, 300);
                break;
            case 36: moveBeacon(89.99864, 300); break;
            case 37:
            case 38:
            {
                ScenePos pose;
                pose.dX = stage == 38 ? 90.0013 : 89.9987;
                pose.dY = 0.00065; pose.dZ = 366;
                denseObject->SetGeoPos(pose);
                if (stage == 38) modelLayer->AddSceneNode(denseObject);
                else modelLayer->RemoveSceneNode(beacon);
                break;
            }
            case 39: modelLayer->RemoveSceneNode(denseObject); break;
            case 40:
                beacon->SetSceneNode(marker);
                moveBeacon(90.0013, 300);
                modelLayer->AddSceneNode(baffles);
                modelLayer->AddSceneNode(beacon);
                break;
            case 41: moveBeacon(89.9987, 300); break;
            case 42: modelLayer->AddSceneNode(wall); break;
            case 43: modelLayer->RemoveSceneNode(wall); break;
            case 44: modelLayer->RemoveSceneNode(beacon); break;
            case 45:
                // Preserve the dense sphere and three additional metal spheres
                // with the same visible dense-sphere position.
                modelLayer->RemoveSceneNode(baffles);
                beacon->SetSceneNode(metals);
                moveBeacon(90.012, 360);
                modelLayer->AddSceneNode(beacon);
                modelLayer->AddSceneNode(denseObject);
                break;
            case 46: modelLayer->RemoveSceneNode(beacon); break;
            case 47:
            case 48:
            case 49:
            case 50:
            {
                ScenePos pose;
                pose.dX = stage == 49 ? 90.0013 : stage == 50 ? 89.9987 : 90.012;
                pose.dY = 0.00065; pose.dZ = stage == 49 || stage == 50 ? 366 : 360;
                oversizeObject->SetGeoPos(pose);
                if (stage == 48) modelLayer->AddSceneNode(oversizeObject);
                if (stage == 49) modelLayer->RemoveSceneNode(denseObject);
                if (stage == 51)
                {
                    beacon->SetSceneNode(marker);
                    moveBeacon(90.0013, 300);
                    modelLayer->AddSceneNode(baffles);
                    modelLayer->AddSceneNode(beacon);
                }
                break;
            }
            case 51: moveBeacon(89.9987, 300); break;
            case 52: modelLayer->AddSceneNode(wall); break;
            case 53: modelLayer->RemoveSceneNode(wall); break;
            case 54: modelLayer->RemoveSceneNode(beacon); break;
            case 55:
                modelLayer->RemoveSceneNode(baffles);
                modelLayer->AddSceneNode(denseObject);
                modelLayer->AddSceneNode(instancesObject);
                window->resize(1150, 805);
                break;
            case 56: window->resize(1000, 700); break;
            case 57:
                modelLayer->RemoveSceneNode(denseObject);
                modelLayer->RemoveSceneNode(oversizeObject);
                modelLayer->RemoveSceneNode(instancesObject);
                break;
            case 58:
                modelLayer->RemoveSceneNode(location);
                // The shipped OBJ references missing PNGs, unlike the cached FLT conversion.
                // The launcher also checks the user's map actually bound all eight images.
                check(map->LoadUserMap("Model/SJ-2/out.obj", true), "user map accepts the original OBJ");
                break;
            case 59:
            {
                monitor.stop();
                timeout.stop();
                CheckModels(captures, scale, limitedStorage);
                QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
                break;
            }
            }
            return;
        }
        switch (stage++)
        {
        case 0: map->SetShowAtmosphere(false); break;
        case 1: map->SetShowAtmosphere(true); map->UpdateDate(61119.46); break;
        case 2: map->UpdateDate(61119.75); break;
        case 3: map->ChangeMapType(MAP_2D); break;
        case 4:
            map->ChangeMapType(MAP_3D); map->UpdateDate(61119.25); window->resize(1170, 660); break;
        case 5: angle(120, 22, 4000000, 46); break;
        case 6: window->resize(1000, 700); angle(115, 18, 23000000, 89.9f); break;
        case 7: map->UpdateDate(61119.65); angle(114, 0, 23000000, 89.9f); break;
        case 8: map->UpdateDate(61119.69); break;
        case 9: map->SetShowAtmosphere(false); break;
        case 10:
            map->SetShowAtmosphere(true); map->UpdateDate(61120.25);
            angle(115, 18, 23000000, 89.9f); break;
        case 11:
            map->SetShowAtmosphere(false); map->UpdateDate(61119.75);
            angle(121.48, 31.23, 2000000, 89.9f); break;
        case 12: angle(155, 31.23, 2000000, 89.9f); break;
        case 13: map->UpdateDate(61119.25); angle(87, 28, 160000, 9); break;
        case 14: map->SetShowAtmosphere(true); break;
        case 15:
            map->ChangeMapType(MAP_2D); map->UpdateDate(61119.75);
            angle(115, 18, 23000000, 89.9f); break;
        case 16:
            map->ChangeMapType(MAP_3D); map->UpdateDate(61119.25);
            angle(115, 18, 23000000, 89.9f); break;
        case 17:
            map->SetShowAtmosphere(false); angle(91.85, -0.1, 25000, 89.9f); break;
        case 18:
            map->UpdateDate(61119.25 + 6.0 / 86400.0); break;
        case 19:
            map->UpdateDate(61119.25); break;
        case 20:
            map->SetShowAtmosphere(true);
            // Heading 270 looks west: eye is east of the target, over open water.
            // At roughly 13 km this oblique view looks down from above cloud tops.
            angle(91.85, -0.1, 80000, 9, 270); break;
        case 21:
            map->UpdateDate(61119.49); break;
        case 22:
            // About 0.52 km above the sea, below the cloud base, at the same sunset.
            angle(91.85, -0.1, 6000, 5, 270); break;
        case 23:
            map->UpdateDate(61119.49 + 6.0 / 86400.0); break;
        case 24:
        {
            monitor.stop();
            timeout.stop();
            CheckEarth(captures);
            std::fflush(stdout);
            QTimer::singleShot(350, &app, [&] { app.exit(failures ? 1 : 0); });
            break;
        }
        }
    });
    if (!benchmark && !skyBenchmark && !weatherBenchmark)
    {
        timeout.start(60000);
        monitor.start(12);
    }
    scene->Run();
    const int result = app.exec();
    motion.stop();
    if (movingBenchmark) std::printf("Offscreen beacon updates: %d\n", moves);
    monitor.stop();
    timeout.stop();
    CloseSceneCore();
    const int finalResult = result ? result : (stage == captureCount && failures == 0 ? 0 : 1);
    std::printf("EarthLighting: captures=%d/%d failures=%d result=%d\n", stage, captureCount, failures, finalResult);
    std::fflush(stdout);
    return finalResult;
}

#include "EarthLightingCamera.h"
#include "EarthLightingTest.h"
#include <Plot/Map/IMap.h>
#include <SceneGraph/IViewPort.h>
#include <Plot/Map/IMapPoint.h>
#include <Plot/Map/IMapLayer.h>
#include <Plot/NodeCreate.h>
#include <array>
#include <algorithm>
#include <QCoreApplication>
#include <QWheelEvent>
#include <QWindow>
#include <cstdio>
#ifdef _WIN32
#include <windows.h>
#endif

namespace EarthLightingTest
{
namespace
{
struct CameraCase
{
    const char* label;
    double longitude, latitude;
    float distance, elevation;
};
constexpr std::array<CameraCase, CameraCaptureCount> cases{{
    {"ocean-floor", 91.85, -0.1, 1, 90},
    {"ocean-below", 91.85, -0.1, 20, -30},
    {"ocean-grazing", 91.85, -0.1, 20, 0},
    // Stay at latitude >= 60 so this samples the global surface coverage instead of local terrain patches.
    {"global-mountain", 145, 62, 1, 90},
    {"local-mountain", 87, 28, 1, 90},
    {"mountain-below", 87, 28, 100, -30},
    {"date-line", 179.999, 0, 1, 90},
    {"polar-ocean", 45, 80, 1, 90},
    {"map-2D", 87, 28, 1, 90},
    {"map-3D-restored", 87, 28, 1, 90},
    {"far-restored", 87, 28, 10000000, 90},
    {"ocean-reentered", 91.85, -0.1, 1, 90},
    {"ocean-low-oblique", 91.85, -0.1, 3, 45},
    {"ocean-reference", 91.85, -0.1, 200, 90},
    {"track-below-ocean", 91.85, -0.1, 1, 90},
    {"track-moved-below", 91.85, -0.1, 1, 90},
    {"track-released", 91.85, -0.1, 1, 90},
    {"mountain-horizon", 87, 28, 20, 0},
    {"mountain-wheel-start", 87, 28, 1, 90},
    {"mountain-wheel-out", 87, 28, 1, 90},
    {"global-mountain-revisit", 145, 62, 1, 90},
    {"global-mountain-settled", 145, 62, 1, 90}
}};

bool SendCameraWheel(QWindow* window, int pulse)
{
    if (!window) return false;
#ifdef _WIN32
    HWND handle = reinterpret_cast<HWND>(window->winId());
    DWORD process = 0;
    if (!GetWindowThreadProcessId(handle, &process) || process != GetCurrentProcessId()) return false;
    const auto position = window->mapToGlobal(QPoint(window->width() / 2, window->height() / 2));
    const bool sent = PostMessageW(handle, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA),
        MAKELPARAM(position.x(), position.y())) != FALSE;
#else
    const QPointF position(window->width() / 2.0, window->height() / 2.0);
    QCoreApplication::postEvent(window, new QWheelEvent(position, window->mapToGlobal(position.toPoint()),
        QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false));
    const bool sent = true;
#endif
    std::fprintf(stderr, "Camera wheel: pulse %d sent %d\n", pulse, int(sent));
    std::fflush(stderr);
    return sent;
}

}

const char* CameraCaseLabel(int index)
{
    return cases[index].label;
}

bool ApplyCameraCase(int index, IMap* map, IViewPort* view, IPlot* plot, IMapPoint*& tracked, QWindow* window)
{
    const auto& pose = cases[index];
    if (index == 19)
    {
        // Use one normal wheel notch from the actual corrected camera. The
        // requested orbit centre stays at zero altitude, matching a user who
        // zoomed into mountainous terrain and then tries to move back out.
        return SendCameraWheel(window, 0);
    }
    if (index == 21) return true; // Keep the same camera for the delayed tile check.
    if (index == 17) map->SetShowAtmosphere(true);
    if (index == 20) map->SetShowAtmosphere(false);
    view->SetTrackNode(nullptr);
    map->ChangeMapType(index == 8 ? MAP_2D : MAP_3D);
    SceneViewPoint point;
    point.stPos.dX = pose.longitude;
    point.stPos.dY = pose.latitude;
    point.fDistance = pose.distance;
    point.fElev = pose.elevation;
    point.fAzimuth = 0;
    view->SetViewPoint(point, 0);
    if (index == 14 || index == 15)
    {
        if (!tracked)
        {
            tracked = PlotCreate::Node<IMapPoint>(plot, "IMapPoint");
            auto* layer = map->CreateLayer("camera-track");
            if (!tracked || !layer) return false;
            tracked->GetDrawPoint()->SetPointSize(1.0f);
            layer->AddSceneNode(tracked);
        }
        ScenePos target;
        target.dX = index == 14 ? 91.85 : 91.8502;
        target.dY = -0.1;
        target.dZ = index == 14 ? -20 : -50;
        tracked->GetDrawPoint()->SetMultPos({target});
        view->SetTrackNode(tracked);
    }
    return true;
}

void CheckCameraImages(CaptureResults& captures)
{
    // The reference looks straight down at the same sunlit ocean from 200 m.
    // A near plane beyond the 1 m eye clips the foreground and exposes black
    // space. Compare the scene itself, independently of renderer diagnostics.
    const double reference = captures.means[13];
    captures.Check(reference > 1.0, "camera ocean reference contains a lit surface");
    for (const int index : {0, 11, 16})
    {
        const double minimum = std::max(0.5, reference * 0.1);
        captures.Check(captures.means[index] > minimum, CameraCaseLabel(index));
    }
    captures.Check(rgbDifference(captures.images[4], captures.images[10]) > 0.1,
        "camera near terrain and restored far view differ");
    captures.Check(captures.means[17] > 1.0, "daylight mountain horizon remains visible");
    const auto& horizon = captures.images[17];
    const int bandWidth = horizon.width() * 8 / 10;
    const int bandHeight = horizon.height() / 4;
    captures.Check(rgbDifference(horizon.copy(horizon.width() / 10, 0, bandWidth, bandHeight),
        horizon.copy(horizon.width() / 10, horizon.height() - bandHeight, bandWidth, bandHeight)) > 1.0,
        "mountain horizon has distinct upper and lower image bands");
    std::printf("Camera settled global terrain RGB change %.6f\n",
        rgbDifference(captures.images[20], captures.images[21]));
    const auto& settled = captures.images[21];
    std::size_t samples = 0, dark = 0, lit = 0;
    for (int y = settled.height() / 10; y < settled.height() * 9 / 10; ++y)
    {
        const auto* row = settled.constScanLine(y);
        for (int x = settled.width() / 10; x < settled.width() * 9 / 10; ++x)
        {
            const auto* pixel = row + 3 * x;
            ++samples;
            if (pixel[0] < 16 && pixel[1] < 16 && pixel[2] < 16) ++dark;
            if (rec709(pixel[0], pixel[1], pixel[2]) >= 32.0) ++lit;
        }
    }
    const double darkFraction = static_cast<double>(dark) / samples;
    const double litFraction = static_cast<double>(lit) / samples;
    std::printf("Camera settled global terrain dark fraction %.8f lit fraction %.8f samples %zu\n",
        darkFraction, litFraction, samples);
    captures.Check(litFraction > 0.5, "settled global close terrain contains lit ground");
    captures.Check(darkFraction < 0.005, "settled global close terrain has no dark holes");
}

namespace
{
constexpr std::array<const char*, TiandituCaptureCount> tiandituLabels{
    "china-global", "china-local-overview", "china-ground-clearance",
    "himalaya-overview", "himalaya-horizon", "himalaya-settled", "northeast-overview"
};
}

const char* TiandituCaseLabel(int index)
{
    return tiandituLabels[index];
}

void ApplyTiandituCase(int index, IMap* map, IViewPort* view)
{
    map->ChangeMapType(MAP_3D);
    map->SetShowAtmosphere(false);
    map->UpdateDate(60847.1666667); // Fixed daytime UTC for repeatable imagery and terrain lighting.
    SceneViewPoint point;
    point.fAzimuth = 0;
    switch (index)
    {
    case 0: point.stPos.dX = 116.18; point.stPos.dY = 31.07; point.fDistance = 8000000; point.fElev = 89.9f; break;
    case 1: point.stPos.dX = 116.18; point.stPos.dY = 31.07; point.fDistance = 20000; point.fElev = 89.9f; break;
    case 2: point.stPos.dX = 116.18; point.stPos.dY = 31.07; point.fDistance = 1; point.fElev = 0; break;
    case 3: point.stPos.dX = 87; point.stPos.dY = 28; point.fDistance = 18000; point.fElev = 89.9f; break;
    case 4: point.stPos.dX = 87; point.stPos.dY = 28; point.fDistance = 1; point.fElev = 0; break;
    case 5: point.stPos.dX = 87; point.stPos.dY = 28; point.fDistance = 18000; point.fElev = 89.9f; break;
    default: point.stPos.dX = 123; point.stPos.dY = 52; point.fDistance = 18000; point.fElev = 89.9f; break;
    }
    view->SetViewPoint(point, 0);
}

void CheckTiandituImages(CaptureResults& captures)
{
    for (int i = 0; i < TiandituCaptureCount; ++i)
        captures.Check(captures.means[i] > 1.0, TiandituCaseLabel(i));
    captures.Check(rgbDifference(captures.images[0], captures.images[1]) > 0.1,
        "Tianditu global and local China views differ");
    captures.Check(rgbDifference(captures.images[1], captures.images[2]) > 0.1,
        "Tianditu local overview and corrected near-ground view differ");
    captures.Check(rgbDifference(captures.images[3], captures.images[4]) > 0.1,
        "Tianditu Himalayan overview and horizon views differ");
    captures.Check(rgbDifference(captures.images[3], captures.images[5]) <= 0.01,
        "Tianditu repeated Himalayan overview is stable");
    const auto meanRegion = [](const QImage& image, double left, double right, double top, double bottom)
    {
        const int x0 = qRound(left * image.width()), x1 = qRound(right * image.width());
        const int y0 = qRound(top * image.height()), y1 = qRound(bottom * image.height());
        double sum = 0;
        std::size_t count = 0;
        for (int y = y0; y < y1; ++y)
        {
            const auto* row = image.constScanLine(y);
            for (int x = x0; x < x1; ++x)
            {
                const auto* pixel = row + 3 * x;
                sum += rec709(pixel[0], pixel[1], pixel[2]);
                ++count;
            }
        }
        return count ? sum / count : 0.0;
    };
    const double chinaWest = meanRegion(captures.images[0], 0.12, 0.23, 0.25, 0.36);
    const double westPacific = meanRegion(captures.images[0], 0.75, 0.86, 0.64, 0.75);
    std::printf("Tianditu China-west / west-Pacific luminance %.3f / %.3f\n", chinaWest, westPacific);
    captures.Check(chinaWest > westPacific + 10.0,
        "Tianditu global scene keeps China land over west-Pacific ocean");
}

namespace
{
constexpr std::array<const char*, TerrainLodCaptureCount> terrainLodLabels{
    "dabie-20km", "dabie-4p5km", "dabie-near", "dabie-20km-return",
    "tile-pan-east", "area-boundary-west", "tile-pan-west", "dabie-return"
};
}

const char* TerrainLodCaseLabel(int index)
{
    return terrainLodLabels[index];
}

void ApplyTerrainLodCase(int index, IMap* map, IViewPort* view)
{
    map->ChangeMapType(MAP_3D);
    map->SetShowAtmosphere(false);
    map->UpdateDate(60847.1666667);
    SceneViewPoint point;
    point.stPos.dY = 31.07;
    point.fAzimuth = 0;
    point.fElev = 89.9f;
    switch (index)
    {
    case 0:
    case 3: point.stPos.dX = 116.18; point.fDistance = 20000; break;
    case 1: point.stPos.dX = 116.18; point.fDistance = 4500; break;
    case 2: point.stPos.dX = 116.18; point.stPos.dZ = 1430; point.fDistance = 160; break;
    case 4: point.stPos.dX = 116.65; point.fDistance = 20000; break;
    case 5: point.stPos.dX = 115.3125; point.fDistance = 20000; break;
    case 6: point.stPos.dX = 114.8; point.fDistance = 20000; break;
    default: point.stPos.dX = 116.18; point.fDistance = 20000; break;
    }
    view->SetViewPoint(point, 0);
}

void CheckTerrainLodImages(CaptureResults& captures)
{
    for (int i = 0; i < TerrainLodCaptureCount; ++i)
        captures.Check(captures.means[i] > 1.0, TerrainLodCaseLabel(i));
    captures.Check(rgbDifference(captures.images[0], captures.images[1]) > 0.05,
        "terrain LOD overview and mid-altitude views differ");
    captures.Check(rgbDifference(captures.images[1], captures.images[2]) > 0.05,
        "terrain LOD mid-altitude and near-ground views differ");
    captures.Check(rgbDifference(captures.images[0], captures.images[7]) <= 0.01,
        "terrain LOD return view is visually stable");
}

const char* TerrainViewCaseLabel(int index)
{
    constexpr std::array labels{"dabie-horizon-north", "dabie-horizon-east",
        "dabie-horizon-south", "dabie-horizon-north-return", "dabie-horizon-east-offset-return"};
    return labels[index];
}

void ApplyTerrainViewCase(int index, IMap* map, IViewPort* view)
{
    map->ChangeMapType(MAP_3D);
    map->SetShowAtmosphere(false);
    map->UpdateDate(60847.1666667);
    SceneViewPoint point;
    point.stPos.dX = 116.18;
    point.stPos.dY = 31.07;
    point.stPos.dZ = 1590;
    point.fDistance = 1;
    point.fElev = 0;
    // MapControl convention: 0 north, 90 east, 180 south.
    constexpr std::array azimuths{0.0f, 90.0f, 180.0f, 0.0f, 93.0f};
    point.fAzimuth = azimuths[index];
    view->SetViewPoint(point, 0);
    std::fprintf(stderr, "Terrain view start: index %d label %s azimuth %.1f elevation %.1f distance %.1f\n",
        index, TerrainViewCaseLabel(index), double(point.fAzimuth), double(point.fElev), double(point.fDistance));
    std::fflush(stderr);
}

void CheckTerrainViewImages(CaptureResults& captures)
{
    for (int i = 0; i < TerrainViewCaptureCount; ++i)
    {
        captures.Check(captures.means[i] > 1.0, TerrainViewCaseLabel(i));
        const auto& image = captures.images[i];
        double gradient = 0;
        int count = 0;
        // Inspect foreground terrain as well as the visible mountain horizon.
        for (int y = image.height() / 2; y < image.height() * 4 / 5; ++y)
            for (int x = image.width() * 2 / 5; x < image.width() * 3 / 5; ++x)
            {
                const auto* pixel = image.constScanLine(y) + 3 * x;
                const auto* next = pixel + 3;
                for (int c = 0; c < 3; ++c) gradient += std::abs(int(next[c]) - int(pixel[c]));
                count += 3;
            }
        const double texture = count ? gradient / count : 0;
        std::printf("Terrain view center texture: index %d gradient %.6f\n", i, texture);
        captures.Check(texture > 0.08, "terrain view center contains rendered surface texture");
    }
    captures.Check(rgbDifference(captures.images[0], captures.images[1]) > 0.01,
        "terrain view in-place east rotation changes the rendered view");
    captures.Check(rgbDifference(captures.images[1], captures.images[2]) > 0.01,
        "terrain view in-place south rotation changes the rendered view");
    captures.Check(rgbDifference(captures.images[0], captures.images[3]) <= 0.01,
        "terrain view return direction is visually stable");
}

}

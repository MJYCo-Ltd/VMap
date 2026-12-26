#include "EarthLightingSky.h"
#include <Detail/UtcTime.h>
#include "EarthLightingTest.h"
#include <Plot/Map/IMap.h>
#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Plot/Map/SpaceEnv/ISpaceBackGround.h>
#include <SceneGraph/IViewPort.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <vector>
#include <QDateTime>

namespace EarthLightingTest
{
namespace
{
constexpr std::array<const char*, SkyCaptureCount> labels{{
    "ground-day-deep-on", "ground-day-deep-off", "ground-night-deep-on", "ground-night-deep-off",
    "ground-night-restored", "ground-day-restored", "orbit-day-deep-on", "orbit-day-deep-off",
    "ground-from-orbit", "no-air-deep-on", "no-air-deep-off", "no-air-deep-restored",
    "ground-air-restored", "ocean-cloud-day", "ocean-cloud-next-day", "ocean-cloud-dusk",
    "rise-day-40km", "rise-day-60km", "rise-day-120km",
    "planet-matrix-front", "planet-matrix-behind"
}};

QImage SkyRegion(const QImage& image)
{
    return image.copy(image.width() / 10, image.height() / 20,
        image.width() * 8 / 10, image.height() * 7 / 20);
}
}

const char* SkyCaseLabel(int index)
{
    return labels[index];
}

void ApplySkyCase(int index, IMap* map, IViewPort* view)
{
    if (index >= 19)
    {
        if (index == 19)
        {
            map->ChangeMapType(MAP_3D);
            map->SetLockView(true);
            map->SetEarthSelfRotate(false);
            map->SetShowAtmosphere(false);
            // The synthetic Mars size changes LOD and refreshes the fixed-date planet cache.
            map->UpdateDate(61119.25);
            auto* background = map->GetSpaceEnv()->GetSpaceBackGround();
            background->SetMaxVisibleMagnitude(0);
            background->SetMilkywayVisible(false);
            background->SetStarNamesVisible(false);
            background->SetConstellationNamesVisible(false);
            background->SetBoundariesVisible(false);
            background->SetConstellationLinesVisible(false);
            // Right-handed orthogonal rotation: matrix * +X = +Z; +X * matrix = -Z.
            const double values[3][3] = {{0, 0, -1}, {0, 1, 0}, {1, 0, 0}};
            background->UpdateMatrix(Math::CMatrix(values, 3, 3));
            std::vector<Math::CVector> positions(11, Math::CVector(0.0, 0.0, 0.0));
            // Resolved Mars disk, slightly below image centre due to the camera's +X offset.
            positions[3] = Math::CVector(60000000.0, 0.0, 0.0);
            background->UpdatePos(positions);
        }
        SceneViewPoint point;
        point.stPos.dX = 0.0;
        point.stPos.dY = 0.0;
        point.stPos.dZ = 250000.0;
        point.fDistance = 20.0f;
        point.fElev = 0.0f;
        point.fAzimuth = index == 19 ? 0.0f : 180.0f;
        view->SetTrackNode(nullptr);
        view->SetViewPoint(point, 0);
        return;
    }
    if (index >= 16)
    {
        if (index == 16)
        {
            map->ChangeMapType(MAP_3D);
            map->SetShowAtmosphere(true);
            map->UpdateDate(61119.25);
            auto* background = map->GetSpaceEnv()->GetSpaceBackGround();
            background->SetMaxVisibleMagnitude(8);
            background->SetMilkywayVisible(false);
            background->SetStarNamesVisible(false);
            background->SetConstellationNamesVisible(false);
            background->SetBoundariesVisible(false);
            background->SetConstellationLinesVisible(true);
            view->SetTrackNode(nullptr);
        }
        SceneViewPoint point;
        point.stPos.dX = 91.85;
        point.stPos.dY = -0.1;
        point.stPos.dZ = index == 16 ? 40000.0 : index == 17 ? 60000.0 : 120000.0;
        point.fDistance = 20.0f;
        point.fElev = 0.0f;
        point.fAzimuth = 0.0f;
        view->SetViewPoint(point, 0);
        return;
    }
    map->ChangeMapType(MAP_3D);
    map->SetShowAtmosphere(index < 9 || index > 11);
    const bool deep = index != 1 && index != 3 && index != 7 && index != 10;
    auto* background = map->GetSpaceEnv()->GetSpaceBackGround();
    // Keep the background and its sun/moon enabled. Only vary distant sky
    // detail, so identical daylight images cannot be caused by hiding all sky.
    background->SetMaxVisibleMagnitude(deep ? 8 : 0);
    background->SetMilkywayVisible(deep);
    background->SetStarNamesVisible(deep);
    background->SetConstellationNamesVisible(deep);
    background->SetBoundariesVisible(deep);
    background->SetConstellationLinesVisible(deep);
    map->UpdateDate(index >= 2 && index <= 4 ? 61119.75 :
        index == 14 ? 61120.25 : index == 15 ? 61119.49 : 61119.25);
    SceneViewPoint point;
    point.stPos.dX = 91.85;
    point.stPos.dY = -0.1;
    point.stPos.dZ = index == 6 || index == 7 ? 250000.0 : 0.0;
    point.fDistance = index >= 13 ? 6000.0f : 20.0f;
    point.fElev = index >= 13 ? 5.0f : 0.0f;
    point.fAzimuth = index >= 13 ? 270.0f : 0.0f;
    view->SetTrackNode(nullptr);
    view->SetViewPoint(point, 0);
}

void CheckSkyImages(CaptureResults& captures)
{
    const auto& images = captures.images;
    // Signed disk gain detects reversed multiplication; upper sky is the control.
    double diskGain = 0.0, controlDifference = 0.0;
    std::size_t diskPixels = 0, controlPixels = 0, brighterDiskPixels = 0;
    for (int y = 0; y < images[19].height() * 7 / 10; ++y)
    {
        const auto* front = images[19].constScanLine(y);
        const auto* behind = images[20].constScanLine(y);
        for (int x = 0; x < images[19].width(); ++x)
        {
            const double gain = rec709(front[3*x], front[3*x+1], front[3*x+2]) -
                rec709(behind[3*x], behind[3*x+1], behind[3*x+2]);
            if (x >= images[19].width() * 3 / 10 && x < images[19].width() * 7 / 10 &&
                y >= images[19].height() * 3 / 10)
            {
                diskGain += gain;
                brighterDiskPixels += gain > 8.0;
                ++diskPixels;
            }
            else if (y < images[19].height() * 3 / 10)
            {
                controlDifference += std::abs(gain);
                ++controlPixels;
            }
        }
    }
    diskGain /= diskPixels;
    controlDifference /= controlPixels;
    std::printf("Planet matrix front/behind central40 luminance gain %.8f brighter8 %zu upper30 difference %.8f\n",
        diskGain, brighterDiskPixels, controlDifference);
    captures.Check(diskGain > 1.0 && brighterDiskPixels > 100,
        "matrix-times-vector places the synthetic Mars disk in the north-facing image");
    captures.Check(controlDifference < 0.05,
        "planet front/back change leaves the surrounding upper sky unchanged");
    const double dayDifference = rgbDifference(SkyRegion(images[0]), SkyRegion(images[1]));
    const double nightDifference = rgbDifference(SkyRegion(images[2]), SkyRegion(images[3]));
    const double orbitDifference = rgbDifference(SkyRegion(images[6]), SkyRegion(images[7]));
    const double noAirDifference = rgbDifference(SkyRegion(images[9]), SkyRegion(images[10]));
    std::printf("Sky distant detail upper region RGB difference day %.8f night %.8f orbit %.8f no-air %.8f\n",
        dayDifference, nightDifference, orbitDifference, noAirDifference);
    // Include the horizon and both screen edges. A mean difference over a
    // cropped sky can miss a few fully visible stars or names at the horizon.
    int dayPeak = 0;
    std::size_t dayChanged = 0;
    double daySum = 0.0;
    const int dayRows = images[0].height() / 2;
    for (int y = 0; y < dayRows; ++y)
    {
        const auto* enabled = images[0].constScanLine(y);
        const auto* disabled = images[1].constScanLine(y);
        for (int x = 0; x < images[0].width(); ++x)
        {
            int peak = 0;
            for (int channel = 0; channel < 3; ++channel)
            {
                const int difference = std::abs(int(enabled[3 * x + channel]) - int(disabled[3 * x + channel]));
                peak = std::max(peak, difference);
                daySum += difference;
            }
            dayPeak = std::max(dayPeak, peak);
            dayChanged += peak > 2;
        }
    }
    const double dayPixels = double(images[0].width()) * dayRows;
    std::printf("Daylight distant detail complete upper half RGB mean %.8f channel peak %d changed-above-2 %zu pixels %.0f\n",
        daySum / (3.0 * dayPixels), dayPeak, dayChanged, dayPixels);
    captures.Check(dayChanged == 0 && dayPeak <= 2,
        "daylight ground sky and horizon hide distant objects and sky names");
    captures.Check(nightDifference > 0.05, "night ground sky restores the requested distant detail");
    captures.Check(orbitDifference > 0.05, "above-atmosphere sky restores the requested distant detail");
    captures.Check(noAirDifference > 0.05, "manual atmosphere disable preserves distant sky controls");
    captures.Check(rgbDifference(SkyRegion(images[2]), SkyRegion(images[4])) < 0.05,
        "night sky restores after toggling distant detail");
    for (const int index : {5, 8, 12})
        captures.Check(rgbDifference(SkyRegion(images[0]), SkyRegion(images[index])) < 0.05,
            SkyCaseLabel(index));
    captures.Check(rgbDifference(SkyRegion(images[9]), SkyRegion(images[11])) < 0.05,
        "no-atmosphere sky restores after toggling distant detail");

    const auto sky = SkyRegion(images[0]);
    std::array<double, 3> sum{};
    std::size_t black = 0, count = 0;
    for (int y = 0; y < sky.height(); ++y)
    {
        const auto* row = sky.constScanLine(y);
        for (int x = 0; x < sky.width(); ++x)
        {
            const auto* pixel = row + x * 3;
            for (int channel = 0; channel < 3; ++channel) sum[channel] += pixel[channel];
            black += std::max({pixel[0], pixel[1], pixel[2]}) < 8;
            ++count;
        }
    }
    for (auto& channel : sum) channel /= count;
    const auto sea = images[0].copy(images[0].width() / 10, images[0].height() * 7 / 10,
        images[0].width() * 8 / 10, images[0].height() / 4);
    const double seaLuminance = centralLuminance(sea);
    const double separation = rgbDifference(sky.scaled(sea.size()), sea);
    std::printf("Sea-level daylight sky mean RGB %.4f %.4f %.4f black %.6f sea luminance %.4f sky/sea RGB %.4f\n",
        sum[0], sum[1], sum[2], double(black) / count, seaLuminance, separation);
    captures.Check(sum[2] > 8.0 && sum[2] > 1.08 * sum[0] && double(black) / count < 0.1,
        "sea-level daylight view contains blue sky above the horizon");
    captures.Check(seaLuminance > 1.0 && separation > 2.0,
        "sea-level daylight view contains a visible sea distinct from its sky");

    // Average 16 by 16 pixel blocks before measuring lateral variation. This
    // rejects isolated point/line noise and removes the vertical sky gradient.
    // Report the structure without treating arbitrary image noise as clouds.
    for (const int index : {1, 13, 14})
    {
        const auto& image = images[index];
        double squared = 0.0, peak = 0.0;
        std::size_t blocks = 0, brighter = 0, darker = 0;
        for (int y = 0; y + 16 <= image.height() * 45 / 100; y += 16)
        {
            std::vector<double> row;
            double rowMean = 0.0;
            for (int x = 0; x + 16 <= image.width(); x += 16)
            {
                double luminance = 0.0;
                for (int dy = 0; dy < 16; ++dy)
                {
                    const auto* scan = image.constScanLine(y + dy);
                    for (int dx = 0; dx < 16; ++dx)
                    {
                        const auto* pixel = scan + 3 * (x + dx);
                        luminance += rec709(pixel[0], pixel[1], pixel[2]);
                    }
                }
                row.push_back(luminance / 256.0);
                rowMean += row.back();
            }
            rowMean /= row.size();
            for (const double luminance : row)
            {
                const double residual = luminance - rowMean;
                squared += residual * residual;
                peak = std::max(peak, std::abs(residual));
                brighter += residual > 4.0;
                darker += residual < -4.0;
                ++blocks;
            }
        }
        std::printf("Sky cloud structure %s upper45 block16 row-detrended luminance RMS %.8f peak %.8f brighter4 %.8f darker4 %.8f blocks %zu\n",
            SkyCaseLabel(index), std::sqrt(squared / blocks), peak,
            double(brighter) / blocks, double(darker) / blocks, blocks);
    }

    const auto clouds = cloudChanges(images[13], images[14]);
    const double weatherChange = rgbDifference(SkyRegion(images[13]), SkyRegion(images[14]));
    const double duskChange = rgbDifference(SkyRegion(images[13]), SkyRegion(images[15]));
    std::printf("Ocean below-cloud daylight changes RGB %.6f brighter %.6f darker %.6f dusk RGB %.6f\n",
        weatherChange, clouds[0], clouds[1], duskChange);
    captures.Check(oceanHorizon(images[13])[4] > 0.5 && weatherChange > 0.05 &&
        clouds[0] + clouds[1] > 0.001,
        "below-cloud ocean view contains evolving lit clouds and visible sea");
    captures.Check(duskChange > 1.0 && oceanHorizon(images[15])[4] > 0.25,
        "below-cloud ocean view changes at dusk while keeping the sea visible");

    // Select fine bright features in the high-altitude reference, then sample
    // the same angular pixels at every height. Subtract a three-pixel cross
    // neighbourhood so smooth changes in blue sky do not count as starlight.
    const auto lineContrast = [](const QImage& image, int x, int y)
    {
        const auto luminance = [&](int px, int py)
        {
            const auto* pixel = image.constScanLine(py) + px * 3;
            return rec709(pixel[0], pixel[1], pixel[2]);
        };
        return luminance(x, y) - 0.25 * (luminance(x - 3, y) + luminance(x + 3, y) +
            luminance(x, y - 3) + luminance(x, y + 3));
    };
    std::array<double, 3> featureSum{}, featurePeak{};
    std::size_t featureCount = 0;
    const auto& reference = images[18];
    for (int y = reference.height() / 20; y < reference.height() * 2 / 5; ++y)
    {
        for (int x = reference.width() / 20; x < reference.width() * 19 / 20; ++x)
        {
            if (lineContrast(reference, x, y) <= 4.0) continue;
            ++featureCount;
            for (int altitude = 0; altitude < 3; ++altitude)
            {
                const double contrast = std::max(0.0, lineContrast(images[16 + altitude], x, y));
                featureSum[altitude] += contrast;
                featurePeak[altitude] = std::max(featurePeak[altitude], contrast);
            }
        }
    }
    for (auto& value : featureSum) value /= std::max(std::size_t(1), featureCount);
    std::printf("Fixed-date ascent stars/lines samples %zu mean contrast 40km %.8f 60km %.8f 120km %.8f peak %.8f %.8f %.8f\n",
        featureCount, featureSum[0], featureSum[1], featureSum[2],
        featurePeak[0], featurePeak[1], featurePeak[2]);
    captures.Check(featureCount >= 5 && featureSum[1] > featureSum[0] + 0.2 &&
        featureSum[2] > featureSum[1] + 0.2,
        "fixed-date stars and constellation lines brighten gradually during ascent without sky-control changes");
}

const char* WeatherCaseLabel(int index)
{
    constexpr std::array<const char*, GfsProfileWeatherCaptureCount> labels{{
        "weather-orbit-live", "weather-orbit-frozen", "weather-live-restored",
        "weather-air-off", "weather-air-restored", "weather-sea-live", "weather-orbit-returned",
        "gfs-north-live", "gfs-north-frozen", "gfs-south-live", "gfs-south-frozen",
        "gfs-sea-wind-start", "gfs-sea-wind-end",
        "gfs-profile-100m", "gfs-profile-1350m", "gfs-profile-4500m",
        "gfs-profile-10500m", "gfs-profile-16500m"
    }};
    return labels[index];
}

void ApplyWeatherCase(int index, IMap* map, IViewPort* view)
{
    static const double initialUtcMjd = VMap::Detail::ToMjd(QDateTime::currentMSecsSinceEpoch());
    // Keep the same sunlit hemisphere across the whole sequence. Fixed-date
    // mode freezes the current UTC instead of jumping to another season/day.
    const double noonLongitude = std::remainder(180.0 - (initialUtcMjd - std::floor(initialUtcMjd)) * 360.0, 360.0);
    double seaLongitude = -150.0;
    for (const double candidate : {-150.0, -120.0, -30.0, 60.0, 90.0, 180.0})
        if (std::abs(std::remainder(candidate - noonLongitude, 360.0)) <
            std::abs(std::remainder(seaLongitude - noonLongitude, 360.0))) seaLongitude = candidate;
    map->ChangeMapType(MAP_3D);
    // Keep automatic captures independent of desktop mouse and keyboard input.
    map->SetLockView(true);
    map->SetEarthSelfRotate(false);
    map->SetShowAtmosphere(index != 3);
    const double utcMjd = VMap::Detail::ToMjd(QDateTime::currentMSecsSinceEpoch());
    const bool frozen = index == 1 || index == 8 || index == 10;
    const bool sea = index == 5 || index >= 11;
    const bool polar = index >= 7 && index <= 10;
    const bool profile = index >= GfsWeatherCaptureCount;
    constexpr std::array<double, 5> altitudes{100.0, 1350.0, 4500.0, 10500.0, 16500.0};
    map->UpdateDate(frozen ? utcMjd : 0.0);
    SceneViewPoint point;
    point.stPos.dX = profile ? qEnvironmentVariable("VMAP_TEST_PROFILE_LONGITUDE", "-150").toDouble() : sea ? seaLongitude : noonLongitude;
    point.stPos.dY = profile ? qEnvironmentVariable("VMAP_TEST_PROFILE_LATITUDE", "-25").toDouble() : polar ? (index <= 8 ? 85.0 : -85.0) : sea ? -25.0 : 0.0;
    point.stPos.dZ = profile ? altitudes[index - GfsWeatherCaptureCount] : 0.0;
    // The polar view is centred outside GMGSI coverage and keeps the main
    // cloud field above 60 degrees latitude, rather than testing its rim.
    point.fDistance = profile ? 20.0f : polar ? 3500000.0f : sea ? 20.0f : 23000000.0f;
    point.fElev = sea ? 0.0f : 89.9f;
    point.fAzimuth = 0.0f;
    view->SetTrackNode(nullptr);
    view->SetViewPoint(point, 0);
    if (profile)
        std::printf("Weather test scene: %s longitude %.6f latitude %.6f altitude %.0f m distance %.1f m elevation %.1f degrees\n",
            WeatherCaseLabel(index), point.stPos.dX, point.stPos.dY, point.stPos.dZ, double(point.fDistance), double(point.fElev));
    else
        std::printf("Weather test scene: %s longitude %.6f latitude %.2f UTC-MJD %.10f realtime %d atmosphere %d\n",
            WeatherCaseLabel(index), point.stPos.dX, point.stPos.dY, utcMjd, int(!frozen), int(index != 3));
    std::fflush(stdout);
}

void CheckWeatherImages(CaptureResults& captures, bool checkGfs, bool checkGfsProfile)
{
    const auto& images = captures.images;
    const double frozenChange = rgbDifference(images[0], images[1]);
    const double liveRestore = rgbDifference(images[0], images[2]);
    const double airChange = rgbDifference(images[2], images[3]);
    const double airRestore = rgbDifference(images[2], images[4]);
    const double orbitReturn = rgbDifference(images[4], images[6]);
    std::size_t changed = 0, count = 0;
    for (int y = images[0].height() / 5; y < images[0].height() * 4 / 5; ++y)
    {
        const auto* live = images[0].constScanLine(y);
        const auto* frozen = images[1].constScanLine(y);
        for (int x = images[0].width() / 5; x < images[0].width() * 4 / 5; ++x)
        {
            int peak = 0;
            for (int c = 0; c < 3; ++c) peak = std::max(peak, std::abs(int(live[3*x+c]) - int(frozen[3*x+c])));
            changed += peak > 8;
            ++count;
        }
    }
    std::printf("Observed weather comparison live/frozen RGB %.8f changed8 %.8f live-restore %.8f air-off %.8f air-restore %.8f orbit-return %.8f sea %.6f\n",
        frozenChange, double(changed) / count, liveRestore, airChange, airRestore, orbitReturn, captures.means[5]);
    captures.Check(frozenChange > 0.15 && double(changed) / count > 0.001,
        "current UTC live cloud distribution differs visibly from the frozen procedural scene");
    captures.Check(liveRestore < std::max(2.0, 0.5 * frozenChange) && captures.means[2] > 1.0,
        "returning to real time restores the observed cloud scene without a blank frame");
    captures.Check(airChange > 0.25 && airRestore < std::max(2.0, 0.5 * airChange),
        "atmosphere off removes cloud rendering and restoring it recovers the live scene");
    captures.Check(captures.means[5] > 0.5 && rgbDifference(images[5], images[4]) > 1.0,
        "live cloud mode remains usable from the sunlit sea-level view");
    captures.Check(orbitReturn < std::max(2.0, 0.5 * frozenChange) && captures.means[6] > 1.0,
        "returning from sea level preserves the live orbital cloud scene");
    if (checkGfs)
    {
        const double northChange = rgbDifference(images[7], images[8]);
        const double southChange = rgbDifference(images[9], images[10]);
        // Pick the illuminated pole from the actual rendered luminance so the
        // assertion works in both seasons. Both poles remain captured.
        const bool northSunlit = captures.means[7] >= captures.means[9];
        const double polarChange = northSunlit ? northChange : southChange;
        const double polarLuminance = captures.means[northSunlit ? 7 : 9];
        const double windChange = rgbDifference(images[11], images[12]);
        std::printf("GFS polar live/frozen north RGB %.8f south RGB %.8f sunlit %s luminance %.8f; same-camera sea wind RGB %.8f frames %d %d\n",
            northChange, southChange, northSunlit ? "north" : "south", polarLuminance,
            windChange, captures.frames[11], captures.frames[12]);
        captures.Check(polarLuminance > 1.0 && polarChange > 0.15,
            "sunlit polar GFS clouds outside GMGSI coverage differ visibly from frozen procedural clouds");
        captures.Check(captures.means[11] > 0.5 && captures.means[12] > 0.5,
            "repeated same-camera live ocean wind captures remain visible for motion inspection");
    }
    if (checkGfsProfile)
    {
        const double altitudeChange = rgbDifference(images[13], images[17]);
        std::printf("GFS profile fixed-site below/above-cloud RGB %.8f frames %d %d\n",
            altitudeChange, captures.frames[13], captures.frames[17]);
        captures.Check(altitudeChange > 0.05,
            "fixed-site profile images differ between 100 m and 16500 m altitudes");
        for (int i = 13; i < GfsProfileWeatherCaptureCount; ++i)
        {
            std::printf("GFS profile altitude image %s frame %d central40 luminance %.6f\n",
                WeatherCaseLabel(i), captures.frames[i], captures.means[i]);
            captures.Check(captures.means[i] > 0.1,
                "GFS profile altitude capture contains a rendered scene");
        }
    }
}
}

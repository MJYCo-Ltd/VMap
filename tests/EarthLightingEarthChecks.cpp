#include "EarthLightingTest.h"
#include <QFileInfo>
#include <ISceneCore.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace EarthLightingTest
{
void CheckEarth(CaptureResults& captures)
{
    const auto& images = captures.images;
    const auto& captureFrames = captures.frames;
    const auto check = [&](bool passed, const char* name) { captures.Check(passed, name); };
    const auto& means = captures.means;
    const double dayAtmosphere = rgbDifference(images[0], images[1]);
    const double nightAtmosphere = rgbDifference(images[9], images[10]);
    std::printf("RGB absolute mean differences: day-atmosphere=%.4f night-atmosphere=%.4f\n",
        dayAtmosphere, nightAtmosphere);
    // Broad behavior thresholds allow cloud coverage and renderer/DPI differences.
    check(means[0] > 10.0 && means[3] > 0.1 && means[0] > 2.0 * means[3],
        "fixed-date day is nonblack and at least twice as bright as night");
    check(dayAtmosphere > 0.05 && nightAtmosphere > 0.05,
        "atmosphere toggle changes actual day and night pixels");
    check(means[4] > 10.0 && means[4] > 2.0 * means[3], "2D remains bright at the night date");
    check(means[5] > 2.0 * means[3] && means[5] > 0.6 * means[0],
        "return from 2D restores daylight 3D lighting");
    check(images[5].width() > images[0].width() && images[5].height() < images[0].height() &&
        images[6].size() == images[5].size() && images[7].size() == images[0].size(),
        "resize and original-size restoration reach the rendered screenshots");
    check(means[6] > 10.0, "near oblique daytime view remains nonblack");
    check(means[7] > 0.65 * means[0] && means[7] < 1.35 * means[0],
        "original 3D viewpoint restores comparable daylight luminance");
    check(means[8] > 0.1 && means[9] > 0.1 &&
        means[0] > 2.0 * means[8] && means[0] > 2.0 * means[9],
        "later fixed dates retain visible night detail");

    const auto motion = cloudChanges(images[0], images[11]);
    const double movedFromClear = rgbDifference(images[1], images[11]);
    const double urbanWarm = warmLightFraction(images[12]);
    const double oceanWarm = warmLightFraction(images[13]);
    const double mountains = rgbDifference(images[14], images[15]);
    std::printf("Cloud motion central40: brighter(>8)=%.5f darker(<-8)=%.5f clear-RGB-difference=%.4f\n",
        motion[0], motion[1], movedFromClear);
    std::printf("Night warm-bright fractions: Shanghai=%.6f Pacific=%.6f ocean-luminance=%.4f\n",
        urbanWarm, oceanWarm, means[13]);
    std::printf("Himalaya low-angle: clear-luminance=%.4f cloudy-luminance=%.4f RGB-difference=%.4f\n",
        means[14], means[15], mountains);
    check(motion[0] > 0.003 && motion[1] > 0.003 && movedFromClear > 0.10,
        "one simulated day moves clouds with both brightening and darkening, unlike clear rendering");
    check(urbanWarm > 0.001 && urbanWarm > 4.0 * oceanWarm + 0.0002,
        "night cities contain substantially more warm bright pixels than the open Pacific");
    check(oceanWarm < 0.001 && means[13] < 10.0,
        "open ocean stays nearly black without projected city light");
    check(means[14] > 1.0 && means[15] > 1.0 && mountains > 0.05,
        "low-angle mountain view renders with and without cloud/atmosphere compositing");
    std::printf("Terrain relief and cloud-shadow placement: inspect frames %d/%d with GLB geometry evidence\n",
        captureFrames[14], captureFrames[15]);

    const QImage& mountain = images[14];
    int lowest = mountain.height(), highest = -1, previous = -1, columns = 0;
    long long skylineVariation = 0;
    for (int x = mountain.width() / 10; x < mountain.width() * 9 / 10; ++x)
    {
        int run = 0, skyline = -1;
        for (int y = 0; y < mountain.height(); ++y)
        {
            const auto* pixel = mountain.constScanLine(y) + 3 * x;
            const double luminance = 0.2126 * pixel[0] + 0.7152 * pixel[1] + 0.0722 * pixel[2];
            run = luminance > 18.0 ? run + 1 : 0;
            if (run == 3) { skyline = y - 2; break; }
        }
        if (skyline >= 0)
        {
            lowest = qMin(lowest, skyline);
            highest = qMax(highest, skyline);
            if (previous >= 0) skylineVariation += std::abs(skyline - previous);
            ++columns;
        }
        previous = skyline;
    }
    std::printf("Mountain skyline frame %d central80: columns=%d minY=%d maxY=%d adjacent-variation=%lld\n",
        captureFrames[14], columns, columns ? lowest : -1, highest, skylineVariation);
    const bool demPresent = QFileInfo::exists(QDir(QString::fromStdString(GetDataPath())).filePath("Earth/dem.tif"));
    if (demPresent)
        check(columns >= mountain.width() / 2 && highest - lowest >= 2 && skylineVariation >= 4,
            "DEM mountain skyline has sufficient valid columns and measurable relief");
    else
        std::printf("SKIP: mountain relief assertion; dem.tif missing, valid-columns=%d\n", columns);
    std::printf("After local terrain: 2D mean=%.4f reference=%.4f RGB-difference=%.4f; "
        "3D mean=%.4f reference=%.4f RGB-difference=%.4f\n",
        means[16], means[4], rgbDifference(images[16], images[4]),
        means[17], means[0], rgbDifference(images[17], images[0]));
    check(images[16].size() == images[4].size() &&
        means[16] > 0.65 * means[4] && means[16] < 1.35 * means[4],
        "leaving local terrain restores the original 2D night view");
    check(images[17].size() == images[0].size() &&
        means[17] > 0.65 * means[0] && means[17] < 1.35 * means[0],
        "leaving local terrain restores the original 3D daylight view");

    const QImage& ocean = images[18];
    double edgeSum = 0.0;
    int edgeCount = 0;
    for (int y = ocean.height() * 3 / 10; y < ocean.height() * 7 / 10; ++y)
    {
        const auto* row = ocean.constScanLine(y);
        for (int x = 0; x < ocean.width(); ++x)
            if (x < ocean.width() / 5 || x >= ocean.width() * 4 / 5)
            {
                edgeSum += 0.2126 * row[3 * x] + 0.7152 * row[3 * x + 1] + 0.0722 * row[3 * x + 2];
                ++edgeCount;
            }
    }
    const double edgeLuminance = edgeSum / edgeCount;
    std::printf("Ocean sunglint frame %d: center=%.4f left/right-edges=%.4f difference=%.4f /255\n",
        captureFrames[18], means[18], edgeLuminance, means[18] - edgeLuminance);
    check(means[18] > edgeLuminance + 12.0,
        "low-altitude clear ocean retains a visibly brighter central specular highlight");

    const auto waves = oceanChanges(images[18], images[19]);
    const auto frozen = oceanChanges(images[18], images[20]);
    std::printf("Ocean dynamics central40 frames %d/%d (+6s): RGB=%.6f detail=%.6f; "
        "frozen frame %d: RGB=%.6f detail=%.6f /255\n",
        captureFrames[18], captureFrames[19], waves[0], waves[1], captureFrames[20], frozen[0], frozen[1]);
    check(frozen[0] >= 0.0 && frozen[0] < 0.5 && frozen[1] < 0.20,
        "restoring the exact ocean date and viewpoint reproduces frozen surface detail");
    check(waves[0] > 0.20 && waves[0] > 3.0 * frozen[0] + 0.05 &&
        waves[1] > 0.10 && waves[1] > 3.0 * frozen[1] + 0.03,
        "six simulated seconds change ocean pixels and local detail beyond frozen noise and smooth solar drift");

    const auto dayHorizon = oceanHorizon(images[21]);
    const auto duskHorizon = oceanHorizon(images[22]);
    const double horizonChange = rgbDifference(images[21], images[22]);
    std::printf("Ocean above-cloud oblique frames %d/%d heading=270 distance=80000 elev=9 eye~13km: "
        "day sky/horizon=%.4f lit=%.5f warm=%.5f red-blue=%.4f sea=%.4f; "
        "dusk sky/horizon=%.4f lit=%.5f warm=%.5f red-blue=%.4f sea=%.4f; RGB-change=%.4f\n",
        captureFrames[21], captureFrames[22], dayHorizon[0], dayHorizon[1], dayHorizon[2], dayHorizon[3], dayHorizon[4],
        duskHorizon[0], duskHorizon[1], duskHorizon[2], duskHorizon[3], duskHorizon[4], horizonChange);
    check(dayHorizon[0] > 1.0 && dayHorizon[1] > 0.03 && dayHorizon[4] > 0.5,
        "above-cloud oblique ocean view contains visible sky/clouds, horizon and a nonblack lower scene");
    check(duskHorizon[0] > 0.5 && duskHorizon[1] > 0.01 && horizonChange > 1.0 &&
        duskHorizon[2] > 0.003 && (duskHorizon[2] > dayHorizon[2] + 0.002 || duskHorizon[3] > dayHorizon[3] + 2.0),
        "the same west-facing above-cloud ocean view develops a visible warm sunset horizon at the fixed dusk date");

    const auto belowCloud = oceanChanges(images[23], images[24], 60, 90);
    const double duskSea = oceanHorizon(images[23])[4];
    const double laterSea = oceanHorizon(images[24])[4];
    std::printf("Ocean below-cloud frames %d/%d heading=270 distance=6000 elev=5 eye~0.52km "
        "MJD=61119.49/+6s water-region x=30..70%% y=60..90%%: "
        "RGB=%.6f detail=%.6f detail/RGB=%.6f sea-luminance=%.4f/%.4f /255\n",
        captureFrames[23], captureFrames[24], belowCloud[0], belowCloud[1],
        belowCloud[0] > 0.0 ? belowCloud[1] / belowCloud[0] : 0.0, duskSea, laterSea);
    check(duskSea > 0.25 && laterSea > 0.25 && belowCloud[0] > 0.10 &&
        belowCloud[1] > 0.025 && belowCloud[1] > 0.02 * belowCloud[0],
        "below-cloud sunset water remains visible and changes texture after six seconds beyond smooth color drift");
}
}

#include "EarthLightingTest.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace EarthLightingTest
{
void CheckInstancePages(CaptureResults& captures, int instanceCount)
{
    const auto& images = captures.images;
    const auto& captureFrames = captures.frames;
    const auto check = [&](bool passed, const char* name) { captures.Check(passed, name); };
    const auto coverage = [&](int index, int x, int y, int w, int h)
    {
        const auto& source = images[index];
        return redPixelFraction(source.copy(qRound(x * source.width() / 1000.0),
            qRound(y * source.height() / 700.0), qRound(w * source.width() / 1000.0),
            qRound(h * source.height() / 700.0)));
    };
    for (int i = 1; i < instanceCount; ++i)
    {
        const double east = coverage(i,555,405,115,130);
        const double west = coverage(i,330,405,115,130);
        const double both = coverage(i,330,405,340,130);
        const double physical = coverage(i,200,0,600,310);
        std::printf("instance-pages stage=%d frame=%d east=%.5f west=%.5f both=%.5f physical=%.5f\n",
            i,captureFrames[i],east,west,both,physical);
        check(physical < 0.002, "second-page marker stays outside the main frustum");
        if (i == 2 || i == 3 || i == 5)
            check((i == 2 ? east : west) > 0.20 && (i == 2 ? west : east) < 0.005,
                "marker appended after 700 instances reflects, moves and restores from the second page");
        else
            check(both < 0.005, "second-page real blocker and marker removal leave no leaked reflection");
    }
    const double restored = rgbDifference(images[1],images[6]);
    std::printf("instance-pages removed-image-RGB-difference=%.5f\n", restored);
    check(restored >= 0 && restored < 1.0,
        "removing the second-page marker restores the clear receiver");
}

void CheckModels(CaptureResults& captures, qreal scale, bool limitedStorage)
{
    const auto& images = captures.images;
    const auto& captureFrames = captures.frames;
    const auto check = [&](bool passed, const char* name) { captures.Check(passed, name); };
    const auto& means = captures.means;
    // Fixed ENU layout at 90 E, above the sea. Sample inside both panels,
    // outside the occluder's footprint and off the swatches' edges.
    const auto region = [&](int index, int x, int y, int width, int height)
    {
        return images[index].copy(qRound(x * scale), qRound(y * scale),
            qRound(width * scale), qRound(height * scale));
    };
    for (int x : {205, 632})
    {
        const auto panel = region(0, x, 318, 162, 64);
        int details = 0;
        for (int y = 1; y < panel.height(); ++y)
        {
            const auto* row = panel.constScanLine(y);
            const auto* above = panel.constScanLine(y - 1);
            for (int i = 3; i < panel.width() * 3; ++i)
                details += std::abs(int(row[i]) - row[i - 3]) + std::abs(int(row[i]) - above[i]) > 9;
        }
        double fraction = double(details) / (3.0 * panel.width() * panel.height());
        std::printf("SJ-2 wing x=%d texture detail=%.5f\n", x, fraction);
        check(fraction > 0.01, "solar panel contains interior texture detail");
    }
    const auto sample = [&](int index, int x)
    {
        const auto color = region(index, x - 20, 520, 40, 30).scaled(1, 1,
            Qt::IgnoreAspectRatio, Qt::SmoothTransformation).pixelColor(0, 0);
        std::printf("swatch x=%d stage=%d RGB %d %d %d\n",
            x, index, color.red(), color.green(), color.blue());
        return color;
    };
    const auto red = sample(2, 210), metal = sample(2, 404), blue = sample(2, 596);
    const auto glow = sample(4, 788);
    check(red.red() > red.green() + 35 && blue.blue() > blue.red() + 35,
        "glTF base colors survive import");
    check(std::abs(red.red() - metal.red()) > 15,
        "same base color with different metallic and roughness factors shades differently");
    check(glow.green() > 80 && glow.green() > glow.red() + 40,
        "emissive material remains green on the night side");
    for (int index : {2, 3})
    {
        double west = centralLuminance(region(index, 360, 320, 60, 60));
        double east = centralLuminance(region(index, 580, 320, 60, 60));
        std::printf("receiver stage=%d west=%.2f east=%.2f\n", index, west, east);
        check((index == 2 ? east - west : west - east) > 12.0 && qMin(west, east) > 2.0,
            "shadow falls away from the sun and retains indirect light");
        // Measure the penumbra away from the block. Normalize each row against
        // its own shadow and lit plateaus to avoid testing exposure instead.
        const auto edge = region(index, index == 2 ? 220 : 600, 318, 180, 64);
        double transition = 0.0;
        for (int y = 0; y < edge.height(); ++y)
        {
            const auto* row = edge.constScanLine(y);
            const int a = row[1], b = row[3 * (edge.width() - 1) + 1];
            if (std::abs(a - b) < 12) continue;
            for (int x = 0; x < edge.width(); ++x)
            {
                const double fraction = double(row[3 * x + 1] - a) / (b - a);
                transition += fraction > 0.08 && fraction < 0.92;
            }
        }
        transition /= edge.height() * scale;
        std::printf("shadow edge stage=%d transition=%.3f pixels\n", index, transition);
        check(transition > 3.1 && transition < 25.0, "sun shadow has a filtered, bounded transition");
        // Uniform, fully lit part of the receiver. Incorrect depth at offset
        // PCF taps leaves repeating stripes here even when edge width is right.
        const auto plate = region(index, 340, 125, 280, 100);
        double variation = 0.0;
        for (int y = 1; y < plate.height(); ++y)
        {
            const auto* row = plate.constScanLine(y);
            const auto* prev = plate.constScanLine(y - 1);
            for (int i = 4; i < plate.width() * 3; i += 3)
                variation += std::abs(row[i] - row[i - 3]) + std::abs(row[i] - prev[i]);
        }
        variation /= plate.width() * plate.height();
        std::printf("lit plate stage=%d adjacent variation=%.3f\n", index, variation);
        check(variation < 0.5, "fully lit surface stays free of shadow stripes");
    }
    check(rgbDifference(images[2], images[5]) < 1.0, "restoring the date restores model lighting");
    // At 90 degrees elevation, the central region of each sphere is clear of
    // silhouettes. Ignore isolated solar glints when measuring reflected structure.
    const auto detail = [&](int x)
    {
        const auto patch = region(6, x - 69, 281, 138, 138);
        double total = 0.0;
        for (int y = 1; y < patch.height(); ++y)
        {
            const auto* row = patch.constScanLine(y);
            const auto* prev = patch.constScanLine(y - 1);
            for (int i = 4; i < patch.width() * 3; i += 3)
                total += std::min(12, std::abs(int(row[i]) - row[i - 3]) + std::abs(int(row[i]) - prev[i]));
        }
        return total * scale / (patch.width() * patch.height());
    };
    const auto mirror = region(6, 152, 282, 136, 136);
    const auto tilted = region(7, 163, 282, 136, 136);
    const auto sunset = region(8, 163, 282, 136, 136);
    const auto dayColor = tilted.scaled(1, 1, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).pixelColor(0, 0);
    const auto duskColor = sunset.scaled(1, 1, Qt::IgnoreAspectRatio, Qt::SmoothTransformation).pixelColor(0, 0);
    const double smooth = detail(220), rough = detail(780);
    const double turn = rgbDifference(mirror, tilted);
    const int warmth = duskColor.red() - duskColor.blue() - dayColor.red() + dayColor.blue();
    std::printf("reflection detail smooth=%.3f rough=%.3f view-change=%.3f dusk red-blue shift=%d\n",
        smooth, rough, turn, warmth);
    check(smooth > 1.0 && smooth > 1.4 * rough, "rough metal attenuates reflected environment detail");
    check(turn > 12.0 && warmth > 12, "metal reflects a changing view and a warmer dusk environment");
    check(rgbDifference(images[6], images[10]) < 1.0, "returning from 2D and restoring the camera and date restores reflections");
    // In the oblique view the western sphere casts its shadow on open water.
    // Integrating normalized coverage estimates the edge position to subpixel
    // precision. Its second difference distinguishes steps from smooth curvature.
    const auto shadow = region(7, 4, 506, 136, 78);
    double width = 0, jitter = 0, previous = 0, slope = 0, contrast = 0;
    for (int y = 0; y < shadow.height(); ++y)
    {
        const auto* row = shadow.constScanLine(y);
        const double lit = row[1], dark = row[3 * (shadow.width() - 1) + 1];
        contrast += lit - dark;
        double edge = 0;
        for (int x = 1; x < shadow.width() - 1; ++x)
        {
            const double coverage = (lit - row[3 * x + 1]) / std::max(lit - dark, 1.0);
            width += coverage > 0.08 && coverage < 0.92;
            edge += std::clamp(coverage, 0.0, 1.0);
        }
        if (y > 1) jitter += std::abs(edge - previous - slope);
        slope = edge - previous;
        previous = edge;
    }
    contrast /= shadow.height();
    width /= shadow.height() * scale;
    jitter /= shadow.height() - 2;
    std::printf("terrain shadow contrast=%.2f edge width=%.3f jitter=%.3f\n", contrast, width, jitter);
    check(contrast > 12 && width > 3.5 && width < 24 && jitter < 0.40,
        "ground shadow retains contrast and has a smooth, bounded edge");

    // Sample below the physical beacon, never in its silhouette or its shadow.
    // Only the beacon moves. An environment tint or a stale previous frame
    // cannot pass the mirrored left/right tests against the clear receiver.
    const auto redCoverage = [&](int index, int x, int y, int w, int h)
    {
        return redPixelFraction(region(index, x, y, w, h));
    };
    // Reflected light adds to the existing blue of the water. Measure the
    // beacon's red signal relative to the same pixels in the empty sea.
    const auto reflectedCoverage = [&](int index, int x, int y, int height)
    {
        if (index < 15) return redCoverage(index, x, y, 105, height);
        const auto& source = images[index];
        const auto& empty = images[index >= 26 ? 28 : 15];
        int count = 0;
        for (int j = y; j < y + height; ++j)
        {
            const auto* row = source.constScanLine(j * source.height() / 700);
            const auto* reference = empty.constScanLine(j * empty.height() / 700);
            for (int i = x; i < x + 105; ++i)
            {
                const auto* a = row + 3 * (i * source.width() / 1000);
                const auto* b = reference + 3 * (i * empty.width() / 1000);
                int signal = a[0] - b[0] - std::max(a[1] - b[1], a[2] - b[2]);
                count += signal >= 45 && a[0] > a[1] + 20;
            }
        }
        return double(count) / (105 * height);
    };
    for (bool sea : {false, true})
    {
        int clear = sea ? 15 : 11, west = sea ? 17 : 12, east = sea ? 16 : 13;
        int y = sea ? 374 : 330;
        double left = reflectedCoverage(west, 310, y, 170), right = reflectedCoverage(east, 585, y, 170);
        double residual = std::max(reflectedCoverage(west, 585, y, 170), reflectedCoverage(east, 310, y, 170));
        double restored = rgbDifference(images[clear], images[clear + 3]);
        std::printf("%s reflection left=%.4f right=%.4f opposite=%.4f restored=%.4f\n",
            sea ? "water" : "metal", left, right, residual, restored);
        check(redCoverage(west, 310, 136, 82, 153) > 0.55 && redCoverage(east, 608, 136, 82, 153) > 0.55,
            "striped beacon is visible at both positions");
        check(std::min(left, right) > (sea ? 0.25 : 0.35) && residual < 0.015,
            sea ? "waves reflect the moving beacon" : "polished metal reflects the moving beacon");
        if (!sea)
        {
            // Projected red cap ends near y=470 at 30 degrees vertical FOV.
            // The short white mast above it is a different material.
            check(redCoverage(west, 321, 450, 75, 10) > 0.85 &&
                redCoverage(west, 321, 405, 75, 12) < 0.20 &&
                rgbDifference(region(west, 321, 405, 75, 12), region(clear, 321, 405, 75, 12)) > 8,
                "mirror shows the inverted white band and the far end of the beacon");
        }
        check(restored >= 0 && restored < 1.0 && redCoverage(clear + 3, 310, y, 380, 170) < 0.01,
            "moving the beacon offscreen restores the environment");
    }
    const double afterResize = rgbDifference(images[16], images[20]);
    check(reflectedCoverage(19, 585, 374, 170) > 0.25 && afterResize >= 0 && afterResize < 1.0,
        "resize and restore keep water reflections aligned");
    check(reflectedCoverage(21, 585, 374, 170) < 0.01 && reflectedCoverage(22, 585, 374, 170) > 0.25,
        "depth-disabled overlay is excluded and restoring depth restores its reflection");
    check(redCoverage(23, 310, 136, 380, 410) < 0.01 && reflectedCoverage(23, 585, 374, 170) < 0.01,
        "removal leaves no reflected beacon");
    for (int i : {24, 25, 26, 27, 29, 30, 31})
        check(redCoverage(i, 200, 0, 600, 310) < 0.002, "camera does not see the physical beacon");
    const double west = redCoverage(24, 330, 405, 115, 130);
    const double east = redCoverage(25, 555, 405, 115, 130);
    const double wrongSide = std::max(redCoverage(24, 555, 405, 115, 130), redCoverage(25, 330, 405, 115, 130));
    std::printf("probe outside mirror west=%.4f east=%.4f opposite=%.4f\n", west, east, wrongSide);
    check(std::min(west, east) > 0.25 && wrongSide < 0.01,
        "a source wholly outside the frustum moves independently across the mirror");
    // Use the same symmetric west/east sea windows as the on-screen
    // sequence. The wave normals spread the reflection away from the center.
    const double waterEast = reflectedCoverage(26, 585, 350, 145);
    const double waterWest = reflectedCoverage(27, 310, 350, 145);
    const double wrongWater = std::max(reflectedCoverage(26, 310, 350, 145), reflectedCoverage(27, 585, 350, 145));
    std::printf("probe outside water west=%.4f east=%.4f opposite=%.4f\n", waterWest, waterEast, wrongWater);
    check(std::min(waterWest, waterEast) > 0.08 && wrongWater < 0.01,
        "the sea follows a moving source outside the frustum and clears its former position");
    const auto reflectedRed = [&](int i) { return redCoverage(i, 585, 345, 110, 130); };
    std::printf("probe occluded camera=%.4f both=%.4f restored=%.4f removed=%.4f\n",
        reflectedRed(29), reflectedRed(30), reflectedRed(31), reflectedRed(32));
    check(std::min(reflectedRed(29), reflectedRed(31)) > 0.30 && reflectedRed(30) < 0.01,
        "only an occluder between receiver and beacon removes the reflected source");
    // This interior portion of the lower red panel lies below the foreground
    // wall and away from both the white stripe and the beacon silhouette.
    check(redCoverage(29, 610, 360, 55, 30) > 0.90 && redCoverage(31, 610, 360, 55, 30) > 0.90,
        "oblique probe sampling preserves a continuous surface without vertical gaps");
    check(reflectedRed(32) < 0.01 && redCoverage(28, 310, 350, 380, 145) < 0.01,
        "removing a hidden or offscreen source clears the probe");
    for (int i = 33; i <= 39; ++i)
        check(redCoverage(i, 200, 0, 600, 310) < 0.002, "probe source is outside the main frustum");
    const double openEast = redCoverage(33, 555, 405, 115, 130);
    const double openWest = redCoverage(34, 330, 405, 115, 130);
    const double closed = redCoverage(35, 330, 405, 340, 130);
    std::printf("multi-probe center blocked east=%.4f west=%.4f reflection path blocked=%.4f\n",
        openEast, openWest, closed);
    check(std::min(openEast, openWest) > 0.25 && closed < 0.005 &&
        redCoverage(34, 555, 405, 115, 130) < 0.005,
        "an alternate viewpoint sees around the central blocker without leaking through a real wall");
    // At this distance a 3.2 m wide strip projects to roughly 2.5 pixels.
    // Check line continuity AND reject oversized splats and ghosts.
    const auto stripRows = [&](int index, int x)
    {
        const auto patch = region(index, x, 413, 24, 48);
        int good = 0;
        for (int y = 0; y < patch.height(); ++y)
        {
            const auto* row = patch.constScanLine(y);
            int redCount = 0;
            for (int k = 0; k < 3 * patch.width(); k += 3)
                redCount += row[k] > std::max(row[k+1],row[k+2]) + 30;
            good += redCount >= 1 && redCount <= 5 * scale;
        }
        return double(good) / patch.height();
    };
    const double thinEast = stripRows(36,608), thinWest = stripRows(37,368);
    const double alongside = stripRows(38,368);
    std::printf("multi-probe thin strip east=%.4f west=%.4f beside dense model=%.4f\n",
        thinEast, thinWest, alongside);
    check(std::min({thinEast,thinWest,alongside}) > 0.70 &&
        redCoverage(37,608,413,24,48) < 0.005, "sub-texel moving source stays narrow and continuous");
    const double denseEast = redCoverage(38,558,400,115,120);
    const double denseWest = redCoverage(39,327,400,115,120);
    const double cleared = redCoverage(40,315,400,370,130);
    std::printf("multi-probe dense sphere east=%.4f west=%.4f removed=%.4f\n",denseEast,denseWest,cleared);
    check(std::min(denseEast,denseWest) > 0.32 && redCoverage(39,558,400,115,120) < 0.005 &&
        cleared < 0.005, "65,536-triangle source reflects, moves and clears without disabling the scene");
    // The sphere projects to a radius of about 51 pixels. Its opaque
    // emissive interior must not be perforated by obsolete tangent planes.
    const double interiorEast = redCoverage(38,594,437,40,40);
    const double interiorWest = redCoverage(39,366,437,40,40);
    std::printf("multi-probe sphere interior east=%.4f west=%.4f\n", interiorEast, interiorWest);
    check(std::min(interiorEast,interiorWest) > 0.999,
        "a curved opaque reflector image retains a solid interior at both positions");
    for (int i = 41; i <= 45; ++i)
        check(redCoverage(i, 200, 0, 600, 310) < 0.002, "blind target stays outside the screen");
    const double blindEast = redCoverage(41,555,405,115,130);
    const double blindWest = redCoverage(42,330,405,115,130);
    const double hidden = redCoverage(43,330,405,340,130);
    const double recovered = redCoverage(44,330,405,115,130);
    const double removed = redCoverage(45,330,405,340,130);
    std::printf("blind target east=%.4f west=%.4f wall=%.4f restored=%.4f removed=%.4f\n",
        blindEast,blindWest,hidden,recovered,removed);
    check(std::min(blindEast,blindWest) > 0.20 && redCoverage(42,555,405,115,130) < 0.005,
        "mirror sees a moving target hidden from every probe");
    check(hidden < 0.005 && recovered > 0.20 && removed < 0.005,
        "physical blocker hides the blind target and removal clears it");
    const double fallback = redCoverage(46,327,400,115,120);
    const double grownInterior = redCoverage(46,366,437,40,40);
    const double rebound = redCoverage(47,366,437,40,40);
    std::printf("growth dense-with-metal-load west=%.4f interior=%.5f restored-interior=%.5f\n",
        fallback,grownInterior,rebound);
    check(fallback > 0.32 && std::min(grownInterior,rebound) > 0.999,
        "dense sphere with three additional metal spheres retains a solid interior and restores");
    // Normalize the sampling windows to each decoded image, including
    // the enlarged window, instead of assuming a particular DPI.
    const auto growthCoverage = [&](int index, int x, int y, int w, int h)
    {
        const double sx = images[index].width() / (1000.0 * scale);
        const double sy = images[index].height() / (700.0 * scale);
        return redCoverage(index,qRound(x*sx),qRound(y*sy),qRound(w*sx),qRound(h*sy));
    };
    for (int index : {48,56,57})
    {
        const double whole = growthCoverage(index,327,400,115,120);
        const double interior = growthCoverage(index,366,437,40,40);
        std::printf("growth stage=%d frame=%d expected=%s west=%.5f interior=%.5f image=%dx%d\n",
            index,captureFrames[index],limitedStorage ? "full-scene-probe-fallback-at-4MiB-per-page" : "exact-geometry",
            whole,interior,images[index].width(),images[index].height());
        check(limitedStorage ? whole > 0.32 : interior > 0.999,
            limitedStorage ? "expected whole-scene fallback with two 4 MiB pages retains the sphere reflection" :
                "combined paged geometry keeps a solid sphere interior through resize and instance growth");
    }
    for (int index : {49,50})
    {
        const bool east = index == 49;
        const double whole = growthCoverage(index,east ? 558 : 327,400,115,120);
        const double interior = growthCoverage(index,east ? 594 : 366,437,40,40);
        const double opposite = growthCoverage(index,east ? 327 : 558,400,115,120);
        std::printf("oversize stage=%d frame=%d %s=%.5f interior=%.5f opposite=%.5f expected=%s\n",
            index,captureFrames[index],east ? "east" : "west",whole,interior,opposite,
            limitedStorage ? "exact-single-mesh-across-two-4MiB-pages" : "exact-geometry");
        check(whole > 0.32 && interior > 0.999 && opposite < 0.005,
            "a single 123904-triangle sphere retains a solid reflection, moves and clears its old position");
    }
    for (int i = 51; i <= 55; ++i)
    {
        const double physical = growthCoverage(i,200,0,600,310);
        const double east = growthCoverage(i,555,405,115,130);
        const double west = growthCoverage(i,330,405,115,130);
        const double both = growthCoverage(i,330,405,340,130);
        std::printf("growth blind stage=%d frame=%d physical=%.5f east=%.5f west=%.5f both=%.5f\n",
            i,captureFrames[i],physical,east,west,both);
        check(physical < 0.002, "oversize-sphere load keeps the blind target outside the main view");
        if (i == 51 || i == 52)
            check((i == 51 ? east : west) > 0.20 && (i != 52 || east < 0.005),
                "geometry with the oversize sphere sees the moving target hidden from all probes");
        else
            check(i == 54 ? west > 0.20 : both < 0.005,
                "tracing with the oversize sphere respects the real wall, recovers and clears a removed target");
    }
    check(images[56].size() == images[19].size() && images[57].size() == images[47].size(),
        "geometry and instance growth preserve enlarged and restored render dimensions");
    const double restoredGrowth = rgbDifference(images[48],images[57]);
    const double removedGrowth = growthCoverage(58,315,400,370,130);
    const double emptyDifference = rgbDifference(images[40],images[58]);
    std::printf("growth restore frame=%d image-RGB-difference=%.5f; removed frame=%d red=%.5f empty-RGB-difference=%.5f\n",
        captureFrames[57],restoredGrowth,captureFrames[58],removedGrowth,emptyDifference);
    check(images[58].size() == images[40].size() && removedGrowth < 0.005 &&
        emptyDifference >= 0 && emptyDifference < 1.0,
        "removing both large meshes and the instance load restores the clear mirror without residual reflections");
    std::printf("growth user-OBJ stage=59 frame=%d central40=%.4f image=%dx%d\n",
        captureFrames[59],means[59],images[59].width(),images[59].height());
}
}

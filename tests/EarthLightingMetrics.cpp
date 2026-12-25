#include "EarthLightingTest.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace EarthLightingTest
{
void CaptureResults::Check(bool passed, const char* name)
{
    std::printf("%s: %s\n", passed ? "PASS" : "FAIL", name);
    if (!passed) ++failures;
}

double redPixelFraction(const QImage& patch)
{
    int count = 0;
    for (int y = 0; y < patch.height(); ++y)
    {
        const auto* row = patch.constScanLine(y);
        for (int x = 0; x < patch.width() * 3; x += 3)
            count += row[x] > std::max(row[x + 1], row[x + 2]) + 30;
    }
    return double(count) / (patch.width() * patch.height());
}

double centralLuminance(const QImage& image)
{
    double sum = 0.0;
    int count = 0;
    for (int y = image.height() * 3 / 10; y < image.height() * 7 / 10; ++y)
    {
        const auto* row = image.constScanLine(y);
        for (int x = image.width() * 3 / 10; x < image.width() * 7 / 10; ++x)
        {
            sum += 0.2126 * row[3 * x] + 0.7152 * row[3 * x + 1] + 0.0722 * row[3 * x + 2];
            ++count;
        }
    }
    return sum / count;
}

double rgbDifference(const QImage& a, const QImage& b)
{
    if (a.size() != b.size())
        return -1.0;
    double sum = 0.0;
    for (int y = 0; y < a.height(); ++y)
    {
        const auto* first = a.constScanLine(y);
        const auto* second = b.constScanLine(y);
        for (int x = 0; x < a.width() * 3; ++x)
            sum += std::abs(int(first[x]) - int(second[x]));
    }
    return sum / (double(a.width()) * a.height() * 3.0);
}

std::array<double, 2> cloudChanges(const QImage& first, const QImage& later)
{
    if (first.size() != later.size())
        return {};
    double brighter = 0.0, darker = 0.0, count = 0.0;
    for (int y = first.height() * 3 / 10; y < first.height() * 7 / 10; ++y)
    {
        const auto* a = first.constScanLine(y);
        const auto* b = later.constScanLine(y);
        for (int x = first.width() * 3 / 10; x < first.width() * 7 / 10; ++x)
        {
            const double difference = 0.2126 * (int(b[3 * x]) - int(a[3 * x])) +
                0.7152 * (int(b[3 * x + 1]) - int(a[3 * x + 1])) +
                0.0722 * (int(b[3 * x + 2]) - int(a[3 * x + 2]));
            brighter += difference > 8.0;
            darker += difference < -8.0;
            ++count;
        }
    }
    return {brighter / count, darker / count};
}

double warmLightFraction(const QImage& image)
{
    int warm = 0, count = 0;
    for (int y = image.height() * 3 / 10; y < image.height() * 7 / 10; ++y)
    {
        const auto* row = image.constScanLine(y);
        for (int x = image.width() * 3 / 10; x < image.width() * 7 / 10; ++x)
        {
            const int r = row[3 * x], g = row[3 * x + 1], b = row[3 * x + 2];
            warm += r > 55 && r > 1.20 * g && g > 1.15 * b && r - b > 25;
            ++count;
        }
    }
    return double(warm) / count;
}

std::array<double, 2> oceanChanges(const QImage& first, const QImage& later,
    int topPercent, int bottomPercent)
{
    if (first.size() != later.size())
        return {-1.0, -1.0};
    double rgb = 0.0, count = 0.0;
    for (int y = first.height() * topPercent / 100; y < first.height() * bottomPercent / 100; ++y)
    {
        const auto* a = first.constScanLine(y);
        const auto* b = later.constScanLine(y);
        for (int x = first.width() * 3 / 10; x < first.width() * 7 / 10; ++x)
            for (int channel = 0; channel < 3; ++channel)
            {
                rgb += std::abs(int(b[3 * x + channel]) - int(a[3 * x + channel]));
                ++count;
            }
    }
    // Average 4x4 blocks without rounding back to 8-bit, then remove locally
    // smooth brightness/gradient changes. A slowly moving solar highlight alone
    // should not satisfy the separate wave-detail assertion.
    const auto blockChange = [&](int blockX, int blockY)
    {
        std::array<double, 3> change{};
        for (int y = blockY * 4; y < blockY * 4 + 4; ++y)
        {
            const auto* a = first.constScanLine(y);
            const auto* b = later.constScanLine(y);
            for (int x = blockX * 4; x < blockX * 4 + 4; ++x)
                for (int channel = 0; channel < 3; ++channel)
                    change[channel] += int(b[3 * x + channel]) - int(a[3 * x + channel]);
        }
        for (auto& channel : change) channel /= 16.0;
        return change;
    };
    const int width = first.width() / 4, height = first.height() / 4;
    double detail = 0.0, detailCount = 0.0;
    for (int y = height * topPercent / 100; y < height * bottomPercent / 100; ++y)
    {
        for (int x = width * 3 / 10; x < width * 7 / 10; ++x)
        {
            const auto center = blockChange(x, y);
            const auto left = blockChange(x - 1, y), right = blockChange(x + 1, y);
            const auto north = blockChange(x, y - 1), south = blockChange(x, y + 1);
            for (int channel = 0; channel < 3; ++channel)
            {
                detail += std::abs(center[channel] - 0.25 * (left[channel] + right[channel] + north[channel] + south[channel]));
                ++detailCount;
            }
        }
    }
    return {rgb / count, detail / detailCount};
}

std::array<double, 5> oceanHorizon(const QImage& image)
{
    double luminance = 0.0, lit = 0.0, warm = 0.0, redBlue = 0.0, count = 0.0;
    for (int y = image.height() / 10; y < image.height() / 2; ++y)
    {
        const auto* row = image.constScanLine(y);
        for (int x = image.width() / 10; x < image.width() * 9 / 10; ++x)
        {
            const int r = row[3 * x], g = row[3 * x + 1], b = row[3 * x + 2];
            const double value = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            luminance += value;
            lit += value > 5.0;
            warm += r > 25 && r > 1.08 * b && r - b > 8;
            redBlue += r - b;
            ++count;
        }
    }
    double sea = 0.0, seaCount = 0.0;
    for (int y = image.height() * 6 / 10; y < image.height() * 9 / 10; ++y)
    {
        const auto* row = image.constScanLine(y);
        for (int x = image.width() * 2 / 10; x < image.width() * 8 / 10; ++x)
        {
            sea += 0.2126 * row[3 * x] + 0.7152 * row[3 * x + 1] + 0.0722 * row[3 * x + 2];
            ++seaCount;
        }
    }
    return {luminance / count, lit / count, warm / count, redBlue / count, sea / seaCount};
}
}

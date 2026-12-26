#pragma once

#include <QDir>
#include <QImage>
#include <QString>
#include <array>
#include <cstddef>

class IPlot;
class ISceneNode;

namespace EarthLightingTest
{
struct CaptureResults
{
    static constexpr std::size_t Capacity = 60;
    std::array<int, Capacity> frames{};
    std::array<QImage, Capacity> images;
    std::array<double, Capacity> means{};
    int failures = 0;

    void Check(bool passed, const char* name);
};

ISceneNode* reflectionProbe(IPlot* plot, const QDir& directory, int slices = 96);
ISceneNode* movingReflectionFixture(IPlot* plot, const QDir& output, const QString& fixture, const QString& name);

inline constexpr double rec709(double red, double green, double blue)
{
    return 0.2126 * red + 0.7152 * green + 0.0722 * blue;
}

double redPixelFraction(const QImage& patch);
double centralLuminance(const QImage& image);
double rgbDifference(const QImage& a, const QImage& b);
std::array<double, 2> cloudChanges(const QImage& first, const QImage& later);
double warmLightFraction(const QImage& image);
std::array<double, 2> oceanChanges(const QImage& first, const QImage& later,
    int topPercent = 30, int bottomPercent = 70);
std::array<double, 5> oceanHorizon(const QImage& image);

void CheckInstancePages(CaptureResults& captures, int instanceCount);
void CheckModels(CaptureResults& captures, qreal scale, bool limitedStorage);
void CheckEarth(CaptureResults& captures);
}

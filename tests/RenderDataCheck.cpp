#include "RenderData.h"
#include "FlashTiming.h"
#include "SceneConstants.h"
#include "EarthLightingTest.h"
#include <Detail/UtcTime.h>
#include <QColor>
#include <Satellite/CoorSys.h>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void Require(bool value, const char* message)
{
    if(!value) throw std::runtime_error(message);
}
void CheckSharedValues()
{
    Require(VMap::Detail::ToMjd(0) == 40587.0, "Unix epoch MJD");
    Require(VMap::Detail::ToMjd(-86400000) == 40586.0, "pre-epoch MJD");
    Require(VMap::Detail::ToMjd(946728000000LL) == 51544.5, "J2000 noon MJD");
    Require(VMap::Detail::ToMjd(1704067200000LL) == 60310.0, "2024 UTC MJD");
    Require(std::abs(180.0 * VMapConstants::DegToRad - VMapConstants::Pi) < 1e-15, "degree conversion");
    Require(std::abs(VMapConstants::RadToDeg * VMapConstants::DegToRad - 1.0) < 1e-15, "inverse conversion");
    Require(std::abs(std::tan(15.0 * VMapConstants::DegToRad) - VMapConstants::TanHalfFov) < 1e-15, "fixed field of view");
    for(double elapsed : {0.0, 1000000000.0})
    {
        Require(FlashTiming::IsOn(elapsed, 2.0), "flash starts on and retains long-run precision");
        Require(FlashTiming::IsOn(elapsed + 0.249, 2.0), "flash before half-cycle");
        Require(!FlashTiming::IsOn(elapsed + 0.25, 2.0), "flash half-cycle boundary");
        Require(!FlashTiming::IsOn(elapsed + 0.499, 2.0), "flash before full-cycle");
        Require(FlashTiming::IsOn(elapsed + 0.5, 2.0), "flash full-cycle boundary");
    }
    Require(EarthLightingTest::rec709(100.0, 100.0, 100.0) == 100.0, "Rec709 neutral channels");
    Require(EarthLightingTest::rec709(1.0, 0.0, 0.0) == 0.2126 &&
            EarthLightingTest::rec709(0.0, 1.0, 0.0) == 0.7152 &&
            EarthLightingTest::rec709(0.0, 0.0, 1.0) == 0.0722, "Rec709 RGB order");
}
void CheckImages()
{
    using MapRendererDetail::ConvertRgbaImage;
    QImage source(2, 2, QImage::Format_ARGB32);
    source.setPixel(0, 0, qRgba(241, 17, 33, 41));
    source.setPixel(1, 0, qRgba(29, 223, 51, 83));
    source.setPixel(0, 1, qRgba(61, 79, 211, 127));
    source.setPixel(1, 1, qRgba(101, 137, 173, 0));
    for(bool flip : {false, true}) for(bool opaque : {false, true})
    for(auto format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB})
    {
        const auto data = ConvertRgbaImage(source, format, flip, opaque);
        Require(data && data->width() == 2 && data->height() == 2, "image dimensions");
        Require(data->properties.format == format, "image format");
        Require(data->properties.dataVariance == vsg::STATIC_DATA, "image variance");
        for(int y = 0; y < 2; ++y) for(int x = 0; x < 2; ++x)
        {
            const QRgb pixel = source.pixel(x, flip ? 1 - y : y);
            const auto actual = (*data)(x, y);
            Require(actual == vsg::ubvec4(qRed(pixel), qGreen(pixel), qBlue(pixel),
                                          opaque ? 255 : qAlpha(pixel)), "RGBA/Y/alpha conversion");
        }
    }
    Require(!ConvertRgbaImage(QImage()), "empty image");
    // Odd RGB888 rows contain padding; conversion must use scan lines.
    QImage padded(1, 2, QImage::Format_RGB888);
    padded.setPixelColor(0, 0, QColor(17, 31, 47));
    padded.setPixelColor(0, 1, QColor(71, 89, 107));
    const auto converted = ConvertRgbaImage(padded);
    Require((*converted)(0, 1) == vsg::ubvec4(71, 89, 107, 255), "padded RGB input");
}
void CheckRotations()
{
    const vsg::dvec3 input(1.37e11, -2.91e10, 4.23e10);
    const Math::CVector vector(input.x, input.y, input.z);
    for(double mjd : {51544.5, 60310.125, 61888.875})
    {
        Math::CVector expected;
        Require(Aerospace::CCoorSys::J20002ECF(mjd, vector, expected), "VersionMath conversion");
        const auto matrix = MapRendererDetail::SkyRotationMatrix(mjd, Math::CMatrix());
        const auto actual = MapRendererDetail::TransformJ2000(input, matrix);
        const vsg::dvec3 reference(expected.GetX(), expected.GetY(), expected.GetZ());
        Require(vsg::length(actual - reference) < 1e-3, "J2000 direction agrees with vector API");
        Require(std::abs(vsg::length(actual) - vsg::length(input)) < 1e-3, "planet distance retained");
        const auto transposed = vector * matrix;
        Require(vsg::length(actual - vsg::dvec3(transposed.GetX(), transposed.GetY(), transposed.GetZ())) > 1e9,
                "asymmetric input detects transposed conversion");
    }
    const double values[3][3] = {{0, -2, 0}, {3, 0, 0}, {0, 0, 4}};
    const Math::CMatrix custom(values, 3, 3);
    const auto selected = MapRendererDetail::SkyRotationMatrix(60310.125, custom);
    Require(MapRendererDetail::TransformJ2000(vsg::dvec3(2, 5, 7), selected) == vsg::dvec3(-10, 6, 28),
            "custom sky matrix overrides Earth rotation");
    Require(MapRendererDetail::TransformJ2000(vsg::dvec3(2, 5, 7), custom) == vsg::dvec3(-10, 6, 28),
            "custom matrix magnitude and orientation");
}
}
int main()
{
    try { CheckSharedValues(); CheckImages(); CheckRotations(); }
    catch(const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    std::cout << "Render data checks passed\n";
    return 0;
}

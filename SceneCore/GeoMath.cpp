#include "GeoMath.h"

#include <GisMath/GisMath.h>
#include <Math/Matrix.h>
#include <Math/Vector.h>

#include <cmath>
#include <mutex>

namespace
{
constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
constexpr double kRad2Deg = 180.0 / 3.14159265358979323846;

void EnsureGis()
{
    static std::once_flag flag;
    std::call_once(flag, []() { GisMath::InitGis(GisMath::WGS_84); });
}
}

namespace GeoMath
{
double SemiMajorAxis()
{
    const auto equator = GeodeticToEcef(0.0, 0.0, 0.0);
    return vsg::length(equator);
}

double SemiMinorAxis()
{
    const auto pole = GeodeticToEcef(0.0, 90.0, 0.0);
    return std::abs(pole.z);
}

vsg::dvec3 GeodeticToEcef(double lonDeg, double latDeg, double height)
{
    EnsureGis();
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
    GisMath::LBH2XYZ(lonDeg * kDeg2Rad, latDeg * kDeg2Rad, height, x, y, z);
    return {x, y, z};
}

void EcefToGeodetic(const vsg::dvec3& ecef, double& lonDeg, double& latDeg, double& height)
{
    EnsureGis();
    double lonRad = 0.0;
    double latRad = 0.0;
    height = 0.0;
    if(!GisMath::XYZ2LBH(ecef.x, ecef.y, ecef.z, lonRad, latRad, height))
    {
        lonDeg = 0.0;
        latDeg = 0.0;
        height = 0.0;
        return;
    }
    lonDeg = lonRad * kRad2Deg;
    latDeg = latRad * kRad2Deg;
}

std::optional<vsg::dvec3> IntersectEllipsoid(const vsg::dvec3& origin, const vsg::dvec3& direction)
{
    EnsureGis();
    Math::CVector start(origin.x, origin.y, origin.z);
    Math::CVector dir(direction.x, direction.y, direction.z);
    Math::CVector hit;
    if(!GisMath::CalLineInterEarth(start, dir, hit))
    {
        return std::nullopt;
    }
    return vsg::dvec3(hit.GetX(), hit.GetY(), hit.GetZ());
}

vsg::dmat4 LocalToWorldMatrix(double lonDeg, double latDeg, const vsg::dvec3& origin)
{
    EnsureGis();
    const Math::CMatrix rotation = GisMath::LOCAL2GLOBAL(lonDeg * kDeg2Rad, latDeg * kDeg2Rad);
    vsg::dmat4 matrix;
    for(unsigned int col = 0; col < 3; ++col)
    {
        for(unsigned int row = 0; row < 3; ++row)
        {
            matrix[col][row] = rotation(row, col);
        }
        matrix[col][3] = 0.0;
    }
    matrix[3][0] = origin.x;
    matrix[3][1] = origin.y;
    matrix[3][2] = origin.z;
    matrix[3][3] = 1.0;
    return matrix;
}
}

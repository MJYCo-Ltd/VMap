#ifndef VMAP_TERRAIN_VIEW_MATH_H
#define VMAP_TERRAIN_VIEW_MATH_H
#include "SceneConstants.h"
#include <Math/TriangleMesh.h>
#include <algorithm>
#include <cmath>
namespace TerrainViewMath
{
inline constexpr double Pi=VMapConstants::Pi;
inline constexpr double Radians=VMapConstants::DegToRad;
inline double MercatorY(double latitude)
{return (1.0-std::asinh(std::tan(std::clamp(latitude,-85.05112878,85.05112878)*Radians))/Pi)*0.5;}
template<class Vector>
inline void IntersectTriangle(const Vector& eye,const Vector& ray,
    const Vector& a,const Vector& b,const Vector& c,double& nearest)
{
    Math::RayTriangleTolerance tolerance;
    tolerance.determinant=1.0e-10;
    tolerance.relativeDeterminant=false;
    tolerance.inclusiveDeterminantThreshold=false;
    tolerance.minimumDistance=0.01;
    tolerance.includeMinimumDistance=false;
    Math::IntersectRayTriangle(std::array<double,3>{double(eye[0]),double(eye[1]),double(eye[2])},
        std::array<double,3>{double(ray[0]),double(ray[1]),double(ray[2])},a,b,c,nearest,tolerance);
}
}
#endif

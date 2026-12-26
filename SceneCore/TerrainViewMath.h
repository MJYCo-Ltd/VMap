#ifndef VMAP_TERRAIN_VIEW_MATH_H
#define VMAP_TERRAIN_VIEW_MATH_H
#include "SceneConstants.h"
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
    const auto e1=b-a,e2=c-a,p=cross(ray,e2);
    const double determinant=dot(e1,p);
    if(std::abs(determinant)<1.0e-10) return;
    const auto offset=eye-a,q=cross(offset,e1);
    const double u=dot(offset,p)/determinant,v=dot(ray,q)/determinant;
    const double distance=dot(e2,q)/determinant;
    if(u>=-1.0e-7 && v>=-1.0e-7 && u+v<=1.0000001 && distance>0.01) nearest=std::min(nearest,distance);
}
}
#endif

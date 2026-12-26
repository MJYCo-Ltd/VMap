#ifndef VMAP_RENDER_VIEW_H
#define VMAP_RENDER_VIEW_H
#include "SceneConstants.h"
namespace MapRendererDetail
{
inline void VisualLook(const SceneViewPoint& view, bool geo, const vsg::dvec3& eye,
                       double distance, vsg::dvec3& look, vsg::dvec3& up)
{
    auto polar = Math::CVecMat::VecPolar((90.0 - view.fAzimuth) * VMapConstants::DegToRad,
                                       view.fElev * VMapConstants::DegToRad, distance);
    if(!polar) polar = Math::CVector(0.0, 0.0, distance);
    const vsg::dvec3 offset(polar.GetX(), polar.GetY(), polar.GetZ());
    up = vsg::dvec3(0.0, 0.0, 1.0);
    look = eye + offset;
    if(geo)
    {
        const auto local = GeoMath::LocalToWorldMatrix(view.stPos.dX, view.stPos.dY, eye);
        look = eye + vsg::dvec3(
            local[0][0] * offset.x + local[1][0] * offset.y + local[2][0] * offset.z,
            local[0][1] * offset.x + local[1][1] * offset.y + local[2][1] * offset.z,
            local[0][2] * offset.x + local[1][2] * offset.y + local[2][2] * offset.z);
        up = vsg::dvec3(local[2][0], local[2][1], local[2][2]);
    }
}
inline vsg::dmat4 BillboardMatrix(const vsg::LookAt* lookAt, const vsg::dvec3& position)
{
    if(!lookAt) return {};
    auto zAxis = lookAt->eye - position;
    if(vsg::length(zAxis) < 1.0e-6) zAxis = vsg::dvec3(0.0, 0.0, 1.0);
    zAxis = vsg::normalize(zAxis);
    auto xAxis = vsg::cross(lookAt->up, zAxis);
    if(vsg::length(xAxis) < 1.0e-6) xAxis = vsg::dvec3(1.0, 0.0, 0.0);
    xAxis = vsg::normalize(xAxis);
    const auto yAxis = vsg::normalize(vsg::cross(zAxis, xAxis));
    return vsg::dmat4(xAxis.x, xAxis.y, xAxis.z, 0.0,
                      yAxis.x, yAxis.y, yAxis.z, 0.0,
                      zAxis.x, zAxis.y, zAxis.z, 0.0,
                      0.0, 0.0, 0.0, 1.0);
}
}
#endif

#include "MapControl.h"

#include <vsg/maths/transform.h>

#include <algorithm>

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg2Rad = kPi / 180.0;
}

MapControl::MapControl(const vsg::ref_ptr<vsgCs::WorldNode>& world, const vsg::ref_ptr<vsg::Camera>& camera):
    Inherit(world, camera),
    m_world(world)
{
}

void MapControl::ApplyViewPoint(const vsg::dvec3& center, double distance, double azimuthDeg, double elevDeg, bool map2d)
{
    m_map2d = map2d;
    setHome(center, distance);
    setCenter(center);
    setDistance(distance);
    const double elev = map2d ? 90.0 : std::clamp(elevDeg, -89.9, 90.0);
    _state.localRotation = getQuaternion(azimuthDeg * kDeg2Rad, -elev * kDeg2Rad);
    clearEvents();
}

void MapControl::SetMode(bool map2d, bool locked)
{
    m_map2d = map2d;
    if(locked && !m_locked)
    {
        clearEvents();
    }
    m_locked = locked;
}

void MapControl::FollowCenter(const vsg::dvec3& center)
{
    setCenter(center);
}

void MapControl::RotateAboutEarthAxis(double radians)
{
    if(radians == 0.0)
    {
        return;
    }
    const auto rotated = vsg::rotate(radians, 0.0, 0.0, 1.0) * _state.center;
    setCenter(rotated);
}

void MapControl::apply(vsg::KeyPressEvent& event)
{
    if(!m_locked)
    {
        MapManipulator::apply(event);
    }
}

void MapControl::apply(vsg::ButtonPressEvent& event)
{
    if(!m_locked)
    {
        MapManipulator::apply(event);
    }
}

void MapControl::apply(vsg::ButtonReleaseEvent& event)
{
    if(!m_locked)
    {
        MapManipulator::apply(event);
    }
}

void MapControl::apply(vsg::MoveEvent& event)
{
    if(!m_locked)
    {
        MapManipulator::apply(event);
    }
}

void MapControl::apply(vsg::ScrollWheelEvent& event)
{
    if(!m_locked)
    {
        MapManipulator::apply(event);
    }
}

void MapControl::apply(vsg::FrameEvent& event)
{
    if(m_map2d)
    {
        double azimuth = 0.0;
        getEulerAngles(_state.localRotation, &azimuth, nullptr);
        _state.localRotation = getQuaternion(azimuth, -0.5 * kPi);
    }
    MapManipulator::apply(event);
}

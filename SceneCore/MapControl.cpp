#include "MapControl.h"
#include "SceneConstants.h"
#include "GeoMath.h"

#include <vsg/maths/transform.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <QtGlobal>

namespace
{
constexpr double kPi = VMapConstants::Pi;
constexpr double kDeg2Rad = VMapConstants::DegToRad;

vsg::dmat4 OrbitPose(const vsg::dvec3& center, const vsg::dmat4& frame, const vsg::dquat& rotation, double distance)
{
    return vsg::translate(center) * frame * vsg::rotate(rotation) * vsg::translate(0.0, 0.0, distance);
}
}

MapControl::MapControl(const vsg::ref_ptr<vsgCs::WorldNode>& world, const vsg::ref_ptr<vsg::Camera>& camera):
    Inherit(world, camera),
    m_world(world)
{
}

void MapControl::ApplyViewPoint(const vsg::dvec3& center, double distance, double azimuthDeg, double elevDeg, bool map2d)
{
    m_map2d = map2d;
    const auto target = std::isfinite(center.x) && std::isfinite(center.y) && std::isfinite(center.z)
        && vsg::length2(center) > 1.0 ? center : _state.center;
    distance = std::isfinite(distance) ? std::max(1.0, distance) : 1.0;
    azimuthDeg = std::isfinite(azimuthDeg) ? azimuthDeg : 0.0;
    elevDeg = std::isfinite(elevDeg) ? elevDeg : 90.0;
    setHome(target, distance);
    setCenter(target);
    setDistance(distance);
    const double elev = map2d ? 90.0 : std::clamp(elevDeg, -89.9, 90.0);
    _state.localRotation = getQuaternion(azimuthDeg * kDeg2Rad, -elev * kDeg2Rad);
    m_surfaceView.reset();
    m_scrollTask=false;m_scrollFrame=false;
    m_poseDirty = true;
    clearEvents();
}

void MapControl::RefreshCamera()
{
    if(!m_poseDirty)
    {
        return;
    }
    // FollowCenter and an explicit viewpoint can change state after FrameEvent.
    // Rebuild the same pose without servicing animation or input a second time.
    _viewMatrix = OrbitPose(_state.center, _state.centerRotation, _state.localRotation, _state.distance);
    auto lookAt = _camera->viewMatrix.cast<vsg::LookAt>();
    if(!lookAt)
    {
        lookAt = vsg::LookAt::create();
        _camera->viewMatrix = lookAt;
    }
    lookAt->set(_viewMatrix);
    m_poseDirty = false;
}

void MapControl::SyncCameraCache(bool constrained, bool terrainAdjusted)
{
    // Picking must use the corrected pose too. An ordinary static floor keeps
    // its requested orbit, so repeated corrections cannot accumulate movement.
    if(constrained)
    {
        _viewMatrix = _camera->viewMatrix->inverse();
        m_surfaceView = _viewMatrix;
        // The native FrameEvent rebuilds its pose from _state every frame.
        // Commit an async surface correction, or a wheel step meeting the
        // ground, once to that state. Ordinary static floors and tracking keep
        // their existing requested-orbit behaviour.
        if(terrainAdjusted || m_scrollFrame) PrepareInteraction();
    }
    else
    {
        m_surfaceView.reset();
    }
    m_scrollFrame=false;
}

void MapControl::PrepareInteraction()
{
    if(!m_surfaceView || m_tracking || m_map2d)
    {
        return;
    }
    // Start a new gesture at the visible pose. Keeping an underground orbit
    // centre would make reverse zoom spend many steps below the terrain.
    // Rebase once per gesture, never while a stationary frame or tracked target
    // is being corrected, and retain the same world orientation and range.
    const auto& pose = *m_surfaceView;
    const vsg::dvec3 eye(pose[3][0], pose[3][1], pose[3][2]);
    const vsg::dvec3 backward(pose[2][0], pose[2][1], pose[2][2]);
    const auto center = eye - backward * _state.distance;
    auto frame = _geoServices->localToWorldMatrix(center);
    frame[3] = vsg::dvec4(0.0, 0.0, 0.0, 1.0);
    auto local = vsg::inverse(frame) * pose;
    local[3] = vsg::dvec4(0.0, 0.0, 0.0, 1.0);
    vsg::dvec3 translation, scale;
    vsg::dquat rotation;
    if(!vsg::decompose(local, translation, rotation, scale))
    {
        return;
    }
    setCenter(center);
    _state.localRotation = rotation;
    _viewMatrix = pose;
    _camera->viewMatrix.cast<vsg::LookAt>()->set(pose);
    m_surfaceView.reset();
    m_poseDirty = true;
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
    if(center != _state.center)
    {
        setCenter(center);
        m_poseDirty = true;
    }
}

void MapControl::RotateAboutEarthAxis(double radians)
{
    if(radians == 0.0)
    {
        return;
    }
    const auto rotated = vsg::rotate(radians, 0.0, 0.0, 1.0) * _state.center;
    setCenter(rotated);
    m_poseDirty = true;
}

void MapControl::apply(vsg::KeyPressEvent& event)
{
    if(!m_locked)
    {
        PrepareInteraction();
        MapManipulator::apply(event);
        m_poseDirty = true;
    }
}

void MapControl::apply(vsg::ButtonPressEvent& event)
{
    if(!m_locked)
    {
        PrepareInteraction();
        MapManipulator::apply(event);
        m_poseDirty = true;
    }
}

void MapControl::apply(vsg::ButtonReleaseEvent& event)
{
    if(!m_locked)
    {
        MapManipulator::apply(event);
        m_poseDirty = true;
    }
}

void MapControl::apply(vsg::MoveEvent& event)
{
    if(!m_locked)
    {
        if(event.mask != 0)
        {
            PrepareInteraction();
        }
        MapManipulator::apply(event);
        m_poseDirty = event.mask != 0 || m_poseDirty;
    }
}

void MapControl::apply(vsg::ScrollWheelEvent& event)
{
    if(!m_locked)
    {
        if(event.delta.x != 0.0 || event.delta.y != 0.0)
        {
            PrepareInteraction();
            if(qEnvironmentVariableIntValue("VMAP_TEST_CAMERA") == 1)
            {
                // Observe the orbit which the native handler will actually
                // zoom, after rebasing and before input changes its distance.
                const auto pose = OrbitPose(_state.center, _state.centerRotation, _state.localRotation, _state.distance);
                double longitude = 0.0, latitude = 0.0, height = 0.0;
                GeoMath::EcefToGeodetic({pose[3][0], pose[3][1], pose[3][2]}, longitude, latitude, height);
                std::fprintf(stderr, "Camera wheel start: lon %.12g lat %.12g eye %.12g distance %.12g dx %.12g dy %.12g\n",
                    longitude, latitude, height, _state.distance, double(event.delta.x), double(event.delta.y));
            }
        }
        MapManipulator::apply(event);
        if(event.delta.x != 0.0 || event.delta.y != 0.0)
        {
            m_scrollTask=_task._type==TASK_ZOOM;
            m_scrollFrame=true;
        }
        m_poseDirty = true;
    }
}

void MapControl::apply(vsg::FrameEvent& event)
{
    m_scrollFrame=m_scrollFrame || (m_scrollTask && _task._type==TASK_ZOOM);
    if(m_map2d)
    {
        double azimuth = 0.0;
        getEulerAngles(_state.localRotation, &azimuth, nullptr);
        _state.localRotation = getQuaternion(azimuth, -0.5 * kPi);
    }
    MapManipulator::apply(event);
    if(_task._type!=TASK_ZOOM) m_scrollTask=false;
    m_poseDirty = false;
}

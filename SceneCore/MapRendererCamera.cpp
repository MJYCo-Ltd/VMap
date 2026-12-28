#include "MapRendererInternal.h"
#include "SceneConstants.h"
#include "RenderView.h"
#include "SceneTraversal.h"
#include <cstdio>
#include <limits>

using namespace MapRendererDetail;

void CameraController::Setup(VkExtent2D extent)
{
    auto lookAt = vsg::LookAt::create(vsg::dvec3(0.0, -20000000.0, 0.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 0.0, 1.0));
    auto perspective = vsg::Perspective::create(30.0, 1280.0 / 720.0, 100.0, 2.0e11);
    m_view.camera = vsg::Camera::create(perspective, lookAt, vsg::ViewportState::create(extent));
}

bool CameraController::MatchView(const MapBusinessState& map, const ViewBusinessState& view, vsg::Window* window)
{
    const bool map2d = map.dimension == MAP_2D;
    const bool typeChanged = m_view.type != map.dimension;
    int width = view.width;
    int height = view.height;
    if(window)
    {
        const auto extent = window->extent2D();
        if(extent.width > 0 && extent.height > 0)
        {
            width = static_cast<int>(extent.width);
            height = static_cast<int>(extent.height);
        }
    }
    const bool sizeChanged = m_view.width != width || m_view.height != height;
    const bool projectionChanged = typeChanged || sizeChanged || m_view.width == 0;
    if(projectionChanged)
    {
        ApplyProjection(map2d, width, height);
        m_view.width = width;
        m_view.height = height;
    }
    if(typeChanged || view.homeRevision != m_appliedHomeRevision ||
        map.worldRevision != m_appliedMapRevision || !m_homeApplied)
    {
        LookAt(view.viewPoint, map2d);
        m_appliedHomeRevision = view.homeRevision;
        m_appliedMapRevision = map.worldRevision;
        m_homeApplied = true;
    }
    m_view.type = map.dimension;
    return projectionChanged;
}

void CameraController::ApplyProjection(bool map2d, int width, int height)
{
    if(!m_view.camera)
    {
        return;
    }
    width = std::max(1, width);
    height = std::max(1, height);
    const double aspect = static_cast<double>(width) / static_cast<double>(height);
    if(map2d)
    {
        const double halfH = 12000000.0;
        const double halfW = halfH * aspect;
        m_view.camera->projectionMatrix = vsg::Orthographic::create(-halfW, halfW, -halfH, halfH, 1.0, 80000000.0);
    }
    else
    {
        m_view.camera->projectionMatrix = vsg::Perspective::create(30.0, aspect, 100.0, 2.0e11);
    }
    if(m_view.camera->viewportState)
    {
        m_view.camera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
}

void CameraController::LookAt(const SceneViewPoint& point, bool map2d)
{
    if(!m_view.camera)
    {
        return;
    }
    const auto target = GeoMath::GeodeticToEcef(point.stPos.dX, point.stPos.dY, point.stPos.dZ);
    const auto local = GeoMath::LocalToWorldMatrix(point.stPos.dX, point.stPos.dY, target);
    const vsg::dvec3 east(local[0][0], local[0][1], local[0][2]);
    const vsg::dvec3 north(local[1][0], local[1][1], local[1][2]);
    const vsg::dvec3 up(local[2][0], local[2][1], local[2][2]);
    constexpr double kDeg2Rad = VMapConstants::DegToRad;
    const double elev = map2d ? 90.0 : std::clamp(static_cast<double>(point.fElev), -89.9, 90.0);
    const double az = static_cast<double>(point.fAzimuth) * kDeg2Rad;
    const double distance = std::max(1.0, static_cast<double>(point.fDistance));
    const vsg::dvec3 heading = east * std::sin(az) + north * std::cos(az);
    const vsg::dvec3 toEye = -heading * std::cos(elev * kDeg2Rad) + up * std::sin(elev * kDeg2Rad);
    auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>();
    if(!lookAt)
    {
        lookAt = vsg::LookAt::create();
        m_view.camera->viewMatrix = lookAt;
    }
    lookAt->eye = target + toEye * distance;
    lookAt->center = target;
    lookAt->up = elev > 89.0 ? heading : up;
}

bool CameraController::ConstrainCamera(ISceneNode* root, vsg::Viewer* viewer, bool defaultEarthVisible, double frameSeconds)
{
    m_cameraTerrainAdjusted=false;
    if(!m_view.camera || !m_view.camera->viewMatrix)
    {
        return false;
    }
    bool constrained = false;
    auto perspective = m_view.camera->projectionMatrix.cast<vsg::Perspective>();
    const bool project = m_world.projectTerrainContent();
    const bool groundEnabled = perspective && (defaultEarthVisible || project) && m_view.type == MAP_3D;
    double longitude = 0.0, latitude = 0.0, rawHeight = 0.0,
           ground = project ? std::numeric_limits<double>::quiet_NaN() : 0.0, eyeHeight = 0.0;
    if(groundEnabled)
    {
        auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>();
        if(!lookAt)
        {
            lookAt = vsg::LookAt::create();
            lookAt->set(m_view.camera->viewMatrix->inverse());
            m_view.camera->viewMatrix = lookAt;
        }
        const auto finite = [](const vsg::dvec3& value)
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        };
        if(!finite(lookAt->eye) || !finite(lookAt->center) || !finite(lookAt->up)
            || vsg::length2(lookAt->center - lookAt->eye) < 1.0e-16
            || vsg::length2(vsg::cross(lookAt->center - lookAt->eye, lookAt->up)) < 1.0e-16)
        {
            lookAt->eye = m_lastCameraEye;
            lookAt->center = m_lastCameraCenter;
            lookAt->up = m_lastCameraUp;
            constrained = true;
        }
        // Select the same patch that will be drawn before querying its triangles.
        // MapControl uses this same constraint with native and fallback worlds.
        const auto eyeBeforeTerrain=lookAt->eye;
        m_world.UpdateLocalTerrain(viewer, defaultEarthVisible, frameSeconds);
        // A completed terrain patch can remove an earlier conservative lift.
        // The manipulator must retain that corrected visible pose as well.
        m_cameraTerrainAdjusted=lookAt->eye!=eyeBeforeTerrain;
        constrained=constrained || m_cameraTerrainAdjusted;
        if(vsg::length2(lookAt->eye) > 1.0)
        {
            GeoMath::EcefToGeodetic(lookAt->eye, longitude, latitude, rawHeight);
        }
        else
        {
            // Geodetic coordinates are undefined at the Earth centre. Use the
            // current focus to choose a surface normal for a safe recovery.
            double focusHeight = 0.0;
            GeoMath::EcefToGeodetic(lookAt->center, longitude, latitude, focusHeight);
            rawHeight = -GeoMath::SemiMajorAxis();
        }
        // Above the whole terrain envelope, the original 100 m near plane is
        // already safe. Avoid sampling or preparing terrain for distant views.
        if(project || rawHeight < 35000.0)
        {
            ground = m_world.GroundHeightAt(longitude, latitude);
        }
        eyeHeight = rawHeight;
        if(std::isfinite(ground) && rawHeight < ground + 2.0)
        {
            const auto lifted = GeoMath::GeodeticToEcef(longitude, latitude, ground + 2.0001);
            const auto displacement = lifted - lookAt->eye;
            lookAt->eye = lifted;
            // vsgCs stores eye + unit forward as the centre. Moving both points
            // preserves heading, pitch and up, including a nearly level view.
            lookAt->center += displacement;
            constrained = true;
            GeoMath::EcefToGeodetic(lookAt->eye, longitude, latitude, eyeHeight);
        }
        perspective->nearDistance = std::isfinite(ground)
            ? std::clamp((eyeHeight - ground) * 0.25, 0.1, 100.0)
            : (project ? 0.1 : 100.0);
        m_lastCameraEye = lookAt->eye;
        m_lastCameraCenter = lookAt->center;
        m_lastCameraUp = lookAt->up;
    }
    else
    {
        m_world.UpdateLocalTerrain(viewer, defaultEarthVisible, frameSeconds);
        if(perspective && m_groundNearActive)
        {
            perspective->nearDistance = 100.0;
        }
    }
    m_groundNearActive = groundEnabled;
    // CameraGroup limits are evaluated with the final eye position and can
    // retain an even closer near plane. The far plane is never shortened.
    if(perspective && root)
    {
        double nearest = 1.0e30, farthest = 0.0;
        MatchCameraClip(root, nearest, farthest);
        if(nearest < 1.0e29)
        {
            perspective->nearDistance = std::min(perspective->nearDistance, std::max(1.0, nearest * 0.5));
            perspective->farDistance = std::max(perspective->farDistance, farthest * 1.5);
        }
    }
    if(m_view.diagnostics && groundEnabled)
    {
        std::fprintf(stderr, "Camera ground: lon %.12g lat %.12g raw %.12g ground %.12g eye %.12g near %.12g\n",
            longitude, latitude, rawHeight, ground, eyeHeight, perspective->nearDistance);
    }
    return constrained;
}

double RenderViewport::MetersPerPixel(const vsg::dvec3& ecef) const
{
    const double pixels = std::max(1, height);
    if(!camera)
    {
        return 1.0;
    }
    if(auto ortho = camera->projectionMatrix.cast<vsg::Orthographic>())
    {
        return (ortho->top - ortho->bottom) / pixels;
    }
    if(auto lookAt = camera->viewMatrix.cast<vsg::LookAt>())
    {
        constexpr double kTanHalfFov = VMapConstants::TanHalfFov;
        return vsg::length(lookAt->eye - ecef) * 2.0 * kTanHalfFov / pixels;
    }
    return 1.0;
}

void RenderViewport::UpdateBillboard(ScreenSizedNode& sized, const vsg::LookAt* lookAt) const
{
    const double radius = sized.pixels * MetersPerPixel(sized.ecef);
    const auto billboard = BillboardMatrix(lookAt, sized.ecef);
    sized.transform->matrix = vsg::translate(sized.ecef) * billboard * vsg::scale(radius, radius, radius);
}

double CameraController::UpdateViewDependent(double distance)
{
    if(!m_view.camera)
    {
        return 0.0;
    }
    if(distance <= 0.0)
    {
        if(auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>())
        {
            distance = vsg::length(lookAt->eye - lookAt->center);
        }
    }
    distance = std::max(1.0, distance);
    if(auto ortho = m_view.camera->projectionMatrix.cast<vsg::Orthographic>())
    {
        constexpr double kTanHalfFov = VMapConstants::TanHalfFov;
        const double aspect = static_cast<double>(std::max(1, m_view.width)) / std::max(1, m_view.height);
        const double halfH = distance * kTanHalfFov;
        ortho->left = -halfH * aspect;
        ortho->right = halfH * aspect;
        ortho->bottom = -halfH;
        ortho->top = halfH;
        ortho->nearDistance = 1.0;
        ortho->farDistance = distance + 4.0 * GeoMath::SemiMajorAxis();
    }

    return distance;
}

bool CameraController::TrackCenter(ISceneNode* node, vsg::dvec3& center) const
{
    if(!node)
    {
        return false;
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        const auto& state = m_view.SatelliteState(satellite);
        if(!state.hasPosition) return false;
        const auto& pos = state.position;
        center = vsg::dvec3(pos.x, pos.y, pos.z);
        return true;
    }
    auto boundsOf = [this](ISceneNode* target, vsg::dvec3& out) -> bool
    {
        auto* osg = dynamic_cast<IOsgSceneNode*>(target);
        if(!osg)
        {
            return false;
        }

        auto* real = m_nodes.Find(osg);
        if(!real)
        {
            return false;
        }
        vsg::ComputeBounds bounds;
        real->accept(bounds);
        if(!bounds.bounds.valid())
        {
            return false;
        }
        out = (bounds.bounds.min + bounds.bounds.max) * 0.5;
        return true;
    };
    if(boundsOf(node, center))
    {
        return true;
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        return boundsOf(point->DrawPoint(), center);
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        return boundsOf(line->DrawLine(), center);
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        return boundsOf(polygon->DrawPolygon(), center);
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        return TrackCenter(location->SceneNode(), center);
    }

    return false;
}

void CameraController::MatchCameraClip(ISceneNode* node, double& nearest, double& farthest)
{
    struct MatchCameraClipVisit;
    if(!SceneTree::RenderMatchIndex::Contains(node, SceneTree::MatchKind::Clip)) return;
    SceneTree::Visit<MatchCameraClipVisit> visit(node);
    if(!visit) return;
    if(!node || !m_view.camera)
    {
        return;
    }
    if(auto* cameraGroup = dynamic_cast<CCameraGroupImpl*>(node))
    {
        if(auto* real = m_nodes.Group(cameraGroup))
        {
            vsg::ComputeBounds bounds;
            real->accept(bounds);
            if(bounds.bounds.valid())
            {
                if(auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>())
                {
                    const auto eye = lookAt->eye;
                    const vsg::dvec3 corners[8] = {
                        {bounds.bounds.min.x, bounds.bounds.min.y, bounds.bounds.min.z},
                        {bounds.bounds.min.x, bounds.bounds.min.y, bounds.bounds.max.z},
                        {bounds.bounds.min.x, bounds.bounds.max.y, bounds.bounds.min.z},
                        {bounds.bounds.min.x, bounds.bounds.max.y, bounds.bounds.max.z},
                        {bounds.bounds.max.x, bounds.bounds.min.y, bounds.bounds.min.z},
                        {bounds.bounds.max.x, bounds.bounds.min.y, bounds.bounds.max.z},
                        {bounds.bounds.max.x, bounds.bounds.max.y, bounds.bounds.min.z},
                        {bounds.bounds.max.x, bounds.bounds.max.y, bounds.bounds.max.z}
                    };
                    for(const auto& corner : corners)
                    {
                        const double distance = vsg::length(corner - eye);
                        nearest = std::min(nearest, distance);
                        farthest = std::max(farthest, distance);
                    }
                }
            }
        }
    }
    for(auto* child : SceneTree::RenderMatchIndex::Children(node, SceneTree::MatchKind::Clip)) MatchCameraClip(child, nearest, farthest);
}

#include "MapRendererInternal.h"
#include "MapRendererText.h"

using namespace MapRendererDetail;

namespace
{
class EyeLockedSky : public vsg::Inherit<vsg::Group, EyeLockedSky>
{
public:
    void traverse(vsg::RecordTraversal& visitor) const override
    {
        auto* state = visitor.getState();
        if(!state)
        {
            vsg::Group::traverse(visitor);
            return;
        }
        vsg::dmat4 locked = state->modelviewMatrixStack.top();
        locked[3][0] = 0.0;
        locked[3][1] = 0.0;
        locked[3][2] = 0.0;
        state->modelviewMatrixStack.push(locked);
        vsg::Group::traverse(visitor);
        state->modelviewMatrixStack.pop();
    }
    using vsg::Group::traverse;
};
}

MapRenderer::MapRenderer(QtSceneGraph* scene):
    m_scene(scene),
    m_textCache(std::make_unique<TextCache>())
{
}

MapRenderer::~MapRenderer() = default;

bool MapRenderer::Setup(vsg::ref_ptr<vsg::Window> window)
{
    if(!window)
    {
        return false;
    }
    m_window = std::move(window);
    m_sceneRoot = vsg::Group::create();
    m_worldGroup = vsg::Group::create();
    m_worldDraw = vsg::Switch::create();
    // The default Earth receives model shadows in the main pass, but is not a
    // shadow caster: redrawing its global/local meshes adds no useful model detail.
    m_worldDraw->addChild(kColorOnlyMask, m_worldGroup);
    m_hudRoot = vsg::Group::create();
    m_labelRoot = vsg::Group::create();
    m_hudRoot->addChild(m_labelRoot);
    m_skyRoot = EyeLockedSky::create();
    m_skyTransform = vsg::MatrixTransform::create();
    m_skyRoot->addChild(m_skyTransform);
    auto colorOnly = vsg::Switch::create();
    colorOnly->addChild(kColorOnlyMask, m_skyRoot);
    m_sceneRoot->addChild(colorOnly);

    m_ambient = vsg::AmbientLight::create();
    m_ambient->intensity = 0.055f;
    m_sunLight = vsg::DirectionalLight::create();
    // PBR diffuse includes 1/pi; keep energy linear until the HDR output pass.
    m_sunLight->intensity = 3.3f;
    m_sunLight->direction = m_appliedSunDir;
    m_sunShadows = vsg::HardShadows::create(0);
    m_sunLight->shadowSettings = m_sunShadows;
    m_skyFill = vsg::DirectionalLight::create();
    m_groundFill = vsg::DirectionalLight::create();
    m_skyFill->intensity = 0.0f;
    m_groundFill->intensity = 0.0f;
    m_sceneRoot->addChild(m_ambient);
    m_sceneRoot->addChild(m_sunLight);
    m_fillDraw = vsg::Switch::create();
    m_fillDraw->addChild(false, m_skyFill);
    m_fillDraw->addChild(false, m_groundFill);
    m_sceneRoot->addChild(m_fillDraw);
    m_planetRoot = vsg::Group::create();
    m_flatRoot = vsg::Group::create();
    colorOnly->addChild(kColorOnlyMask, m_planetRoot);
    m_sceneRoot->addChild(m_flatRoot);
    m_onTopRoot = vsg::Group::create();
    colorOnly->addChild(kColorOnlyMask, m_onTopRoot);

    const auto extent = m_window->extent2D();
    auto lookAt = vsg::LookAt::create(vsg::dvec3(0.0, -20000000.0, 0.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 0.0, 1.0));
    auto perspective = vsg::Perspective::create(30.0, 1280.0 / 720.0, 100.0, 2.0e11);
    m_camera = vsg::Camera::create(perspective, lookAt, vsg::ViewportState::create(extent));
    auto skyLookAt = vsg::LookAt::create(vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, -1.0, 0.0), vsg::dvec3(0.0, 0.0, 1.0));
    auto skyPerspective = vsg::Perspective::create(30.0, 1280.0 / 720.0, 0.05, 2.0);
    m_skyCamera = vsg::Camera::create(skyPerspective, skyLookAt, vsg::ViewportState::create(extent));
    auto hudLookAt = vsg::LookAt::create(vsg::dvec3(0.0, 0.0, 1.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 1.0, 0.0));
    auto hudOrtho = vsg::Orthographic::create(0.0, static_cast<double>(extent.width), 0.0, static_cast<double>(extent.height), 0.1, 10.0);
    m_hudCamera = vsg::Camera::create(hudOrtho, hudLookAt, vsg::ViewportState::create(extent));
    return true;
}

void MapRenderer::BindViewer(vsg::ref_ptr<vsg::Viewer> viewer)
{
    m_viewer = std::move(viewer);
}

bool MapRenderer::TakeCompileRequest()
{
    const bool needed = m_compileNeeded;
    m_compileNeeded = false;
    return needed;
}

bool MapRenderer::TakeWorldInitRequest()
{
    const bool needed = m_worldInitNeeded;
    m_worldInitNeeded = false;
    return needed;
}

void MapRenderer::Match()
{
    m_sceneModelFlags = 0;
    m_atmosphereEnabled = false;
    m_sunVisible = false;
    m_defaultEarthVisible = false;
    MatchScene();
    if(m_scene && m_scene->mapImpl())
    {
        const auto map = m_scene->mapImpl()->Snapshot();
        MatchMap(map);
        if(m_scene->mainQtWindow() && m_scene->mainQtWindow()->mainView())
        {
            MatchView(map, m_scene->mainQtWindow()->mainView()->Snapshot());
        }
        MatchLighting(map);
        MatchSky(map);
        MatchPlanets(map);
        MatchFlatRegions();
        MatchPlots();
        if(m_scene->userRoot())
        {
            double nearest = 1.0e30;
            double farthest = 0.0;
            MatchCameraClip(m_scene->userRoot(), nearest, farthest);
            if(nearest < 1.0e29 && m_camera)
            {
                if(auto* perspective = dynamic_cast<vsg::Perspective*>(m_camera->projectionMatrix.get()))
                {
                    perspective->nearDistance = std::min(perspective->nearDistance, std::max(1.0, nearest * 0.5));
                    perspective->farDistance = std::max(perspective->farDistance, farthest * 1.5);
                }
            }
            MatchAlwaysOnTop(m_scene->userRoot(), false);
        }
        if(m_scene->mapImpl())
        {
            const bool mapOnTop = m_scene->mapImpl()->IsAlwasOnTop();
            for(auto* child : m_scene->mapImpl()->Snapshot().children)
            {
                MatchAlwaysOnTop(child, mapOnTop);
            }
        }
        SyncAlwaysOnTopOverlay();
        if(m_scene->userRoot())
        {
            MatchNodeAbilities(m_scene->userRoot());
            MatchVisualGroups(m_scene->userRoot());
        }
    }
    else if(m_scene && m_scene->mainQtWindow() && m_scene->mainQtWindow()->mainView())
    {
        MatchView(MapBusinessState{}, m_scene->mainQtWindow()->mainView()->Snapshot());
    }
    const int textReady = m_textCache->Poll();
    m_hudTextDirty |= (textReady & TextCache::Hud) != 0;
    m_labelTextDirty |= (textReady & TextCache::Labels) != 0;
    MatchHud();
    MatchScreenLabels();
    m_textCache->Trim();
    // Native-globe fallback uses Trackball rather than MapControl, so it has no
    // post-event UpdateViewDependent call in QtRender. Keep its switch in sync too.
    if(!m_worldNode)
    {
        UpdateLocalTerrain();
    }
}

void MapRenderer::MatchScene()
{
    if(!m_scene || !m_sceneRoot)
    {
        return;
    }
    if(auto* root = m_scene->userRoot())
    {
        root->Init();
        if(auto* osg = dynamic_cast<IOsgSceneNode*>(root))
        {
            auto node = vsg::ref_ptr<vsg::Node>(osg->GetRealNode());
            const auto& children = m_sceneRoot->children;
            const bool attached = std::find(children.begin(), children.end(), node) != children.end();
            if(!attached)
            {
                m_sceneRoot->addChild(node);
            }
        }
        SyncGroup(dynamic_cast<vsg::Group*>(root->GetRealNode()), root->Children(), nullptr);
    }
}

void MapRenderer::MatchMap(const MapBusinessState& state)
{
    if(!m_scene || !m_scene->mapImpl())
    {
        return;
    }
    auto* map = m_scene->mapImpl();
    map->Init();
    auto* mapGroup = dynamic_cast<vsg::Group*>(map->GetRealNode());
    if(!mapGroup)
    {
        return;
    }

    bool imagery = true;
    for(const auto& layer : state.layers)
    {
        if(layer.name == "earth-image")
        {
            imagery = layer.visible;
        }
    }
    if(!m_worldReady || state.worldRevision != m_appliedWorldRevision || imagery != m_appliedImagery)
    {
        RebuildWorld(state, imagery);
        m_appliedWorldRevision = state.worldRevision;
        m_appliedImagery = imagery;
        m_worldReady = true;
        m_compileNeeded = true;
    }

    SyncGroup(mapGroup, state.children, m_worldDraw.get());
    m_defaultEarthVisible = m_defaultEarthContent && state.type == MAP_3D && map->IsVisible();
}

void MapRenderer::MatchView(const MapBusinessState& map, const ViewBusinessState& view)
{
    const bool map2d = map.type == MAP_2D;
    const bool typeChanged = m_appliedType != map.type;
    int width = view.width;
    int height = view.height;
    if(m_window)
    {
        const auto extent = m_window->extent2D();
        if(extent.width > 0 && extent.height > 0)
        {
            width = static_cast<int>(extent.width);
            height = static_cast<int>(extent.height);
        }
    }
    const bool sizeChanged = m_appliedWidth != width || m_appliedHeight != height;
    if(typeChanged || sizeChanged || m_appliedWidth == 0)
    {
        ApplyProjection(map2d, width, height);
        ApplyHudProjection(width, height);
        m_appliedWidth = width;
        m_appliedHeight = height;
    }
    if(typeChanged || view.homeRevision != m_appliedHomeRevision || m_appliedHomeRevision == 0)
    {
        LookAt(view.viewPoint, map2d);
        m_appliedHomeRevision = view.homeRevision;
    }
    m_appliedType = map.type;
}

void MapRenderer::ApplyProjection(bool map2d, int width, int height)
{
    if(!m_camera)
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
        m_camera->projectionMatrix = vsg::Orthographic::create(-halfW, halfW, -halfH, halfH, 1.0, 80000000.0);
    }
    else
    {
        m_camera->projectionMatrix = vsg::Perspective::create(30.0, aspect, 100.0, 2.0e11);
    }
    if(m_camera->viewportState)
    {
        m_camera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
    if(m_skyCamera)
    {
        m_skyCamera->projectionMatrix = vsg::Perspective::create(30.0, aspect, 0.05, 2.0);
        if(m_skyCamera->viewportState)
        {
            m_skyCamera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        }
    }
}

void MapRenderer::LookAt(const SceneViewPoint& point, bool map2d)
{
    if(!m_camera)
    {
        return;
    }
    const auto target = GeoMath::GeodeticToEcef(point.stPos.dX, point.stPos.dY, 0.0);
    const auto local = GeoMath::LocalToWorldMatrix(point.stPos.dX, point.stPos.dY, target);
    const vsg::dvec3 east(local[0][0], local[0][1], local[0][2]);
    const vsg::dvec3 north(local[1][0], local[1][1], local[1][2]);
    const vsg::dvec3 up(local[2][0], local[2][1], local[2][2]);
    constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
    const double elev = map2d ? 90.0 : std::clamp(static_cast<double>(point.fElev), -89.9, 90.0);
    const double az = static_cast<double>(point.fAzimuth) * kDeg2Rad;
    const double distance = std::max(1.0, static_cast<double>(point.fDistance));
    const vsg::dvec3 heading = east * std::sin(az) + north * std::cos(az);
    const vsg::dvec3 toEye = -heading * std::cos(elev * kDeg2Rad) + up * std::sin(elev * kDeg2Rad);
    auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>();
    if(!lookAt)
    {
        lookAt = vsg::LookAt::create();
        m_camera->viewMatrix = lookAt;
    }
    lookAt->eye = target + toEye * distance;
    lookAt->center = target;
    lookAt->up = elev > 89.0 ? heading : up;
}

double MapRenderer::MetersPerPixel(const vsg::dvec3& ecef) const
{
    const double height = std::max(1, m_appliedHeight);
    if(!m_camera)
    {
        return 1.0;
    }
    if(auto ortho = m_camera->projectionMatrix.cast<vsg::Orthographic>())
    {
        return (ortho->top - ortho->bottom) / height;
    }
    if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
    {
        constexpr double kTanHalfFov = 0.2679491924311228;
        return vsg::length(lookAt->eye - ecef) * 2.0 * kTanHalfFov / height;
    }
    return 1.0;
}

void MapRenderer::UpdateViewDependent(double distance)
{
    if(!m_camera)
    {
        return;
    }
    UpdateLocalTerrain();
    if(distance <= 0.0)
    {
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            distance = vsg::length(lookAt->eye - lookAt->center);
        }
    }
    distance = std::max(1.0, distance);
    if(auto ortho = m_camera->projectionMatrix.cast<vsg::Orthographic>())
    {
        constexpr double kTanHalfFov = 0.2679491924311228;
        const double aspect = static_cast<double>(std::max(1, m_appliedWidth)) / std::max(1, m_appliedHeight);
        const double halfH = distance * kTanHalfFov;
        ortho->left = -halfH * aspect;
        ortho->right = halfH * aspect;
        ortho->bottom = -halfH;
        ortho->top = halfH;
        ortho->nearDistance = 1.0;
        ortho->farDistance = distance + 4.0 * GeoMath::SemiMajorAxis();
    }

    for(auto& [node, sized] : m_screenSized)
    {
        const double radius = sized.pixels * MetersPerPixel(sized.ecef);
        vsg::dmat4 billboard;
        if(m_camera)
        {
            if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
            {
                auto zAxis = lookAt->eye - sized.ecef;
                if(vsg::length(zAxis) < 1.0e-6)
                {
                    zAxis = vsg::dvec3(0.0, 0.0, 1.0);
                }
                zAxis = vsg::normalize(zAxis);
                auto xAxis = vsg::cross(lookAt->up, zAxis);
                if(vsg::length(xAxis) < 1.0e-6)
                {
                    xAxis = vsg::dvec3(1.0, 0.0, 0.0);
                }
                xAxis = vsg::normalize(xAxis);
                const auto yAxis = vsg::normalize(vsg::cross(zAxis, xAxis));
                billboard = vsg::dmat4(
                    xAxis.x, xAxis.y, xAxis.z, 0.0,
                    yAxis.x, yAxis.y, yAxis.z, 0.0,
                    zAxis.x, zAxis.y, zAxis.z, 0.0,
                    0.0, 0.0, 0.0, 1.0);
            }
        }
        sized.transform->matrix = vsg::translate(sized.ecef) * billboard * vsg::scale(radius, radius, radius);
    }
    for(auto& sized : m_planetStars)
    {
        if(!sized.transform)
        {
            continue;
        }
        const double radius = sized.pixels * MetersPerPixel(sized.ecef);
        vsg::dmat4 billboard;
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            auto zAxis = lookAt->eye - sized.ecef;
            if(vsg::length(zAxis) < 1.0e-6)
            {
                zAxis = vsg::dvec3(0.0, 0.0, 1.0);
            }
            zAxis = vsg::normalize(zAxis);
            auto xAxis = vsg::cross(lookAt->up, zAxis);
            if(vsg::length(xAxis) < 1.0e-6)
            {
                xAxis = vsg::dvec3(1.0, 0.0, 0.0);
            }
            xAxis = vsg::normalize(xAxis);
            const auto yAxis = vsg::normalize(vsg::cross(zAxis, xAxis));
            billboard = vsg::dmat4(
                xAxis.x, xAxis.y, xAxis.z, 0.0,
                yAxis.x, yAxis.y, yAxis.z, 0.0,
                zAxis.x, zAxis.y, zAxis.z, 0.0,
                0.0, 0.0, 0.0, 1.0);
        }
        sized.transform->matrix = vsg::translate(sized.ecef) * billboard * vsg::scale(radius, radius, radius);
    }

    constexpr double kTanHalfFov = 0.2679491924311228;
    const double centerMeters = distance * 2.0 * kTanHalfFov / std::max(1, m_appliedHeight);
    const int bucket = static_cast<int>(std::floor(std::log2(centerMeters) * 2.0));
    if(bucket != m_lineBucket)
    {
        m_lineBucket = bucket;
        m_linePixelMeters = std::pow(2.0, bucket * 0.5);
        for(auto it = m_appliedPlotRevision.begin(); it != m_appliedPlotRevision.end();)
        {
            if(dynamic_cast<CLineImpl*>(it->first) || dynamic_cast<CPolygonImpl*>(it->first)
               || dynamic_cast<CSatelliteImpl*>(it->first) || dynamic_cast<COribitImpl*>(it->first))
            {
                it = m_appliedPlotRevision.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
}

void MapRenderer::SyncGroup(vsg::Group* parent, const std::vector<ISceneNode*>& children, vsg::Node* keepFirst)
{
    if(!parent)
    {
        return;
    }
    vsg::Group::Children desired;
    if(keepFirst)
    {
        desired.push_back(vsg::ref_ptr<vsg::Node>(keepFirst));
    }
    for(auto* child : children)
    {
        if(!child)
        {
            continue;
        }
        if(auto* osg = dynamic_cast<IOsgSceneNode*>(child))
        {
            osg->Init();
            if(auto* node = osg->GetRealNode())
            {
                desired.push_back(vsg::ref_ptr<vsg::Node>(node));
            }
        }
    }
    if(parent->children != desired)
    {
        parent->children = std::move(desired);
        m_compileNeeded = true;
    }
}

bool MapRenderer::TrackCenter(ISceneNode* node, vsg::dvec3& center) const
{
    if(!node)
    {
        return false;
    }
    auto boundsOf = [](ISceneNode* target, vsg::dvec3& out) -> bool
    {
        auto* osg = dynamic_cast<IOsgSceneNode*>(target);
        if(!osg)
        {
            return false;
        }
        osg->Init();
        auto* real = osg->GetRealNode();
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
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        if(satellite->HasPosition())
        {
            const auto pos = satellite->CurrentPosition();
            center = vsg::dvec3(pos.x, pos.y, pos.z);
            return true;
        }
    }
    return false;
}

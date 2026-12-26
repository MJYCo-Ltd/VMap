#include "MapRendererInternal.h"
#include "SceneConstants.h"
#include "FlashTiming.h"
#include "RenderView.h"
#include "ModelLoader.h"
#include "SceneTraversal.h"
#include "SceneChildren.h"
#include <cstdio>

using namespace MapRendererDetail;

MapRenderer::MapRenderer(QtSceneGraph* scene):
    m_scene(scene)
{
    if(scene) m_plotChanges = scene->PlotChanges().Subscribe();
    m_view.diagnostics = qEnvironmentVariable("VMAP_TEST_CAMERA") == "1";
}

MapRenderer::~MapRenderer()
{
    m_plots.Report();
    m_models.Stop();
}

bool MapRenderer::Setup(vsg::ref_ptr<vsg::Window> window)
{
    if(!window)
    {
        return false;
    }
    m_window = std::move(window);
    m_sceneRoot = vsg::Group::create();
    m_world.Setup();
    const auto extent = m_window->extent2D();
    auto colorOnly = vsg::Switch::create();
    m_sky.Setup(*colorOnly, extent);
    m_hud.Setup(extent);
    m_sceneRoot->addChild(colorOnly);
    m_lighting.Setup(*m_sceneRoot, m_window);
    m_visibility.Setup(*m_sceneRoot, *colorOnly);

    m_camera.Setup(extent);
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
    return m_world.TakeWorldInitRequest();
}

void MapRenderer::ConfigureLightingView(vsg::ref_ptr<vsg::View> view)
{
    m_lighting.ConfigureLightingView(std::move(view));
}

void MapRenderer::PrepareLightingCompile()
{
    m_lighting.PrepareLightingCompile(*m_sceneRoot);
}

void MapRenderer::UpdateLightingView(double targetDistance, bool hdrActive)
{
    m_lighting.UpdateLightingView(m_view, m_models.Flags(), targetDistance, hdrActive);
}

void MapRenderer::SyncSkyCamera()
{
    m_sky.SyncSkyCamera();
}

float MapRenderer::cloudWindPhase() const
{
    constexpr double twoPi = (2.0 * VMapConstants::Pi);
    const double turns = m_skySnapshot.simulationMjd / 18.0;
    return static_cast<float>((turns - std::floor(turns)) * twoPi);
}

float MapRenderer::waterWavePhase() const
{
    constexpr double twoPi = (2.0 * VMapConstants::Pi);
    const double turns = m_skySnapshot.simulationMjd * (86400.0 / 120.0);
    const float phase = static_cast<float>((turns - std::floor(turns)) * twoPi);
    return phase < twoPi ? phase : 0.0f;
}

void MapRenderer::Match()
{
    RefreshRenderNodes();
    SceneTree::RenderReadScope readScope(m_topology);
    m_models.BeginFrame();
    m_frameMonotonicSeconds = FlashTiming::MonotonicSeconds();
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
        // One ephemeris sample drives the light, background, planets, labels and HDR.
        auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv());
        const CSpaceBackGroundImpl* background = nullptr;
        if(env)
        {
            m_skySnapshot = env->SnapshotSky();
            m_lighting.MatchLighting(map.nightColor, m_skySnapshot);
            const bool mapVisible = map.type != MAP_2D && m_scene->mapImpl()->IsVisible();
            m_atmosphereEnabled = mapVisible && map.atmosphere;
            auto* candidate = env->BackgroundImpl();
            if(map.type != MAP_2D && env->IsVisible() && candidate && candidate->IsVisible())
            {
                background = candidate;
            }
            m_sunVisible = mapVisible && background;
        }
        if(m_sky.Match(background, m_sunVisible, m_skySnapshot, m_models.Resources())) UpdateViewDependent(0.0);
        ISceneNode* root = m_scene->userRoot() ? static_cast<ISceneNode*>(m_scene->userRoot()) : m_scene->mapImpl();
        m_visibility.MatchFlatRegions(root);
        const bool visible = m_scene->mapImpl()->IsVisible() && (!m_scene->userRoot() || m_scene->userRoot()->IsVisible());
        auto* world = m_world.root();
        if(visible && world && !world->children.empty())
        {
            uint32_t flags = 0;
            world->children.front()->getValue(kModelFlags, flags);
            m_models.IncludeFlags(flags);
        }
        m_plots.Match(root, m_frameMonotonicSeconds, m_topology,
            m_plotChanges ? m_plotChanges->Take() : std::unordered_set<const void*>{});
        if(m_scene->userRoot())
        {
            m_visibility.MatchAlwaysOnTop(m_scene->userRoot(), false);
        }
        m_visibility.SyncAlwaysOnTopOverlay(root, *m_sceneRoot);
        if(m_scene->userRoot())
        {
            m_visibility.MatchAbilities(m_scene->userRoot(), m_frameMonotonicSeconds);
        }
    }
    else if(m_scene && m_scene->mainQtWindow() && m_scene->mainQtWindow()->mainView())
    {
        MatchView(MapBusinessState{}, m_scene->mainQtWindow()->mainView()->Snapshot());
    }
    auto* view = m_scene && m_scene->mainQtWindow() ? m_scene->mainQtWindow()->mainView() : nullptr;
    m_hud.Match(view ? view->hudImpl() : nullptr, m_models.Resources());
    m_models.EndFrame();
}

void MapRenderer::RefreshRenderNodes()
{
    m_renderNodesChanged = false;
    auto* root = m_scene ? static_cast<ISceneNode*>(m_scene->userRoot()) : nullptr;
    if(!root && m_scene) root = m_scene->mapImpl();
    if(m_topology.CanReuse(m_scene ? m_scene->StructureRevision() : 0, root)) return;
    {
        // Refresh one coherent version/child table. Resource retirement and
        // module cache invalidation happen after releasing the edge lock.
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        if(!m_topology.Refresh(m_scene ? m_scene->StructureRevision() : 0, root, SceneTree::Children)) return;
    }
    m_renderNodesChanged = true;
    std::vector<RenderNodeRegistry::Source> sources;
    sources.reserve(m_topology.Entries().size());
    for(const auto& [node, entry] : m_topology.Entries())
    {
        if(entry.internal)
        {
            auto* plot = dynamic_cast<CPlotNodeBase*>(node);
            sources.push_back({entry.internal, node, plot});
            if(plot && m_topology.ChangedParents().contains(node)) m_plots.Invalidate(plot);
        }
    }
    const auto retired = m_nodes.Synchronize(sources);
    if(qEnvironmentVariableIsSet("VMAP_TEST_TOPOLOGY"))
        std::fprintf(stderr, "Scene topology: rebuild %llu nodes %zu retired %zu\n",
            static_cast<unsigned long long>(m_topology.Rebuilds()), sources.size(), retired.size());
    if(retired.empty()) return;
    m_plots.Retire(retired);
    m_visibility.Retire(retired);
}

void MapRenderer::MatchScene()
{
    if(!m_scene || !m_sceneRoot)
    {
        return;
    }
    if(auto* root = m_scene->userRoot())
    {
        if(auto* osg = dynamic_cast<IOsgSceneNode*>(root))
        {
            auto node = vsg::ref_ptr<vsg::Node>(m_nodes.Group(osg));
            const auto& children = m_sceneRoot->children;
            const bool attached = std::find(children.begin(), children.end(), node) != children.end();
            if(!attached)
            {
                m_sceneRoot->addChild(node);
            }
        }
        if(m_renderNodesChanged)
            SyncGroup(m_nodes, m_compileNeeded, m_nodes.Group(root), SceneTree::ChildrenView(root), nullptr);
    }
}

void MapRenderer::MatchMap(const MapBusinessState& state)
{
    if(!m_scene || !m_scene->mapImpl())
    {
        return;
    }
    auto* map = m_scene->mapImpl();

    auto* mapGroup = m_nodes.Group(map);
    if(!mapGroup)
    {
        return;
    }

    auto* models = &m_models.Resources();
    m_compileNeeded |= m_world.Match(state, models, m_models.Budget());
    if(m_renderNodesChanged || m_attachedWorld.get() != m_world.draw())
    {
        SyncGroup(m_nodes, m_compileNeeded, mapGroup, SceneTree::ChildrenView(map), m_world.draw());
        m_attachedWorld = m_world.draw();
    }
    m_defaultEarthVisible = m_world.defaultEarthContent() && state.type == MAP_3D && map->IsVisible();
}

void MapRenderer::MatchView(const MapBusinessState& map, const ViewBusinessState& view)
{
    if(m_camera.MatchView(map, view, m_window.get()))
    {
        const int width = std::max(1, m_view.width), height = std::max(1, m_view.height);
        m_sky.ApplyProjection(static_cast<double>(width) / height, width, height);
    }
}

void MapRenderer::LookAt(const SceneViewPoint& point, bool map2d)
{
    m_camera.LookAt(point, map2d);
}

bool MapRenderer::TrackCenter(ISceneNode* node, vsg::dvec3& center) const
{
    return m_camera.TrackCenter(node, center);
}

bool MapRenderer::ConstrainCamera()
{
    SceneTree::RenderReadScope readScope(m_topology);
    auto* userRoot = m_scene ? m_scene->userRoot() : nullptr;
    const bool constrained = m_camera.ConstrainCamera(userRoot, m_viewer.get(), m_defaultEarthVisible, m_frameMonotonicSeconds);
    if(!m_view.camera || !m_view.camera->viewMatrix) return constrained;
    SyncSkyCamera();
    m_sky.UpdateDeepSkyVisibility(m_defaultEarthVisible && m_atmosphereEnabled, sunDirection());
    ISceneNode* root = m_scene ? m_scene->userRoot() : nullptr;
    if(m_scene && m_scene->mapImpl())
    {
        m_hud.MatchScreenLabels(root ? root : m_scene->mapImpl(), m_sky, m_skySnapshot.mjd);
    }
    return constrained;
}

void MapRenderer::UpdateViewDependent(double distance)
{
    if(!m_view.camera) return;
    distance = m_camera.UpdateViewDependent(distance);
    m_plots.UpdateViewDependent(distance);
    const auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>();
    m_sky.UpdateBillboards(lookAt.get());
}

void MapRenderer::CaptureVisualDepths()
{
    SceneTree::RenderReadScope readScope(m_topology);
    if(!m_scene) return;
    ISceneNode* root = m_scene->userRoot() ? static_cast<ISceneNode*>(m_scene->userRoot()) : m_scene->mapImpl();
    auto* depthScene = m_world.root() ? m_world.root() : m_sceneRoot.get();
    m_visibility.CaptureVisualDepths(root, m_window.get(), m_viewer.get(), depthScene);
}

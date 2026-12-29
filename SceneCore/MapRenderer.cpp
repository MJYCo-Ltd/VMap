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
    // TilesetNode::updateViews stores a RefObjectPath containing the view in
    // "vsgCsViewData", creating a strong reference cycle. Rendering and world
    // updates have stopped; remove the metadata to break that cycle.
    if(const auto& view = m_lighting.view()) view->removeObject("vsgCsViewData");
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

RenderFrameState MapRenderer::SnapshotFrame()
{
    RenderFrameState frame;
    frame.map.type = MAP_USER;
    frame.map.source = MapSource::None;
    if(m_scene && m_scene->mapImpl())
    {
        auto* map = m_scene->mapImpl();
        if(auto result = m_world.TakeWorldResult()) map->ApplyWorldResult(*result);
        map->SnapshotFrame(frame.map, frame.sky);
        frame.hasMap = true;
    }
    if(m_scene && m_scene->mainQtWindow() && m_scene->mainQtWindow()->mainView())
    {
        frame.view = m_scene->mainQtWindow()->mainView()->Snapshot();
        frame.hasView = true;
    }
    return frame;
}

void MapRenderer::Match(const RenderFrameState& frame)
{
    m_view.satellites.clear();
    RefreshRenderNodes();
    SceneTree::RenderReadScope readScope(m_topology);
    SceneTree::RenderMatchIndex::Scope matchScope(m_matchIndex);
    m_models.BeginFrame();
    m_frameMonotonicSeconds = FlashTiming::MonotonicSeconds();
    m_atmosphereEnabled = false;
    m_sunVisible = false;
    m_defaultEarthVisible = false;
    MatchScene();
    const auto& map = frame.map;
    m_view.projectTerrain = frame.hasMap ? map.projectTerrain : nullptr;
    m_skySnapshot = frame.sky;
    const CSpaceBackGroundImpl* background = nullptr;
    if(frame.hasMap)
    {
        MatchMap(map);
        auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv());
        if(env)
        {
            m_lighting.MatchLighting(map.nightColor, m_skySnapshot);
        }
    }
    if(frame.hasView) MatchView(map, frame.view);
    ISceneNode* root = m_scene ? static_cast<ISceneNode*>(m_scene->userRoot()) : nullptr;
    if(!root && m_scene) root = m_scene->mapImpl();
    const auto changes = m_plotChanges ? m_plotChanges->Take() : std::unordered_set<const void*>{};
    m_hud.InvalidateLabelHosts(changes);
    m_matchIndex.Update(m_topology, changes, [](ISceneNode* node)
    {
        using Kind = SceneTree::MatchKind;
        unsigned flags = 0;
        const auto include = [&](Kind kind) { flags |= SceneTree::RenderMatchIndex::Bit(kind); };
        if(dynamic_cast<CVisualGroupImpl*>(node)) include(Kind::Visual);
        if(dynamic_cast<CCameraGroupImpl*>(node)) include(Kind::Clip);
        if(dynamic_cast<CLabelImpl*>(node) || dynamic_cast<CSatelliteImpl*>(node)) include(Kind::Labels);
        if(auto* common = node->AsCommonSceneNode())
        {
            if(common->IsAlwasOnTop()) include(Kind::OnTop);
            if(auto* abilities = NodeAbilityStore::Of(common))
            {
                if(abilities->Flat()) include(Kind::Flat);
                if(abilities->Flash()) include(Kind::Ability);
            }
        }
        return flags;
    }, [](ISceneNode* node) -> const void*
    {
        if(auto* plot = dynamic_cast<CPlotNodeBase*>(node)) return plot;
        return node;
    });
    for(auto* node : m_dynamicMatchNodes) m_matchIndex.Invalidate(node);
    m_plots.Match(root, m_frameMonotonicSeconds, m_topology, changes);
    m_visibility.MatchFlatRegions(root);
    const bool visible = root && m_plots.LocalVisible(root) &&
        (!frame.hasMap || m_plots.LocalVisible(m_scene->mapImpl()));
    auto* world = m_world.root();
    if(visible && world && !world->children.empty())
    {
        uint32_t flags = 0;
        world->children.front()->getValue(kModelFlags, flags);
        m_models.IncludeFlags(flags);
    }
    m_defaultEarthVisible = visible && frame.hasMap && m_world.defaultEarthContent() && map.dimension == MAP_3D;
    if(frame.hasMap)
    {
        auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv());
        if(visible && map.dimension != MAP_2D && env && m_plots.LocalVisible(env))
            if(auto* candidate = env->BackgroundImpl(); candidate && m_plots.LocalVisible(candidate)) background = candidate;
        const bool mapVisible = visible && map.source != MapSource::None && map.dimension != MAP_2D;
        m_sunVisible = mapVisible && background;
        m_atmosphereEnabled = mapVisible && map.atmosphere && !m_world.projectTerrainContent();
    }
    if(m_sky.Match(background, m_sunVisible, m_skySnapshot, m_models.Resources())) UpdateViewDependent(0.0);
    if(root) m_visibility.MatchAbilities(root, m_frameMonotonicSeconds);
    if(root) m_visibility.MatchAlwaysOnTop(root, false);
    m_visibility.SyncAlwaysOnTopOverlay(root, *m_sceneRoot);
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
    m_dynamicMatchNodes.clear();
    for(const auto& [node, entry] : m_topology.Entries())
    {
        if(dynamic_cast<CSatelliteImpl*>(node) || dynamic_cast<CFlashGroupImpl*>(node))
            m_dynamicMatchNodes.push_back(node);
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
    SceneTree::RenderMatchIndex::Scope matchScope(m_matchIndex);
    auto* userRoot = m_scene ? m_scene->userRoot() : nullptr;
    const bool constrained = m_camera.ConstrainCamera(userRoot, m_viewer.get(), m_defaultEarthVisible, m_frameMonotonicSeconds);
    if(!m_view.camera || !m_view.camera->viewMatrix) return constrained;
    SyncSkyCamera();
    m_sky.UpdateDeepSkyVisibility(m_defaultEarthVisible && m_atmosphereEnabled, sunDirection());
    ISceneNode* root = m_scene ? m_scene->userRoot() : nullptr;
    if(!root && m_scene) root = m_scene->mapImpl();
    m_hud.MatchScreenLabels(root, m_sky, m_skySnapshot.mjd);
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
    SceneTree::RenderMatchIndex::Scope matchScope(m_matchIndex);
    if(!m_scene) return;
    ISceneNode* root = m_scene->userRoot() ? static_cast<ISceneNode*>(m_scene->userRoot()) : m_scene->mapImpl();
    auto* world = m_world.root();
    auto* depthScene = world && !world->children.empty() ? world : m_sceneRoot.get();
    m_visibility.CaptureVisualDepths(root, m_window.get(), m_viewer.get(), depthScene);
}

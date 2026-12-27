#ifndef VMAP_MAPRENDERER_H
#define VMAP_MAPRENDERER_H

#include "MapRenderModules.h"
#include "RenderTopology.h"
#include "PlotChanges.h"

class QtSceneGraph;
class ModelLoader;

// Private renderer facts shared with probe extraction; the loaded instance is
// the source, not a second registry of business models.
namespace MapModelState
{
inline constexpr uint32_t kModelLoaded = 1;
inline constexpr uint32_t kModelReflections = 2;
inline constexpr const char* kModelFlags = "vmapSceneModelFlags";
inline constexpr const char* kProbeVisible = "vmapProbeVisible";
}

struct RenderFrameState
{
    MapBusinessState map;
    ViewBusinessState view;
    CSpaceEnvImpl::SkySnapshot sky;
    bool hasMap{false};
    bool hasView{false};
};

class MapRenderer
{
public:
    explicit MapRenderer(QtSceneGraph* scene);
    ~MapRenderer();

    bool Setup(vsg::ref_ptr<vsg::Window> window);
    RenderFrameState SnapshotFrame();
    void Match(const RenderFrameState& frame);
    void BindViewer(vsg::ref_ptr<vsg::Viewer> viewer);
    void ConfigureLightingView(vsg::ref_ptr<vsg::View> view);
    void PrepareLightingCompile();
    void UpdateLightingView(double targetDistance = 0.0, bool hdrActive = false);
    void CaptureVisualDepths();

    vsg::ref_ptr<vsg::Camera> camera() const { return m_view.camera; }
    vsg::ref_ptr<vsg::Camera> skyCamera() const { return m_sky.camera(); }
    vsg::ref_ptr<vsg::Camera> hudCamera() const { return m_hud.camera(); }
    vsg::ref_ptr<vsg::Group> sceneRoot() const { return m_sceneRoot; }
    vsg::ref_ptr<vsg::Group> skyRoot() const { return m_sky.root(); }
    vsg::ref_ptr<vsg::Group> onTopRoot() const { return m_visibility.onTopRoot(); }
    vsg::ref_ptr<vsg::Group> hudRoot() const { return m_hud.root(); }
    vsg::ref_ptr<vsgCs::WorldNode> worldNode() const { return m_world.worldNode(); }
    vsg::dvec3 sunDirection() const { return m_lighting.sunDirection(); }
    bool atmosphereEnabled() const { return m_atmosphereEnabled; }
    bool sunVisible() const { return m_sunVisible; }
    bool defaultEarthVisible() const { return m_defaultEarthVisible; }
    float cloudWindPhase() const;
    bool realtimeSky() const { return m_skySnapshot.realtime; }
    float waterWavePhase() const;
    float reflectionWeight() const { return m_lighting.reflectionWeight(); }
    double reflectionDistance() const { return m_lighting.reflectionDistance(); }
    const vsg::Group* flatRoot() const { return m_visibility.flatRoot(); }
    const vsg::Group* defaultEarthRoot() const { return m_world.defaultEarthContent() ? m_world.root() : nullptr; }
    vsg::vec3 directLight() const { return m_lighting.directLight(); }
    vsg::vec3 ambientLight() const { return m_lighting.ambientLight(); }
    vsg::ref_ptr<vsg::Window> window() const { return m_window; }
    bool cameraTerrainAdjusted() const { return m_camera.terrainAdjusted(); }
    bool TakeCompileRequest();
    bool TakeWorldInitRequest();
    void LookAt(const SceneViewPoint& point, bool map2d);
    bool ConstrainCamera();
    void UpdateViewDependent(double distance);
    void SyncSkyCamera();
    bool TrackCenter(ISceneNode* node, vsg::dvec3& center) const;

private:
    void RefreshRenderNodes();
    void MatchScene();
    void MatchMap(const MapBusinessState& state);
    void MatchView(const MapBusinessState& map, const ViewBusinessState& view);

    RenderNodeRegistry m_nodes;
    SceneTree::RenderTopology m_topology;
    std::shared_ptr<SceneTree::PlotChanges::Inbox> m_plotChanges;
    bool m_renderNodesChanged{};
    vsg::ref_ptr<vsg::Node> m_attachedWorld;
    QtSceneGraph* m_scene{};
    vsg::ref_ptr<vsg::Window> m_window;
    vsg::ref_ptr<vsg::Viewer> m_viewer;
    vsg::ref_ptr<vsg::Group> m_sceneRoot;
    bool m_atmosphereEnabled{false};
    bool m_sunVisible{false};
    bool m_defaultEarthVisible{false};
    bool m_compileNeeded{false};
    MapRendererDetail::RenderViewport m_view;
    MapRendererDetail::LightingRenderer m_lighting;
    MapRendererDetail::WorldRenderer m_world{m_view, m_lighting};
    MapRendererDetail::SkyRenderer m_sky{m_view, m_compileNeeded};
    MapRendererDetail::HudRenderer m_hud{m_view, m_compileNeeded};

    MapRendererDetail::CameraController m_camera{m_view, m_nodes, m_world};
    MapRendererDetail::ModelRenderer m_models{m_view, m_nodes, m_lighting};
    MapRendererDetail::PlotRenderer m_plots{m_view, m_nodes, m_models, m_camera, m_compileNeeded};
    MapRendererDetail::VisibilityRenderer m_visibility{m_nodes, m_plots, m_camera, m_compileNeeded};
    double m_frameMonotonicSeconds{0.0};
    CSpaceEnvImpl::SkySnapshot m_skySnapshot;
};

#endif

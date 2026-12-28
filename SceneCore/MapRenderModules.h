#ifndef VMAP_MAP_RENDER_MODULES_H
#define VMAP_MAP_RENDER_MODULES_H

#include "BusinessState.h"
#include "SatelliteNodes.h"
#include "StarCatalog.h"
#include "SpaceEnv.h"
#include "ModelLoader.h"
#include "SceneTileset.h"
#include "VisualDepth.h"
#include "RenderNodeRegistry.h"
#include "RenderTopology.h"
#include <SceneGraph/SceneType.h>
#include <vsg/app/Camera.h>
#include <vsg/app/View.h>
#include <vsg/app/Viewer.h>
#include <vsg/app/Window.h>
#include <vsg/core/Array.h>
#include <vsg/nodes/Group.h>
#include <vsg/nodes/MatrixTransform.h>
#include <vsg/nodes/Switch.h>
#include <vsg/lighting/AmbientLight.h>
#include <vsg/lighting/DirectionalLight.h>
#include <vsg/lighting/HardShadows.h>
#include <vsgCs/WorldNode.h>
#include <cstdint>
#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <span>
#include <utility>
#include <vector>

class CViewHud;
class ISceneNode;
class CPlotNodeBase;
class ModelEnvironment;
struct TerrainSurfaceGrid;
class TiandituTiles;
class TiandituGround;
class LocalTerrainWorker;
class SceneTileset;
struct LocalTerrainResult;
struct LocalTerrainRenderState;
struct TerrainViewState;
class ProjectTerrain;

namespace MapRendererDetail
{
struct ScreenSizedNode
{
    vsg::ref_ptr<vsg::MatrixTransform> transform;
    vsg::dvec3 ecef;
    double pixels{1.0};
};

struct ScreenLabel
{
    vsg::dvec3 ecef;
    std::string text;
    SceneColor color;
    int fontSize{20};
};

// One camera and applied viewport per renderer. Modules consume this live view
// after projection changes and again after the manipulator constrains the eye.
struct RenderViewport
{
    vsg::ref_ptr<vsg::Camera> camera;
    MapType type{MAP_USER};
    int width{0};
    int height{0};
    bool diagnostics{false};
    // The immutable terrain snapshot accepted for this frame by the map owner.
    std::shared_ptr<const ProjectTerrain> projectTerrain;
    // Cleared once per frame; every satellite consumer borrows the same state.
    mutable SatelliteFrameSnapshots satellites;
    const SatelliteSnapshot& SatelliteState(const CSatelliteImpl* node) const
    {
        return satellites.State(node);
    }
    double MetersPerPixel(const vsg::dvec3& ecef) const;
    void UpdateBillboard(ScreenSizedNode& sized, const vsg::LookAt* lookAt) const;
};

class LightingRenderer
{
public:
    LightingRenderer();
    ~LightingRenderer();
    void Setup(vsg::Group& root, vsg::ref_ptr<vsg::Window> window);
    void ConfigureLightingView(vsg::ref_ptr<vsg::View> view);
    void PrepareLightingCompile(vsg::Group& root);
    void MatchLighting(const SceneColor& night, const CSpaceEnvImpl::SkySnapshot& sky);
    void UpdateLightingView(const RenderViewport& viewport, uint32_t modelFlags, double targetDistance, bool hdrActive);
    void BindModelEnvironment(vsg::Node& instance);
    const vsg::ref_ptr<vsg::View>& view() const { return m_lightingView; }
    vsg::dvec3 sunDirection() const { return -m_appliedSunDir; }
    vsg::vec3 directLight() const;
    vsg::vec3 ambientLight() const;
    float reflectionWeight() const { return m_reflectionWeight; }
    double reflectionDistance() const { return m_reflectionDistance; }

private:
    vsg::ref_ptr<vsg::Window> m_window;
    vsg::ref_ptr<vsg::AmbientLight> m_ambient;
    vsg::ref_ptr<vsg::DirectionalLight> m_sunLight;
    vsg::ref_ptr<vsg::DirectionalLight> m_skyFill;
    vsg::ref_ptr<vsg::DirectionalLight> m_groundFill;
    vsg::ref_ptr<vsg::Switch> m_fillDraw;
    vsg::ref_ptr<vsg::View> m_lightingView;
    vsg::ref_ptr<vsg::HardShadows> m_sunShadows;
    float m_reflectionWeight{0.0f};
    double m_reflectionDistance{0.0};
    bool m_reflectionsLogged{false};
    bool m_shadowSupported{false};
    bool m_shadowActive{false};
    SceneColor m_lightNightColor{0.18f, 0.18f, 0.22f, 1.0f};
    std::unique_ptr<ModelEnvironment> m_modelEnvironment;
    vsg::dvec3 m_appliedSunDir{-1.0, 0.0, 0.0};
};

class WorldRenderer
{
public:
    WorldRenderer(const RenderViewport& viewport, LightingRenderer& lighting)
        : m_view(viewport), m_lighting(lighting) {}
    void Setup();
    bool Match(const MapBusinessState& state, ModelLoader* models, unsigned& modelBudget);
    std::optional<MapWorldResult> TakeWorldResult() { return std::exchange(m_worldResult, {}); }
    void UpdateLocalTerrain(vsg::Viewer* viewer, bool defaultEarthVisible, double frameSeconds);
    double GroundHeightAt(double longitude, double latitude) const;
    bool TakeWorldInitRequest();
    bool defaultEarthContent() const { return m_defaultEarthContent; }
    bool projectTerrainContent() const { return bool(m_projectTerrain); }
    vsg::Group* root() const { return m_worldGroup.get(); }
    vsg::Switch* draw() const { return m_worldDraw.get(); }
    vsg::ref_ptr<vsgCs::WorldNode> worldNode() const { return m_worldNode; }

private:
    void RebuildWorld(const MapBusinessState& state, bool imagery, unsigned& modelBudget);
    void PrepareWorld(const MapWorldRequest& request, ModelLoader& models, unsigned& modelBudget);
    void DiscardCandidate();
    struct TerrainFrame;
    void ReceiveTerrainResult(bool presented, uint64_t frameCount, double longitude, double latitude, double height);
    bool SubmitTerrainFrame(vsg::Viewer* viewer, uint64_t frameCount);
    void ApplyTerrainResult(TerrainFrame& context);
    void SetLocalTerrainActive(bool active);
    vsg::ref_ptr<vsg::Node> BuildDefaultWorld(const std::string& imageryDir, bool imagery);
    vsg::ref_ptr<vsg::Node> BuildUserWorld(const std::string& path, unsigned& modelBudget);

    const RenderViewport& m_view;
    LightingRenderer& m_lighting;
    vsg::ref_ptr<vsgCs::WorldNode> m_worldNode;
    std::uint64_t m_appliedWorldRevision{0};
    bool m_worldReady{false};
    bool m_appliedImagery{true};
    bool m_worldInitNeeded{false};
    bool m_defaultEarthContent{false};
    std::shared_ptr<const ProjectTerrain> m_projectTerrain;
    vsg::ref_ptr<vsg::Group> m_worldGroup;
    vsg::ref_ptr<vsg::Switch> m_worldDraw;
    vsg::ref_ptr<vsg::Switch> m_terrainSwitch;
    std::shared_ptr<TerrainSurfaceGrid> m_terrainSurface;
    std::shared_ptr<TiandituTiles> m_tiandituTiles;
    std::shared_ptr<TiandituGround> m_tiandituGround;
    std::shared_ptr<TiandituGround> m_appliedTiandituGround;
    std::shared_ptr<LocalTerrainWorker> m_localTerrainWorker;
    std::shared_ptr<LocalTerrainRenderState> m_localTerrainRender;
    std::shared_ptr<TerrainViewState> m_terrainView;
    std::shared_ptr<const LocalTerrainResult> m_localTerrainApplied;
    std::shared_ptr<TiandituGround> m_localTerrainRequestedNative;
    uint64_t m_localTerrainGeneration{};
    int m_imageLod{}, m_heightLod{};
    bool m_groundClearanceAnchor{};
    double m_groundAnchorLon{}, m_groundAnchorLat{};
    std::unordered_map<int,std::pair<int,int>> m_localTerrainAnchors;
    int m_localTerrainPrefetch{-1};
    bool m_tiandituEnabled{false};
    bool m_backgroundTerrainThrottled{false};
    double m_backgroundTerrainSse{16.0};
    std::vector<double> m_backgroundOverlaySse;
    bool m_localTerrainActive{false};
    bool m_globalTerrainSurface{false};
    std::string m_defaultImageryDir;
    int m_terrainTileX{0};
    int m_terrainTileY{0};
    bool m_terrainAttempted{false};
    bool m_fallbackWorld{false};
    ModelLoader::Ticket m_fallbackImageTicket;
    ModelLoader::Status m_fallbackImageStatus{ModelLoader::Status::Queued};
    ModelLoader::Ticket m_userModelTicket;
    vsg::ref_ptr<vsg::Node> m_userModelInstance;
    std::uint64_t m_candidateRevision{};
    std::uint64_t m_completedRequestRevision{};
    vsg::ref_ptr<vsg::Node> m_candidate;
    vsg::ref_ptr<SceneTileset> m_candidateTileset;
    std::shared_ptr<std::atomic_bool> m_candidateTileFailed;
    std::chrono::steady_clock::time_point m_candidateStarted;
    std::optional<MapWorldResult> m_worldResult;
};

class SkyRenderer
{
public:
    SkyRenderer(const RenderViewport& viewport, bool& compileNeeded)
        : m_view(viewport), m_compileNeeded(compileNeeded) {}
    void Setup(vsg::Switch& colorOnly, VkExtent2D extent);
    void ApplyProjection(double aspect, int width, int height);
    void SyncSkyCamera();
    bool Match(const CSpaceBackGroundImpl* background, bool skyVisible, const CSpaceEnvImpl::SkySnapshot& sky, ModelLoader& resources);
    void UpdateDeepSkyVisibility(bool atmosphericEarth, const vsg::dvec3& sunDirection);
    void CollectStarLabels(std::vector<ScreenLabel>& labels, double mjd) const;
    void UpdateBillboards(const vsg::LookAt* lookAt);
    vsg::ref_ptr<vsg::Camera> camera() const { return m_skyCamera; }
    vsg::ref_ptr<vsg::Group> root() const { return m_skyRoot; }

private:
    void MatchSky(const CSpaceBackGroundImpl* background, double mjd);
    bool MatchPlanets(bool visible, const CSpaceEnvImpl::SkySnapshot& sky);
    void RebuildSky(int maxMagnitude, bool milkyway, bool constellationLines, bool starNames, bool boundaries, double mjd);
    void CacheDeepSkyColors(vsg::Node& node, bool planets);

    const RenderViewport& m_view;
    bool& m_compileNeeded;
    vsg::ref_ptr<vsg::Camera> m_skyCamera;
    vsg::ref_ptr<vsg::MatrixTransform> m_skyTransform;
    Math::CMatrix m_backgroundMatrix;
    std::vector<ScreenSizedNode> m_planetStars;
    vsg::ref_ptr<vsg::Group> m_skyRoot;
    vsg::ref_ptr<vsg::Group> m_planetRoot;
    vsg::ref_ptr<vsg::Switch> m_deepSkyDraw;
    vsg::ref_ptr<vsg::Switch> m_deepPlanetDraw;
    struct DeepSkyColors
    {
        vsg::ref_ptr<vsg::vec4Array> data;
        std::vector<vsg::vec4> original;
    };
    std::vector<DeepSkyColors> m_deepSkyColors;
    std::vector<DeepSkyColors> m_deepPlanetColors;
    float m_deepSkyVisibility{1.0f};
    float m_appliedSkyFade{-1.0f};
    float m_appliedPlanetFade{-1.0f};
    ModelLoader::Images m_skyImages;
    ModelLoader::Images m_planetImages;
    bool m_skyImagesDirty{false};
    bool m_planetImagesDirty{false};
    StarCatalog m_starCatalog;
    int m_appliedSkyMagnitude{-1};
    bool m_appliedSkyMilkyway{false};
    bool m_appliedSkyConstellation{false};
    bool m_appliedSkyNames{false};
    bool m_appliedSkyBoundaries{false};
    bool m_appliedSkyVisible{false};
    double m_appliedSkyMjd{-1.0};
    int m_appliedSkyHeight{0};
    double m_appliedPlanetMjd{-1.0};
    int m_appliedPlanetLod{-1};
};

class HudRenderer
{
public:
    HudRenderer(const RenderViewport& viewport, bool& compileNeeded);
    ~HudRenderer();
    void Setup(VkExtent2D extent);
    void Match(CViewHud* hud, ModelLoader& resources);
    void InvalidateLabelHosts(const std::unordered_set<const void*>& changes);
    void MatchScreenLabels(ISceneNode* root, const SkyRenderer& sky, double mjd);
    vsg::ref_ptr<vsg::Camera> camera() const { return m_hudCamera; }
    vsg::ref_ptr<vsg::Group> root() const { return m_hudRoot; }

private:
    void MatchHud(CViewHud* hud);
    void RebuildHud(CViewHud* hud, int width, int height);
    void ApplyHudProjection(int width, int height);
    bool ProjectEcefToHud(const vsg::dvec3& ecef, float& hudX, float& hudY) const;
    void CollectScreenLabels(ISceneNode* node, std::vector<ScreenLabel>& labels);

    const RenderViewport& m_view;
    bool& m_compileNeeded;
    std::unordered_map<CPlotNodeBase*, std::uint64_t> m_appliedHudChildren;
    vsg::ref_ptr<vsg::Camera> m_hudCamera;
    vsg::ref_ptr<vsg::Group> m_hudRoot;
    vsg::ref_ptr<vsg::Group> m_labelRoot;
    std::uint64_t m_appliedHudRevision{0};
    int m_appliedHudWidth{0};
    int m_appliedHudHeight{0};
    class TextCache;
    std::unique_ptr<TextCache> m_textCache;
    ModelLoader::Images m_images;
    bool m_hudTextDirty{false};
    bool m_labelTextDirty{false};
    struct LabelPlacement
    {
        vsg::ref_ptr<vsg::MatrixTransform> transform;
        float x{};
        float y{};
        bool visible{false};
    };
    std::vector<ScreenLabel> m_appliedScreenLabels;
    std::vector<LabelPlacement> m_labelPlacements;
    vsg::dmat4 m_labelView;
    vsg::dmat4 m_labelProjection;
    vsg::dmat4 m_labelClip;
    vsg::dvec3 m_labelEye;
    int m_labelWidth{};
    int m_labelHeight{};
    bool m_labelCameraValid{false};
    bool m_labelLookAt{false};
    bool m_labelProjectionApplied{false};
    std::vector<ScreenLabel> m_labelCandidates;
    std::uint64_t m_labelCandidatesRevision{};
    std::uint64_t m_appliedLabelCandidatesRevision{};
    std::size_t m_appliedLabelCandidateCount{};
    bool m_labelCandidatesReady{};
    std::unordered_map<const void*, std::weak_ptr<void>> m_labelHosts;
    std::uint64_t m_labelHostLifetimeRevision{};
};

// Per-renderer modules share the registry and viewport, never the coordinator.
// Registry retirement is delivered before any module dereferences cached keys.
class ModelRenderer
{
public:
    ModelRenderer(const RenderViewport& viewport, RenderNodeRegistry& nodes, LightingRenderer& lighting)
        : m_view(viewport), m_nodes(nodes), m_lighting(lighting) {}
    ~ModelRenderer();
    ModelLoader& Resources();
    void BeginFrame();
    void EndFrame();
    void Stop();
    bool ModelChanged(CPlotNodeBase* node, bool& resourcePolling);
    std::unordered_set<const void*> TakeChanges();
    void Retire(const std::unordered_set<const void*>& retired);
    vsg::ref_ptr<vsg::Node> ModelInstance(CPlotNodeBase* node);
    QImage Image(CPlotNodeBase* node) const;
    unsigned& Budget() { return m_modelBudget; }
    void IncludeFlags(uint32_t flags) { m_sceneModelFlags |= flags; }
    uint32_t Flags() const { return m_sceneModelFlags; }

private:
    const RenderViewport& m_view;
    RenderNodeRegistry& m_nodes;
    LightingRenderer& m_lighting;
    std::unique_ptr<ModelLoader> m_modelLoader;
    unsigned m_modelBudget{4};
    uint32_t m_sceneModelFlags{0};
    std::unordered_map<const void*, vsg::ref_ptr<vsg::Object>> m_bindings;
    std::unordered_set<const void*> m_resourceChanges;
    std::unordered_set<const void*> m_instancePending;
};

class CameraController
{
public:
    CameraController(RenderViewport& viewport, RenderNodeRegistry& nodes, WorldRenderer& world)
        : m_view(viewport), m_nodes(nodes), m_world(world) {}
    void Setup(VkExtent2D extent);
    bool MatchView(const MapBusinessState& map, const ViewBusinessState& view, vsg::Window* window);
    void LookAt(const SceneViewPoint& point, bool map2d);
    bool ConstrainCamera(ISceneNode* root, vsg::Viewer* viewer, bool defaultEarthVisible, double frameSeconds);
    double UpdateViewDependent(double distance);
    bool TrackCenter(ISceneNode* node, vsg::dvec3& center) const;
    bool terrainAdjusted() const { return m_cameraTerrainAdjusted; }

private:
    void ApplyProjection(bool map2d, int width, int height);
    void MatchCameraClip(ISceneNode* node, double& nearest, double& farthest);
    RenderViewport& m_view;
    RenderNodeRegistry& m_nodes;
    WorldRenderer& m_world;
    bool m_groundNearActive{false};
    bool m_cameraTerrainAdjusted{false};
    vsg::dvec3 m_lastCameraEye{0.0, -20000000.0, 0.0};
    vsg::dvec3 m_lastCameraCenter{0.0, 0.0, 0.0};
    vsg::dvec3 m_lastCameraUp{0.0, 0.0, 1.0};
    std::uint64_t m_appliedHomeRevision{0};
    std::uint64_t m_appliedMapRevision{0};
    bool m_homeApplied{false};
};

class PlotRenderer
{
public:
    PlotRenderer(const RenderViewport& viewport, RenderNodeRegistry& nodes, ModelRenderer& models,
                 const CameraController& camera, bool& compileNeeded)
        : m_view(viewport), m_nodes(nodes), m_models(models), m_camera(camera), m_compileNeeded(compileNeeded) {}
    void Match(ISceneNode* root, double frameSeconds, const SceneTree::RenderTopology& topology,
               std::unordered_set<const void*> changes);
    void Report() const;
    const auto& LocalVisibility() const { return m_localVisibility; }
    bool LocalVisible(ISceneNode* node) const
    {
        const auto found = m_localVisibility.find(node);
        return found != m_localVisibility.end() && found->second;
    }
    void RestorePlot(IOsgSceneNode* node);
    void UpdateViewDependent(double distance);
    void Retire(const std::unordered_set<const void*>& retired);
    void Invalidate(CPlotNodeBase* node)
    {
        m_appliedPlotRevision.erase(node);
        m_invalidated.insert(node);
    }

private:
    void MatchPlotNode(ISceneNode* node, bool ancestorsVisible = true);
    void MatchChildren(ISceneNode* node, bool visible);
    void RebuildPlot(CPlotNodeBase* node);
    void SetModelFlags(const void* node, uint32_t flags);
    const RenderViewport& m_view;
    RenderNodeRegistry& m_nodes;
    ModelRenderer& m_models;
    const CameraController& m_camera;
    bool& m_compileNeeded;
    std::unordered_map<CPlotNodeBase*, ScreenSizedNode> m_screenSized;
    vsg::dmat4 m_screenView, m_screenProjection;
    vsg::dvec3 m_screenEye, m_screenUp;
    int m_screenWidth{}, m_screenHeight{};
    bool m_screenViewValid{}, m_screenLookAt{}, m_screenOrthographic{};
    std::unordered_map<CPlotNodeBase*, std::uint64_t> m_appliedPlotRevision;
    std::shared_ptr<const ProjectTerrain> m_appliedProjectTerrain;
    std::unordered_map<ISceneNode*, int> m_appliedGroupState;
    SceneTree::PlotMatchPlan m_matchPlan;
    std::unordered_map<const void*, ISceneNode*> m_plotNodes;
    std::unordered_set<ISceneNode*> m_polled;
    std::unordered_set<const void*> m_invalidated;
    std::unordered_map<const void*, uint32_t> m_modelFlags;
    std::array<unsigned, 32> m_modelFlagCounts{};
    std::unordered_map<ISceneNode*, bool> m_localVisibility;
    std::uint64_t m_topologyRebuild{}, m_matchedNodes{}, m_revisionReads{}, m_modelPolls{}, m_frames{}, m_prunedNodes{};
    bool m_structureChanged{};
    double m_frameMonotonicSeconds{0.0};
    double m_linePixelMeters{4000.0};
    int m_lineBucket{0};
};

class VisibilityRenderer
{
public:
    VisibilityRenderer(RenderNodeRegistry& nodes, PlotRenderer& plots, const CameraController& camera, bool& compileNeeded)
        : m_nodes(nodes), m_plots(plots), m_camera(camera), m_compileNeeded(compileNeeded) {}
    void Setup(vsg::Group& sceneRoot, vsg::Switch& colorOnly);
    void MatchFlatRegions(ISceneNode* root);
    void MatchAlwaysOnTop(ISceneNode* node, bool inherited);
    void SyncAlwaysOnTopOverlay(ISceneNode* root, vsg::Group& sceneRoot);
    void MatchAbilities(ISceneNode* root, double frameSeconds);
    void CaptureVisualDepths(ISceneNode* root, vsg::Window* window, vsg::Viewer* viewer, vsg::Node* depthScene);
    void Retire(const std::unordered_set<const void*>& retired);
    vsg::ref_ptr<vsg::Group> onTopRoot() const { return m_onTopRoot; }
    const vsg::Group* flatRoot() const { return m_flatRoot.get(); }

private:
    void MatchNodeAbilities(ISceneNode* node);
    void MatchVisualGroups(ISceneNode* node);
    bool EnsureVisualDepth(vsg::Window* window, vsg::Viewer* viewer, vsg::Node* scene);
    RenderNodeRegistry& m_nodes;
    PlotRenderer& m_plots;
    const CameraController& m_camera;
    bool& m_compileNeeded;
    vsg::ref_ptr<vsg::Group> m_flatRoot;
    vsg::ref_ptr<vsg::Group> m_onTopRoot;
    std::unordered_map<ISceneNode*, int> m_appliedFlashPhase;
    double m_frameMonotonicSeconds{0.0};
    std::unordered_map<ISceneNode*, double> m_flashStartTime;
    std::unordered_map<ISceneNode*, int> m_appliedVisualTint;
    VisualDepthPass m_visualDepth;
    enum class VisualDepthInitialization { Pending, Prepared, Failed };
    VisualDepthInitialization m_visualDepthInitialization{VisualDepthInitialization::Pending};
    std::unordered_map<ISceneNode*, std::vector<float>> m_visualDepthMaps;
    std::string m_appliedFlatSignature;
    std::uint64_t m_flatRevision{}, m_onTopRevision{};
    bool m_flatReady{}, m_onTopReady{};
    std::unordered_set<ISceneNode*> m_onTopNodes;
};
}

#endif

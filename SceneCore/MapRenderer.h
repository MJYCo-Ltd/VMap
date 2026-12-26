#ifndef VMAP_MAPRENDERER_H
#define VMAP_MAPRENDERER_H

#include "BusinessState.h"
#include "StarCatalog.h"
#include "SpaceEnv.h"
#include "VisualDepth.h"
#include <SceneGraph/SceneType.h>
#include <vsg/app/Camera.h>
#include <vsg/app/View.h>
#include <vsg/app/Viewer.h>
#include <vsg/app/Window.h>
#include <vsg/core/Array.h>
#include <vsg/nodes/Group.h>
#include <vsg/nodes/MatrixTransform.h>
#include <vsg/nodes/Switch.h>
#include <vsg/lighting/HardShadows.h>
#include <vsgCs/WorldNode.h>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

class QtSceneGraph;
class ISceneNode;
class CPlotNodeBase;
class ModelEnvironment;
struct TerrainSurfaceGrid;
class TiandituTiles;
class TiandituGround;
class LocalTerrainWorker;
struct LocalTerrainResult;
struct LocalTerrainRenderState;
struct TerrainViewState;

// Private renderer facts shared with probe extraction; the loaded instance is
// the source, not a second registry of business models.
namespace MapModelState
{
inline constexpr uint32_t kModelLoaded = 1;
inline constexpr uint32_t kModelReflections = 2;
inline constexpr const char* kModelFlags = "vmapSceneModelFlags";
inline constexpr const char* kProbeVisible = "vmapProbeVisible";
}

class MapRenderer
{
public:
    explicit MapRenderer(QtSceneGraph* scene);
    ~MapRenderer();

    bool Setup(vsg::ref_ptr<vsg::Window> window);
    void Match();
    void BindViewer(vsg::ref_ptr<vsg::Viewer> viewer);
    void ConfigureLightingView(vsg::ref_ptr<vsg::View> view);
    void PrepareLightingCompile();
    void UpdateLightingView(double targetDistance = 0.0, bool hdrActive = false);
    void CaptureVisualDepths();

    vsg::ref_ptr<vsg::Camera> camera() const { return m_camera; }
    vsg::ref_ptr<vsg::Camera> skyCamera() const { return m_skyCamera; }
    vsg::ref_ptr<vsg::Camera> hudCamera() const { return m_hudCamera; }
    vsg::ref_ptr<vsg::Group> sceneRoot() const { return m_sceneRoot; }
    vsg::ref_ptr<vsg::Group> skyRoot() const { return m_skyRoot; }
    vsg::ref_ptr<vsg::Group> onTopRoot() const { return m_onTopRoot; }
    vsg::ref_ptr<vsg::Group> hudRoot() const { return m_hudRoot; }
    vsg::ref_ptr<vsgCs::WorldNode> worldNode() const { return m_worldNode; }
    vsg::dvec3 sunDirection() const { return -m_appliedSunDir; }
    bool atmosphereEnabled() const { return m_atmosphereEnabled; }
    bool sunVisible() const { return m_sunVisible; }
    bool defaultEarthVisible() const { return m_defaultEarthVisible; }
    float cloudWindPhase() const;
    bool realtimeSky() const { return m_skySnapshot.realtime; }
    float waterWavePhase() const;
    float reflectionWeight() const { return m_reflectionWeight; }
    double reflectionDistance() const { return m_reflectionDistance; }
    bool TakeCompileRequest();
    bool TakeWorldInitRequest();
    void LookAt(const SceneViewPoint& point, bool map2d);
    bool ConstrainCamera();
    void UpdateViewDependent(double distance);
    void SyncSkyCamera();
    bool TrackCenter(ISceneNode* node, vsg::dvec3& center) const;

private:
    friend class ProbeScene;
    friend class QtRender;
    bool EnsureVisualDepth();
    void BindModelEnvironment(vsg::Node& instance);
    void MatchScene();
    void MatchMap(const MapBusinessState& state);
    void MatchPlots();
    void MatchPlotNode(ISceneNode* node, bool ancestorsVisible = true);
    void MatchNodeAbilities(ISceneNode* node);
    void MatchVisualGroups(ISceneNode* node);
    void MatchCameraClip(ISceneNode* node, double& nearest, double& farthest);
    void MatchAlwaysOnTop(ISceneNode* node, bool inherited);
    void ApplyAlwaysOnTop(vsg::Node* node, bool onTop);
    void SyncAlwaysOnTopOverlay();
    void CollectAlwaysOnTop(ISceneNode* node, bool inherited);
    void RebuildPlot(CPlotNodeBase* node);
    void MatchHud();
    void MatchScreenLabels();
    void MatchSky(const MapBusinessState& map);
    void RebuildSky(int maxMagnitude, bool milkyway, bool constellationLines, bool starNames, bool boundaries, double mjd);
    void MatchPlanets(const MapBusinessState& map);
    void UpdateDeepSkyVisibility();
    void CacheDeepSkyColors(vsg::Node& node, bool planets);
    void MatchLighting(const MapBusinessState& map);
    void MatchFlatRegions();
    void RebuildHud(int width, int height);
    void ApplyHudProjection(int width, int height);
    bool ProjectEcefToHud(const vsg::dvec3& ecef, float& hudX, float& hudY) const;
    struct ScreenLabel
    {
        vsg::dvec3 ecef;
        std::string text;
        SceneColor color;
        int fontSize{20};
    };
    void CollectScreenLabels(ISceneNode* node, std::vector<ScreenLabel>& labels) const;
    void MatchView(const MapBusinessState& map, const ViewBusinessState& view);
    void RebuildWorld(const MapBusinessState& state, bool imagery);
    void UpdateLocalTerrain();
    void SetLocalTerrainActive(bool active);
    double GroundHeightAt(double longitude, double latitude) const;
    void ApplyProjection(bool map2d, int width, int height);
    double MetersPerPixel(const vsg::dvec3& ecef) const;
    void SyncGroup(vsg::Group* parent, const std::vector<ISceneNode*>& children, vsg::Node* keepFirst);
    vsg::ref_ptr<vsg::Node> BuildDefaultWorld(const std::string& imageryDir, bool imagery);
    vsg::ref_ptr<vsg::Node> BuildUserWorld(const std::string& path);

    QtSceneGraph* m_scene{};
    vsg::ref_ptr<vsg::Window> m_window;
    vsg::ref_ptr<vsg::Viewer> m_viewer;
    vsg::ref_ptr<vsg::Group> m_sceneRoot;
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
    vsg::ref_ptr<vsg::Group> m_hudRoot;
    vsg::ref_ptr<vsg::Group> m_labelRoot;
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
    vsg::ref_ptr<vsg::Group> m_flatRoot;
    vsg::ref_ptr<vsg::Group> m_onTopRoot;
    vsg::ref_ptr<vsg::AmbientLight> m_ambient;
    vsg::ref_ptr<vsg::DirectionalLight> m_sunLight;
    vsg::ref_ptr<vsg::DirectionalLight> m_skyFill;
    vsg::ref_ptr<vsg::DirectionalLight> m_groundFill;
    vsg::ref_ptr<vsg::Switch> m_fillDraw;
    vsg::ref_ptr<vsg::View> m_lightingView;
    vsg::ref_ptr<vsg::HardShadows> m_sunShadows;
    uint32_t m_sceneModelFlags{0};
    float m_reflectionWeight{0.0f};
    double m_reflectionDistance{0.0};
    bool m_reflectionsLogged{false};
    bool m_shadowSupported{false};
    bool m_shadowActive{false};
    SceneColor m_lightNightColor{0.18f, 0.18f, 0.22f, 1.0f};
    std::unique_ptr<ModelEnvironment> m_modelEnvironment;
    vsg::ref_ptr<vsg::MatrixTransform> m_skyTransform;
    vsg::ref_ptr<vsg::Camera> m_camera;
    vsg::ref_ptr<vsg::Camera> m_skyCamera;
    vsg::ref_ptr<vsg::Camera> m_hudCamera;
    bool m_groundNearActive{false};
    bool m_cameraTerrainAdjusted{false};
    const bool m_testCamera;
    vsg::dvec3 m_lastCameraEye{0.0, -20000000.0, 0.0};
    vsg::dvec3 m_lastCameraCenter{0.0, 0.0, 0.0};
    vsg::dvec3 m_lastCameraUp{0.0, 0.0, 1.0};
    vsg::ref_ptr<vsgCs::WorldNode> m_worldNode;
    std::uint64_t m_appliedWorldRevision{0};
    std::uint64_t m_appliedHomeRevision{0};
    MapType m_appliedType{MAP_USER};
    int m_appliedWidth{0};
    int m_appliedHeight{0};
    bool m_worldReady{false};
    bool m_appliedImagery{true};
    bool m_atmosphereEnabled{false};
    bool m_sunVisible{false};
    bool m_defaultEarthContent{false};
    bool m_defaultEarthVisible{false};
    struct ScreenSizedNode
    {
        vsg::ref_ptr<vsg::MatrixTransform> transform;
        vsg::dvec3 ecef;
        double pixels{1.0};
    };
    std::unordered_map<CPlotNodeBase*, ScreenSizedNode> m_screenSized;
    std::vector<ScreenSizedNode> m_planetStars;
    double m_linePixelMeters{4000.0};
    int m_lineBucket{0};
    bool m_compileNeeded{false};
    bool m_worldInitNeeded{false};
    std::unordered_map<CPlotNodeBase*, std::uint64_t> m_appliedPlotRevision;
    std::unordered_map<ISceneNode*, int> m_appliedGroupState;
    std::unordered_map<ISceneNode*, int> m_appliedFlashPhase;
    double m_frameMonotonicSeconds{0.0};
    std::unordered_map<ISceneNode*, double> m_flashStartTime;
    std::unordered_map<ISceneNode*, int> m_appliedVisualTint;
    VisualDepthPass m_visualDepth;
    enum class VisualDepthInitialization { Pending, Prepared, Failed };
    VisualDepthInitialization m_visualDepthInitialization{VisualDepthInitialization::Pending};
    std::unordered_map<ISceneNode*, std::vector<float>> m_visualDepthMaps;
    std::uint64_t m_appliedHudRevision{0};
    int m_appliedHudWidth{0};
    int m_appliedHudHeight{0};
    class TextCache;
    std::unique_ptr<TextCache> m_textCache;
    bool m_hudTextDirty{false};
    bool m_labelTextDirty{false};
    std::string m_labelSignature;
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
    vsg::dvec3 m_appliedSunDir{-1.0, 0.0, 0.0};
    CSpaceEnvImpl::SkySnapshot m_skySnapshot;
    std::string m_appliedFlatSignature;
};

#endif

#ifndef VMAP_MAPRENDERER_H
#define VMAP_MAPRENDERER_H

#include "BusinessState.h"
#include "StarCatalog.h"
#include "VisualDepth.h"
#include <SceneGraph/SceneType.h>
#include <vsg/app/Camera.h>
#include <vsg/app/Viewer.h>
#include <vsg/app/Window.h>
#include <vsg/nodes/Group.h>
#include <vsg/nodes/MatrixTransform.h>
#include <vsg/text/Font.h>
#include <vsgCs/WorldNode.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

class QtSceneGraph;
class ISceneNode;
class CPlotNodeBase;

class MapRenderer
{
public:
    explicit MapRenderer(QtSceneGraph* scene);

    bool Setup(vsg::ref_ptr<vsg::Window> window);
    void Match();
    void BindViewer(vsg::ref_ptr<vsg::Viewer> viewer);
    bool SetupVisualDepth();
    bool CompileVisualDepth();
    void CaptureVisualDepths();

    vsg::ref_ptr<vsg::Camera> camera() const { return m_camera; }
    vsg::ref_ptr<vsg::Camera> skyCamera() const { return m_skyCamera; }
    vsg::ref_ptr<vsg::Camera> hudCamera() const { return m_hudCamera; }
    vsg::ref_ptr<vsg::Group> sceneRoot() const { return m_sceneRoot; }
    vsg::ref_ptr<vsg::Group> skyRoot() const { return m_skyRoot; }
    vsg::ref_ptr<vsg::Group> onTopRoot() const { return m_onTopRoot; }
    vsg::ref_ptr<vsg::Group> hudRoot() const { return m_hudRoot; }
    vsg::ref_ptr<vsgCs::WorldNode> worldNode() const { return m_worldNode; }
    bool TakeCompileRequest();
    bool TakeWorldInitRequest();
    void LookAt(const SceneViewPoint& point, bool map2d);
    void UpdateViewDependent(double distance);
    void SyncSkyCamera();
    bool TrackCenter(ISceneNode* node, vsg::dvec3& center) const;

private:
    void MatchScene();
    void MatchMap(const MapBusinessState& state);
    void MatchPlots();
    void MatchPlotNode(ISceneNode* node);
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
    void MatchLighting(const MapBusinessState& map);
    void MatchFlatRegions();
    void MatchAtmosphereShading();
    bool ProjectSkyToHud(const vsg::dvec3& ecefDir, float& hudX, float& hudY) const;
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
    void MatchAtmosphere(bool visible);
    void ApplyProjection(bool map2d, int width, int height);
    double MetersPerPixel(const vsg::dvec3& ecef) const;
    void SyncGroup(vsg::Group* parent, const std::vector<ISceneNode*>& children, vsg::Node* keepFirst);
    vsg::ref_ptr<vsg::Node> BuildDefaultWorld(const std::string& imageryDir, bool imagery);
    vsg::ref_ptr<vsg::Node> BuildUserWorld(const std::string& path);
    std::string ResolveImageryTemplate() const;

    QtSceneGraph* m_scene{};
    vsg::ref_ptr<vsg::Window> m_window;
    vsg::ref_ptr<vsg::Viewer> m_viewer;
    vsg::ref_ptr<vsg::Group> m_sceneRoot;
    vsg::ref_ptr<vsg::Group> m_worldGroup;
    vsg::ref_ptr<vsg::Group> m_hudRoot;
    vsg::ref_ptr<vsg::Group> m_labelRoot;
    vsg::ref_ptr<vsg::Group> m_skyRoot;
    vsg::ref_ptr<vsg::Group> m_planetRoot;
    vsg::ref_ptr<vsg::Group> m_flatRoot;
    vsg::ref_ptr<vsg::Group> m_onTopRoot;
    vsg::ref_ptr<vsg::AmbientLight> m_ambient;
    vsg::ref_ptr<vsg::DirectionalLight> m_sunLight;
    vsg::ref_ptr<vsg::MatrixTransform> m_skyTransform;
    vsg::ref_ptr<vsg::Camera> m_camera;
    vsg::ref_ptr<vsg::Camera> m_skyCamera;
    vsg::ref_ptr<vsg::Camera> m_hudCamera;
    vsg::ref_ptr<vsgCs::WorldNode> m_worldNode;
    std::uint64_t m_appliedWorldRevision{0};
    std::uint64_t m_appliedHomeRevision{0};
    MapType m_appliedType{MAP_USER};
    int m_appliedWidth{0};
    int m_appliedHeight{0};
    bool m_worldReady{false};
    bool m_appliedImagery{true};
    bool m_appliedAtmosphere{false};
    vsg::ref_ptr<vsg::Node> m_atmosphere;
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
    std::unordered_map<ISceneNode*, float> m_flashStartTime;
    std::unordered_map<ISceneNode*, int> m_appliedVisualTint;
    VisualDepthPass m_visualDepth;
    std::unordered_map<ISceneNode*, std::vector<float>> m_visualDepthMaps;
    ISceneNode* m_visualDepthGroup{};
    std::uint64_t m_appliedHudRevision{0};
    int m_appliedHudWidth{0};
    int m_appliedHudHeight{0};
    vsg::ref_ptr<vsg::Font> m_font;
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
    std::uint64_t m_appliedPlanetRevision{0};
    double m_appliedPlanetMjd{-1.0};
    int m_appliedPlanetLod{-1};
    SceneColor m_appliedNightColor{0.18f, 0.18f, 0.22f, 1.0f};
    vsg::dvec3 m_appliedSunDir{-0.4, -0.3, -0.8};
    std::string m_appliedFlatSignature;
    vsg::ref_ptr<vsg::vec4Array> m_atmosphereColors;
    vsg::ref_ptr<vsg::vec3Array> m_atmosphereVertices;
};

#endif

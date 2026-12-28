#ifndef VMAP_BUSINESS_STATE_H
#define VMAP_BUSINESS_STATE_H

#include <Plot/Map/MapType.h>
#include <SceneGraph/SceneType.h>
#include <SceneGraph/ViewType.h>
#include <cstdint>
#include <optional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class ISceneNode;
class ProjectTerrain;

struct MapLayerState
{
    std::string name;
    bool visible{true};
};

enum class MapSource { None, Default, User };

struct MapWorldRequest
{
    MapSource source{MapSource::Default};
    MapType dimension{MAP_3D};
    std::string path;
    std::uint64_t revision{};
    bool refresh{};
};

struct MapWorldResult
{
    std::uint64_t revision{};
    bool success{};
    std::string error;
};

struct MapBusinessState
{
    std::shared_ptr<const ProjectTerrain> projectTerrain;
    MapType type{MAP_3D};
    MapSource source{MapSource::Default};
    MapType dimension{MAP_3D};
    bool selfRotate{false};
    bool lockView{false};
    bool atmosphere{true};
    double simulationTime{0.0};
    SceneColor nightColor{0.18f, 0.18f, 0.22f, 1.0f};
    std::string imageryDir;
    std::string userMapPath;
    std::uint64_t worldRevision{0};
    std::optional<MapWorldRequest> pendingWorld;
    std::optional<MapWorldResult> lastWorldResult;
    std::vector<MapLayerState> layers;
};

struct ViewBusinessState
{
    SceneViewPoint viewPoint;
    int width{1280};
    int height{720};
    std::uint64_t homeRevision{0};
    ISceneNode* trackNode{};
    bool capturing{false};
    std::uint64_t captureRevision{0};
};

#endif

#ifndef INTERFACE_OSG_MAP_SCENE_NODE_H
#define INTERFACE_OSG_MAP_SCENE_NODE_H
#include <Inner/OsgExtern/OsgExtern_Global.h>
#include <Plot/Map/IMap.h>
#include <vsg/nodes/Node.h>
#include <memory>
#include <mutex>
#include <vector>

struct OsgMapState
{
    MapType type{MAP_USER};
    vsg::ref_ptr<vsg::Node> node;
    bool selfRotate{false};
    bool lockView{false};

    bool Is3D() const
    {
        return type == MAP_3D;
    }
};

class IOsgMapStateProvider
{
public:
    virtual ~IOsgMapStateProvider() = default;
    virtual OsgMapState CurrentMapState() const = 0;
};

inline OsgMapState ReadMapState(const IMap* map)
{
    auto provider = dynamic_cast<const IOsgMapStateProvider*>(map);
    return provider ? provider->CurrentMapState() : OsgMapState{};
}

class OSGEXTERNSHARED_EXPORT IOsgMapSceneNode
{
public:
    virtual void UpdateMapNode(){}
    virtual void RequestMapUpdate(const std::weak_ptr<void>&){}
    virtual void TerrainTilesPending(){}
};
#endif

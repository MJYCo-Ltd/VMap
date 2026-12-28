#ifndef VMAP_MAPIMPL_H
#define VMAP_MAPIMPL_H

#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapLayer.h>
#include <Plot/Map/IMapObserver.h>
#include <Inner/IOsgSceneNode.h>
#include <Detail/ObserverList.h>
#include "AlwaysOnTop.h"
#include "NodeAbilityStore.h"
#include "BusinessState.h"
#include "SceneGroupImpl.h"
#include "SpaceEnv.h"
#include <mutex>
#include <memory>
#include <vector>

class QtSceneGraph;

class CMapImpl;

class CMapLayerImpl : public IMapLayer
{
public:
    CMapLayerImpl(std::string name, CMapImpl* map);
    const std::string& GetLayerName() override { return m_name; }
    unsigned int AddSceneNode(IMapSceneNode* node) override;
    void RemoveSceneNode(IMapSceneNode* node) override;
    void Clear() override;
    void SetVisible(bool visible) override;
    bool IsVisible() override;

private:
    friend class CMapImpl;
    friend class CPlot;
    std::string m_name;
    CMapImpl* m_map{};
    bool m_visible{true};
    std::vector<IMapSceneNode*> m_nodes;
};

class CMapImpl : public IMap, public IOsgSceneNode
{
public:
    CMapImpl(ISceneGraph* scene, QtSceneGraph* owner, MapType type);
    ~CMapImpl() override;

    IMap* AsIMap() { return this; }
    bool LoadUserMap(const std::string& sFileName, bool bRef, bool bRefresh) override;
    void SubMessage(IMapMessageObserver* observer) override;
    void UnSubMessage(IMapMessageObserver* observer) override;
    bool ConvertCoord(int& x, int& y, ScenePos& pos, short type) override;
    float GetHeight(float lon, float lat) override;
    MapLayers GetMapLayers() const override;
    void SetLayerVisible(const std::string& name) override;
    void SetLayerVisible(const std::string& name, bool visible) override;
    IMapLayer* CreateLayer(const std::string& name) override;
    bool RemoveLayer(IMapLayer*& layer) override;
    bool RemoveLayer(const std::string& name) override;
    void ClearLayers() override;
    void ChangeMapType(MapType type) override;
    MapType GetMapType() const override;
    ISpaceEnv* GetSpaceEnv() override { return &m_spaceEnv; }
    void SetEarthSelfRotate(bool on) override;
    void SetShowAtmosphere(bool on) override;
    void SetNightColor(const SceneColor& color) override;
    void GetXYZ(double lon, double lat, double height, double& x, double& y, double& z) override;
    void GetPOS(double x, double y, double z, double& lon, double& lat, double& height) override;
    void SetLockView(bool lock) override;
    void SetViewPos(const ScenePos& pos) override;
    double getSimulationTime() override;
    double getEvelation(double lon, double lat) override;
    bool SetProjectTerrain(std::shared_ptr<const ProjectTerrain>, std::string& error);
    std::shared_ptr<const ProjectTerrain> ProjectTerrainSnapshot() const;
    void SnapshotFrame(MapBusinessState& map, CSpaceEnvImpl::SkySnapshot& sky);
    // Explicit renderer completion handoff; never called from matching code.
    bool ApplyWorldResult(const MapWorldResult& result);
    std::vector<ISceneNode*> Children() const;

    bool AddSceneNode(ISceneNode* node) override;
    bool ContainsSceneNode(const ISceneNode* node) const override;
    bool RemoveSceneNode(ISceneNode* node) override;
    VMAP_ALWAYS_ON_TOP
    VMAP_NODE_ABILITY
    void AbilityChanged() override { RequestRender(); }

    void HandleMouseMove(int x, int y);
    void HandleMouseDown(MouseButtonMask mask, int x, int y);
    void HandleMouseDblClick(MouseButtonMask mask, int x, int y);

protected:
    void VisibleChanged() override { RequestRender(); }
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestRender(); }
    void DateChanged() override;

private:
    friend class CMapLayerImpl;
    friend class CPlot;
    unsigned int AddLayerNode(CMapLayerImpl* layer, IMapSceneNode* node);
    void RemoveLayerNode(CMapLayerImpl* layer, IMapSceneNode* node);
    void ClearLayer(CMapLayerImpl* layer);
    bool LayerVisible(const CMapLayerImpl* layer) const;
    void SetLayerVisible(CMapLayerImpl* layer, bool visible);
    void ChangeLayerVisibility(const std::string& name, bool visible, bool toggle);
    bool EraseLayer(IMapLayer* layer, IMapLayer** caller, const std::string* name = nullptr);
    void RebuildChildrenLocked();
    void RequestRender();
    bool ScreenToGeo(int x, int y, ScenePos& pos);
    bool GeoToScreen(const ScenePos& pos, int& x, int& y);

    QtSceneGraph* m_owner{};
    mutable std::mutex m_stateMutex;
    MapBusinessState m_state;
    std::uint64_t m_nextWorldRevision{1};
    CSpaceEnvImpl m_spaceEnv;
    ObserverList<IMapMessageObserver> m_observers;
    std::vector<std::unique_ptr<CMapLayerImpl>> m_layers;
    std::vector<ISceneNode*> m_directChildren;
    std::vector<ISceneNode*> m_children;
};

#endif

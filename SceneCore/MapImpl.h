#ifndef VMAP_MAPIMPL_H
#define VMAP_MAPIMPL_H

#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapLayer.h>
#include <Plot/Map/IMapObserver.h>
#include <Inner/OsgExtern/IOsgMapSceneNode.h>
#include <Inner/IOsgSceneNode.h>
#include <Inner/ThreadSafety/ObserverList.h>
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
    bool IsVisible() override { return m_visible; }

private:
    std::string m_name;
    CMapImpl* m_map{};
    bool m_visible{true};
    std::vector<IMapSceneNode*> m_nodes;
};

class CMapImpl : public IMap, public IOsgSceneNode, public IOsgMapStateProvider
{
public:
    CMapImpl(ISceneGraph* scene, QtSceneGraph* owner, MapType type);
    ~CMapImpl() override;

    IMap* AsIMap() { return this; }
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    bool LoadUserMap(const std::string& sFileName, bool bRef, bool bRefresh) override;
    void SubMessage(IMapMessageObserver* observer) override;
    void UnSubMessage(IMapMessageObserver* observer) override;
    bool ConvertCoord(int& x, int& y, ScenePos& pos, short type) override;
    float GetHeight(float, float) override { return 0.f; }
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
    void SetNightColor(const SceneColor&) override {}
    void GetXYZ(double lon, double lat, double height, double& x, double& y, double& z) override;
    void GetPOS(double x, double y, double z, double& lon, double& lat, double& height) override;
    void SetLockView(bool lock) override;
    void SetViewPos(const ScenePos& pos) override;
    double getSimulationTime() override { return m_dMJD; }
    double getEvelation(double, double) override { return 0.0; }
    OsgMapState CurrentMapState() const override;
    MapBusinessState Snapshot() const;

    bool AddSceneNode(ISceneNode* node) override;
    bool RemoveSceneNode(ISceneNode* node) override;
    void AlwasOnTop(bool) override {}
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE) override { return nullptr; }
    bool RemoveAbility(ABILITY_TYPE) override { return false; }
    void AbilityChanged() override {}
    void MergeStateSet(unsigned) override {}
    void RemoveStateSet(unsigned) override {}
    unsigned StateSet() override { return 0; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

    void HandleMouseMove(int x, int y);
    void HandleMouseDown(MouseButtonMask mask, int x, int y);
    void HandleMouseDblClick(MouseButtonMask mask, int x, int y);
    bool Is2D() const { return GetMapType() == MAP_2D; }

protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void DateChanged() override;
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;

private:
    void RequestRender();
    std::string ResolveImageryTemplate() const;
    bool ScreenToGeo(int x, int y, ScenePos& pos);
    bool GeoToScreen(const ScenePos& pos, int& x, int& y);

    QtSceneGraph* m_owner{};
    mutable std::mutex m_stateMutex;
    MapBusinessState m_state;
    CSpaceEnvImpl m_spaceEnv;
    ObserverList<IMapMessageObserver> m_observers;
    std::vector<std::unique_ptr<CMapLayerImpl>> m_layers;
};

#endif

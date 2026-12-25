#include "MapImpl.h"
#include <Inner/IOsgSceneNode.h>
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "QtViewPort.h"
#include "QtRender.h"
#include "GeoMath.h"
#include "SatelliteNodes.h"
#include "TerrainHeight.h"
#include <ISceneCore.h>
#include <Plot/Map/IMapObserver.h>
#include <Plot/SatelliteShow/ISatellite.h>

#include <QFileInfo>

#include <algorithm>

CMapLayerImpl::CMapLayerImpl(std::string name, CMapImpl* map):
    m_name(std::move(name)),
    m_map(map)
{
}

unsigned int CMapLayerImpl::AddSceneNode(IMapSceneNode* node)
{
    if(node == nullptr) return 0;
    m_nodes.push_back(node);
    if(m_map && m_visible)
    {
        m_map->AddSceneNode(node);
    }
    return static_cast<unsigned int>(m_nodes.size());
}

void CMapLayerImpl::RemoveSceneNode(IMapSceneNode* node)
{
    m_nodes.erase(std::remove(m_nodes.begin(), m_nodes.end(), node), m_nodes.end());
    if(m_map)
    {
        m_map->RemoveSceneNode(node);
    }
}

void CMapLayerImpl::Clear()
{
    if(m_map)
    {
        for(auto* node : m_nodes)
        {
            m_map->RemoveSceneNode(node);
        }
    }
    m_nodes.clear();
}

void CMapLayerImpl::SetVisible(bool visible)
{
    m_visible = visible;
    if(!m_map)
    {
        return;
    }
    for(auto* node : m_nodes)
    {
        if(visible) m_map->AddSceneNode(node);
        else m_map->RemoveSceneNode(node);
    }
}

CMapImpl::CMapImpl(ISceneGraph* scene, QtSceneGraph* owner, MapType type):
    IMap(scene),
    m_owner(owner),
    m_spaceEnv(scene)
{
    Init();
    m_state.type = type;
    m_state.imageryDir = ResolveImageryTemplate();
    m_state.layers.push_back({"earth-image", true});
    m_state.worldRevision = 1;
    m_spaceEnv.EnsureBackground();
    AddSceneNode(&m_spaceEnv);
    DateChanged();
}

float CMapImpl::GetHeight(float lon, float lat)
{
    return static_cast<float>(SampleTerrainHeight(lon, lat));
}

double CMapImpl::getEvelation(double lon, double lat)
{
    return SampleTerrainHeight(lon, lat);
}

void CMapImpl::SetNightColor(const SceneColor& color)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.nightColor = color;
    }
    RequestRender();
}

CMapImpl::~CMapImpl() = default;

void CMapImpl::InitNode()
{
    m_pProgramNode = vsg::Group::create();
    m_pRootNode = m_pProgramNode;
}

void CMapImpl::RequestRender()
{
    if(m_owner && m_owner->render())
    {
        m_owner->render()->RequestRender();
    }
}

void CMapImpl::DateChanged()
{
    m_spaceEnv.UpdateSky(m_dMJD);
    for(auto* child : m_spaceEnv.Children())
    {
        if(auto* satellite = dynamic_cast<ISatellite*>(child))
        {
            satellite->UpdateData(m_dMJD);
        }
    }
    RequestRender();
}

MapBusinessState CMapImpl::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_state;
}

MapType CMapImpl::GetMapType() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_state.type;
}

bool CMapImpl::AddSceneNode(ISceneNode* node)
{
    if(node == nullptr) return false;
    if(auto* osg = dynamic_cast<IOsgSceneNode*>(node))
    {
        osg->Init();
    }
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(std::find(m_state.children.begin(), m_state.children.end(), node) != m_state.children.end())
        {
            return false;
        }
        m_state.children.push_back(node);
    }
    RequestRender();
    return true;
}

bool CMapImpl::RemoveSceneNode(ISceneNode* node)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto it = std::find(m_state.children.begin(), m_state.children.end(), node);
        if(it == m_state.children.end())
        {
            return false;
        }
        m_state.children.erase(it);
    }
    RequestRender();
    return true;
}

std::string CMapImpl::ResolveImageryTemplate() const
{
    const std::string candidates[] = {
        GetDataPath() + "Earth\\earth-image",
        GetDataPath() + "Earth/earth-image"
    };
    for(const auto& path : candidates)
    {
        if(QFileInfo::exists(QString::fromStdString(path + "/tms.xml")) ||
           QFileInfo::exists(QString::fromStdString(path + "\\tms.xml")))
        {
            return path;
        }
    }
    return candidates[0];
}

bool CMapImpl::LoadUserMap(const std::string& sFileName, bool bRef, bool)
{
    std::string path = sFileName;
    if(bRef)
    {
        path = GetDataPath() + sFileName;
    }
    if(path.size() >= 6 && (path.rfind(".earth") == path.size() - 6 || path.rfind(".EARTH") == path.size() - 6))
    {
        return false;
    }
    if(!QFileInfo::exists(QString::fromStdString(path)))
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.userMapPath = path;
        m_state.type = MAP_USER;
        ++m_state.worldRevision;
    }
    RequestRender();
    m_observers.Notify([&](IMapMessageObserver* observer) { observer->MapTypeChanged(MAP_USER); });
    return true;
}

void CMapImpl::SubMessage(IMapMessageObserver* observer)
{
    m_observers.Add(observer, false);
}

void CMapImpl::UnSubMessage(IMapMessageObserver* observer)
{
    m_observers.Remove(observer);
}

bool CMapImpl::ScreenToGeo(int x, int y, ScenePos& pos)
{
    if(!m_owner || !m_owner->render())
    {
        return false;
    }
    const auto snapshot = m_owner->render()->cameraSnapshot();
    if(!snapshot.valid)
    {
        return false;
    }
    const double width = std::max(1.0, snapshot.width);
    const double height = std::max(1.0, snapshot.height);
    const double ndcX = (2.0 * x / width) - 1.0;
    const double ndcY = (2.0 * y / height) - 1.0;
    const auto invProj = vsg::inverse(snapshot.projection);
    const auto invView = vsg::inverse(snapshot.view);
    vsg::dvec4 nearP = invProj * vsg::dvec4(ndcX, ndcY, 1.0, 1.0);
    vsg::dvec4 farP = invProj * vsg::dvec4(ndcX, ndcY, 0.0, 1.0);
    nearP /= nearP.w;
    farP /= farP.w;
    const auto origin4 = invView * vsg::dvec4(nearP.x, nearP.y, nearP.z, 1.0);
    const auto far4 = invView * vsg::dvec4(farP.x, farP.y, farP.z, 1.0);
    const vsg::dvec3 origin(origin4.x, origin4.y, origin4.z);
    const vsg::dvec3 direction = vsg::dvec3(far4.x, far4.y, far4.z) - origin;
    auto hit = GeoMath::IntersectEllipsoid(origin, direction);
    if(!hit)
    {
        return false;
    }
    GeoMath::EcefToGeodetic(*hit, pos.dX, pos.dY, pos.dZ);
    return true;
}

bool CMapImpl::GeoToScreen(const ScenePos& pos, int& x, int& y)
{
    if(!m_owner || !m_owner->render())
    {
        return false;
    }
    const auto snapshot = m_owner->render()->cameraSnapshot();
    if(!snapshot.valid) return false;
    const auto ecef = GeoMath::GeodeticToEcef(pos.dX, pos.dY, pos.dZ);
    const auto clip = snapshot.projection * snapshot.view * vsg::dvec4(ecef.x, ecef.y, ecef.z, 1.0);
    if(clip.w == 0.0) return false;
    const auto ndc = clip / clip.w;
    x = static_cast<int>((ndc.x * 0.5 + 0.5) * snapshot.width);
    y = static_cast<int>((ndc.y * 0.5 + 0.5) * snapshot.height);
    return true;
}

bool CMapImpl::ConvertCoord(int& x, int& y, ScenePos& pos, short type)
{
    if(type == 0)
    {
        return ScreenToGeo(x, y, pos);
    }
    return GeoToScreen(pos, x, y);
}

MapLayers CMapImpl::GetMapLayers() const
{
    MapLayers layers;
    std::lock_guard<std::mutex> lock(m_stateMutex);
    for(const auto& layer : m_state.layers)
    {
        layers.push_back(layer.name);
    }
    return layers;
}

void CMapImpl::SetLayerVisible(const std::string& name)
{
    std::vector<CMapLayerImpl*> targets;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        for(auto& layer : m_state.layers)
        {
            if(layer.name == name)
            {
                layer.visible = !layer.visible;
            }
        }
        for(auto& layer : m_layers)
        {
            if(layer->GetLayerName() == name)
            {
                targets.push_back(layer.get());
            }
        }
    }
    for(auto* layer : targets)
    {
        layer->SetVisible(!layer->IsVisible());
    }
    RequestRender();
}

void CMapImpl::SetLayerVisible(const std::string& name, bool visible)
{
    std::vector<CMapLayerImpl*> targets;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        for(auto& layer : m_state.layers)
        {
            if(layer.name == name)
            {
                layer.visible = visible;
            }
        }
        for(auto& layer : m_layers)
        {
            if(layer->GetLayerName() == name)
            {
                targets.push_back(layer.get());
            }
        }
    }
    for(auto* layer : targets)
    {
        layer->SetVisible(visible);
    }
    RequestRender();
}

IMapLayer* CMapImpl::CreateLayer(const std::string& name)
{
    auto layer = std::make_unique<CMapLayerImpl>(name, this);
    auto* raw = layer.get();
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_layers.push_back(std::move(layer));
        m_state.layers.push_back({name, true});
    }
    RequestRender();
    m_observers.Notify([&](IMapMessageObserver* observer) { observer->AddLayer(name); });
    return raw;
}

bool CMapImpl::RemoveLayer(IMapLayer*& layer)
{
    if(layer == nullptr) return false;
    return RemoveLayer(layer->GetLayerName());
}

bool CMapImpl::RemoveLayer(const std::string& name)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto it = std::find_if(m_layers.begin(), m_layers.end(), [&](const std::unique_ptr<CMapLayerImpl>& layer)
        {
            return layer->GetLayerName() == name;
        });
        if(it == m_layers.end()) return false;
        m_layers.erase(it);
        m_state.layers.erase(std::remove_if(m_state.layers.begin(), m_state.layers.end(),
                                            [&](const MapLayerState& layer) { return layer.name == name; }),
                             m_state.layers.end());
    }
    RequestRender();
    m_observers.Notify([&](IMapMessageObserver* observer) { observer->RemoveLayer(name); });
    return true;
}

void CMapImpl::ClearLayers()
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_layers.clear();
        m_state.layers.erase(std::remove_if(m_state.layers.begin(), m_state.layers.end(),
                                            [](const MapLayerState& layer) { return layer.name != "earth-image"; }),
                             m_state.layers.end());
    }
    RequestRender();
}

void CMapImpl::ChangeMapType(MapType type)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(type == m_state.type) return;
        m_state.type = type;
    }
    if(m_owner && m_owner->mainQtWindow() && m_owner->mainQtWindow()->mainView())
    {
        m_owner->mainQtWindow()->mainView()->RequestHome();
    }
    RequestRender();
    m_observers.Notify([&](IMapMessageObserver* observer) { observer->MapTypeChanged(type); });
}

void CMapImpl::SetEarthSelfRotate(bool on)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.selfRotate = on;
    }
    RequestRender();
}

void CMapImpl::SetShowAtmosphere(bool on)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.atmosphere = on;
    }
    RequestRender();
}

void CMapImpl::SetLockView(bool lock)
{
    {
        std::lock_guard<std::mutex> lockState(m_stateMutex);
        m_state.lockView = lock;
    }
    RequestRender();
}

void CMapImpl::GetXYZ(double lon, double lat, double height, double& x, double& y, double& z)
{
    const auto ecef = GeoMath::GeodeticToEcef(lon, lat, height);
    x = ecef.x;
    y = ecef.y;
    z = ecef.z;
}

void CMapImpl::GetPOS(double x, double y, double z, double& lon, double& lat, double& height)
{
    GeoMath::EcefToGeodetic({x, y, z}, lon, lat, height);
}

void CMapImpl::SetViewPos(const ScenePos& pos)
{
    if(m_owner && m_owner->mainQtWindow() && m_owner->mainQtWindow()->mainView())
    {
        SceneViewPoint vp = m_owner->mainQtWindow()->mainView()->GetViewPoint();
        vp.stPos = pos;
        m_owner->mainQtWindow()->mainView()->SetViewPoint(vp, 0);
    }
}

OsgMapState CMapImpl::CurrentMapState() const
{
    const auto state = Snapshot();
    OsgMapState result;
    result.type = state.type;
    result.node = m_pProgramNode;
    result.selfRotate = state.selfRotate;
    result.lockView = state.lockView;
    return result;
}

void CMapImpl::HandleMouseMove(int x, int y)
{
    ScenePos pos;
    if(!ScreenToGeo(x, y, pos))
    {
        return;
    }
    m_observers.Notify([&](IMapMessageObserver* observer)
    {
        observer->MousePos(pos.dX, pos.dY, pos.dZ);
    });
}

void CMapImpl::HandleMouseDown(MouseButtonMask mask, int x, int y)
{
    ScenePos pos;
    if(!ScreenToGeo(x, y, pos))
    {
        return;
    }
    m_observers.Notify([&](IMapMessageObserver* observer)
    {
        observer->MouseDown(mask, pos.dX, pos.dY, pos.dZ);
    });
}

void CMapImpl::HandleMouseDblClick(MouseButtonMask mask, int x, int y)
{
    ScenePos pos;
    if(!ScreenToGeo(x, y, pos))
    {
        return;
    }
    m_observers.Notify([&](IMapMessageObserver* observer)
    {
        observer->MouseDblClick(mask, pos.dX, pos.dY, pos.dZ);
    });
}

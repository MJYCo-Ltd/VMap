#include "SceneChildren.h"
#include "ResourcePaths.h"
#include "MapImpl.h"
#include <Inner/IOsgSceneNode.h>
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "QtViewPort.h"
#include "QtRender.h"
#include "GeoMath.h"
#include "SatelliteNodes.h"
#include "TerrainHeight.h"
#include "ProjectTerrain.h"
#include <ISceneCore.h>
#include <Plot/Map/IMapObserver.h>
#include <Plot/SatelliteShow/ISatellite.h>

#include <QFileInfo>
#include <QDebug>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

CMapLayerImpl::CMapLayerImpl(std::string name, CMapImpl* map):
    m_name(std::move(name)),
    m_map(map)
{
}

unsigned int CMapLayerImpl::AddSceneNode(IMapSceneNode* node)
{
    return m_map->AddLayerNode(this, node);
}

void CMapLayerImpl::RemoveSceneNode(IMapSceneNode* node)
{
    m_map->RemoveLayerNode(this, node);
}

void CMapLayerImpl::Clear()
{
    m_map->ClearLayer(this);
}

void CMapLayerImpl::SetVisible(bool visible)
{
    m_map->SetLayerVisible(this, visible);
}

bool CMapLayerImpl::IsVisible()
{
    return m_map->LayerVisible(this);
}

CMapImpl::CMapImpl(ISceneGraph* scene, QtSceneGraph* owner, MapType type):
    IMap(scene),
    m_owner(owner),
    m_spaceEnv(scene)
{
    m_state.type = type;
    m_state.dimension = type == MAP_2D ? MAP_2D : MAP_3D;
    m_state.source = type == MAP_USER ? MapSource::None : MapSource::Default;
    m_state.imageryDir = ResourcePaths::ImageryTemplate();
    m_state.layers.push_back({"earth-image", true});
    m_state.worldRevision = 1;
    m_spaceEnv.EnsureBackground();
    AddSceneNode(&m_spaceEnv);
    DateChanged();
}

float CMapImpl::GetHeight(float lon, float lat)
{
    const auto terrain = ProjectTerrainSnapshot();
    if(terrain) return static_cast<float>(terrain->LegacyHeight(lon, lat));
    return static_cast<float>(SampleTerrainHeight(lon, lat));
}

double CMapImpl::getEvelation(double lon, double lat)
{
    const auto terrain = ProjectTerrainSnapshot();
    if(terrain) return terrain->Height(lon, lat);
    return SampleTerrainHeight(lon, lat);
}

std::shared_ptr<const ProjectTerrain> CMapImpl::ProjectTerrainSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_state.projectTerrain;
}

bool CMapImpl::SetProjectTerrain(std::shared_ptr<const ProjectTerrain> terrain, std::string& error)
{
    error.clear();
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(terrain)
        {
            if(m_state.source != MapSource::Default ||
               (m_state.pendingWorld && m_state.pendingWorld->source != MapSource::Default))
            { error = "Engineering terrain requires a default map with no pending user map"; return false; }
            const auto& previous = m_state.projectTerrain;
            if(previous && previous->Metadata().sourceId == terrain->Metadata().sourceId)
            {
                if(terrain->Metadata().version < previous->Metadata().version)
                { error = "Source version cannot decrease"; return false; }
                if(terrain->Metadata().version == previous->Metadata().version)
                {
                    if(previous->Equals(*terrain)) return true;
                    error = "Different data cannot reuse a source version"; return false;
                }
            }
        }
        if(!terrain && !m_state.projectTerrain) return true;
        m_state.projectTerrain = std::move(terrain);
    }
    RequestRender();
    return true;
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

void CMapImpl::RequestRender()
{
    if(m_owner) m_owner->PlotChanges().Publish(static_cast<ISceneNode*>(this));
    if(m_owner && m_owner->render())
    {
        m_owner->render()->RequestRender();
    }
}

void CMapImpl::DateChanged()
{
    // IMap::UpdateDate owns m_propertyMutex here; use its stable value directly
    // rather than reentering the synchronized public time getter.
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

double CMapImpl::getSimulationTime()
{
    std::lock_guard<std::mutex> lock(m_propertyMutex);
    return m_dMJD;
}

MapType CMapImpl::GetMapType() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_state.type;
}

std::vector<ISceneNode*> CMapImpl::Children() const
{
    return SceneTree::Copy(m_stateMutex, m_children);
}

void CMapImpl::RebuildChildrenLocked()
{
    auto children = m_directChildren;
    if(!m_layers.empty())
    {
        std::unordered_set<ISceneNode*> seen(children.begin(), children.end());
        for(const auto& layer : m_layers)
            if(layer->m_visible)
                for(auto* node : layer->m_nodes)
                    if(seen.insert(node).second) children.push_back(node);
    }
    if(m_children == children) return;
    SceneTree::ReplaceLocked(m_children, std::move(children));
    QtSceneGraph::StructureChanged(GetBoundSceneGraph());
}

bool CMapImpl::AddSceneNode(ISceneNode* node)
{
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        if(!SceneTree::CanAttach(this, node)) return false;
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(!SceneTree::InsertLocked(m_directChildren, node)) return false;
        RebuildChildrenLocked();
    }
    RequestRender();
    return true;
}

bool CMapImpl::ContainsSceneNode(const ISceneNode* node) const
{
    return SceneTree::Contains(this, m_stateMutex, m_children, node);
}

bool CMapImpl::RemoveSceneNode(ISceneNode* node)
{
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(!SceneTree::EraseLocked(m_directChildren, node)) return false;
        RebuildChildrenLocked();
    }
    RequestRender();
    return true;
}

unsigned int CMapImpl::AddLayerNode(CMapLayerImpl* layer, IMapSceneNode* node)
{
    unsigned int count;
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        if(!SceneTree::CanAttach(this, node)) return 0;
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(std::find(layer->m_nodes.begin(), layer->m_nodes.end(), node) != layer->m_nodes.end()) return 0;
        layer->m_nodes.push_back(node);
        count = static_cast<unsigned int>(layer->m_nodes.size());
        RebuildChildrenLocked();
    }
    RequestRender();
    return count;
}

void CMapImpl::RemoveLayerNode(CMapLayerImpl* layer, IMapSceneNode* node)
{
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto it = std::find(layer->m_nodes.begin(), layer->m_nodes.end(), node);
        if(it == layer->m_nodes.end()) return;
        layer->m_nodes.erase(it);
        RebuildChildrenLocked();
    }
    RequestRender();
}

void CMapImpl::ClearLayer(CMapLayerImpl* layer)
{
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(layer->m_nodes.empty()) return;
        layer->m_nodes.clear();
        RebuildChildrenLocked();
    }
    RequestRender();
}

bool CMapImpl::LayerVisible(const CMapLayerImpl* layer) const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return layer->m_visible;
}

void CMapImpl::SetLayerVisible(CMapLayerImpl* layer, bool visible)
{
    ChangeLayerVisibility(layer->m_name, visible, false);
}


bool CMapImpl::LoadUserMap(const std::string& sFileName, bool bRef, bool refresh)
{
    if(sFileName.empty()) return false;
    auto path = ResourcePaths::Resolve(sFileName, bRef ? ResourcePaths::Search::Data : ResourcePaths::Search::Direct);
    QFileInfo info(path);
    if(info.isDir())
    {
        path = info.absoluteFilePath() + "/tileset.json";
        info.setFile(path);
    }
    const auto lower = info.fileName().toLower();
    if(!info.isFile() || lower.endsWith(".earth") || lower.endsWith(".earth.template")) return false;
    const auto resolved = info.absoluteFilePath().toStdString();
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(m_state.projectTerrain) return false;
        if(!refresh)
        {
            if(m_state.pendingWorld && m_state.pendingWorld->source == MapSource::User &&
                m_state.pendingWorld->path == resolved) return true;
            if(!m_state.pendingWorld && m_state.source == MapSource::User && m_state.userMapPath == resolved) return true;
        }
        m_state.pendingWorld = MapWorldRequest{MapSource::User, MAP_3D, resolved, ++m_nextWorldRevision, refresh};
    }
    RequestRender();
    return true;
}

void CMapImpl::SnapshotFrame(MapBusinessState& map, CSpaceEnvImpl::SkySnapshot& sky)
{
    // Same order as UpdateDate -> DateChanged -> UpdateSky, so this frame's
    // business time and ephemeris cannot straddle a concurrent date update.
    std::scoped_lock lock(m_propertyMutex, m_stateMutex);
    map = m_state;
    map.simulationTime = m_dMJD;
    sky = m_spaceEnv.SnapshotSky();
}

bool CMapImpl::ApplyWorldResult(const MapWorldResult& result)
{
    MapType applied = MAP_USER;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(!m_state.pendingWorld || m_state.pendingWorld->revision != result.revision)
        {
            qInfo() << "Ignored stale map completion:" << result.revision;
            return false;
        }
        m_state.lastWorldResult = result;
        if(result.success)
        {
            const auto& request = *m_state.pendingWorld;
            m_state.source = request.source;
            m_state.dimension = request.dimension;
            m_state.userMapPath = request.path;
            m_state.worldRevision = request.revision;
            m_state.type = request.source == MapSource::User ? MAP_USER : request.dimension;
            applied = m_state.type;
        }
        m_state.pendingWorld.reset();
    }
    RequestRender();
    if(result.success)
    {
        const auto notify = [this, applied]
        {
            m_observers.Notify([&](IMapMessageObserver* observer) { observer->MapTypeChanged(applied); });
        };
        // QtRender lives on the owning UI thread and is destroyed before this
        // map. Queued deliveries disappear with that context on scene teardown.
        if(m_owner && m_owner->render()) QMetaObject::invokeMethod(m_owner->render(), notify, Qt::AutoConnection);
        else notify();
    }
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
    if(!snapshot.valid || snapshot.projectTerrain != ProjectTerrainSnapshot() ||
       !std::isfinite(snapshot.width) || !std::isfinite(snapshot.height) ||
       x < 0 || y < 0 || x >= snapshot.width || y >= snapshot.height)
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
    if(!std::isfinite(nearP.w) || !std::isfinite(farP.w) || nearP.w == 0.0 || farP.w == 0.0) return false;
    nearP /= nearP.w;
    farP /= farP.w;
    const auto origin4 = invView * vsg::dvec4(nearP.x, nearP.y, nearP.z, 1.0);
    const auto far4 = invView * vsg::dvec4(farP.x, farP.y, farP.z, 1.0);
    const vsg::dvec3 origin(origin4.x, origin4.y, origin4.z);
    const vsg::dvec3 direction = vsg::dvec3(far4.x, far4.y, far4.z) - origin;
    // Use the exact immutable source presented with this camera, including
    // during a source replacement/clear. Never combine a new source with an
    // older rendered frame or fall through a project NoData hole to the globe.
    if(snapshot.projectTerrain)
    {
        vsg::dvec3 projectHit;
        if(!snapshot.projectTerrain->Intersect(origin, direction, projectHit)) return false;
        ScenePos candidate;
        GeoMath::EcefToGeodetic(projectHit, candidate.dX, candidate.dY, candidate.dZ);
        candidate.dZ = snapshot.projectTerrain->Height(candidate.dX, candidate.dY);
        if(!std::isfinite(candidate.dX) || !std::isfinite(candidate.dY) || !std::isfinite(candidate.dZ)) return false;
        pos = candidate;
        return true;
    }
    auto hit = GeoMath::IntersectEllipsoid(origin, direction);
    if(!hit)
    {
        return false;
    }
    ScenePos candidate;
    GeoMath::EcefToGeodetic(*hit, candidate.dX, candidate.dY, candidate.dZ);
    if(!std::isfinite(candidate.dX) || !std::isfinite(candidate.dY) || !std::isfinite(candidate.dZ)) return false;
    pos = candidate;
    return true;
}

bool CMapImpl::GeoToScreen(const ScenePos& pos, int& x, int& y)
{
    if(!std::isfinite(pos.dX) || !std::isfinite(pos.dY) || !std::isfinite(pos.dZ) ||
       !m_owner || !m_owner->render())
    {
        return false;
    }
    const auto snapshot = m_owner->render()->cameraSnapshot();
    if(!snapshot.valid || snapshot.projectTerrain != ProjectTerrainSnapshot() ||
       !std::isfinite(snapshot.width) || !std::isfinite(snapshot.height)) return false;
    const auto ecef = GeoMath::GeodeticToEcef(pos.dX, pos.dY, pos.dZ);
    const auto clip = snapshot.projection * snapshot.view * vsg::dvec4(ecef.x, ecef.y, ecef.z, 1.0);
    if(!std::isfinite(clip.x) || !std::isfinite(clip.y) || !std::isfinite(clip.z) ||
       !std::isfinite(clip.w) || clip.w == 0.0) return false;
    const auto ndc = clip / clip.w;
    const double screenX = (ndc.x * 0.5 + 0.5) * snapshot.width;
    const double screenY = (ndc.y * 0.5 + 0.5) * snapshot.height;
    if(!std::isfinite(screenX) || !std::isfinite(screenY) ||
       screenX < std::numeric_limits<int>::min() || screenX > std::numeric_limits<int>::max() ||
       screenY < std::numeric_limits<int>::min() || screenY > std::numeric_limits<int>::max()) return false;
    x = static_cast<int>(screenX);
    y = static_cast<int>(screenY);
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
    ChangeLayerVisibility(name, false, true);
}

void CMapImpl::SetLayerVisible(const std::string& name, bool visible)
{
    ChangeLayerVisibility(name, visible, false);
}

void CMapImpl::ChangeLayerVisibility(const std::string& name, bool visible, bool toggle)
{
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        std::vector<IMapSceneNode*> nodes;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            auto state = std::find_if(m_state.layers.begin(), m_state.layers.end(),
                                      [&](const auto& item) { return item.name == name; });
            if(state == m_state.layers.end()) return;
            if(toggle) visible = !state->visible;
            if(state->visible == visible) return;
            if(visible)
                for(const auto& layer : m_layers)
                    if(layer->m_name == name) nodes = layer->m_nodes;
        }
        // Hidden members may acquire a path back to this map. Restoration
        // is atomic: reject the whole layer rather than publishing a cycle.
        for(auto* node : nodes)
            if(!SceneTree::CanAttach(this, node)) return;
        std::lock_guard<std::mutex> lock(m_stateMutex);
        for(auto& state : m_state.layers)
            if(state.name == name) state.visible = visible;
        for(auto& layer : m_layers)
            if(layer->m_name == name) layer->m_visible = visible;
        RebuildChildrenLocked();
    }
    RequestRender();
}

IMapLayer* CMapImpl::CreateLayer(const std::string& name)
{
    if(name.empty() || name == "earth-image") return nullptr;
    const std::string layerName = name;
    CMapLayerImpl* raw;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        for(const auto& layer : m_layers)
            if(layer->m_name == layerName) return layer.get();
        auto layer = std::make_unique<CMapLayerImpl>(layerName, this);
        raw = layer.get();
        m_layers.push_back(std::move(layer));
        m_state.layers.push_back({layerName, true});
    }
    RequestRender();
    m_observers.Notify([&](IMapMessageObserver* observer) { observer->AddLayer(layerName); });
    return raw;
}

bool CMapImpl::RemoveLayer(IMapLayer*& layer)
{
    return EraseLayer(layer, &layer);
}

bool CMapImpl::RemoveLayer(const std::string& name)
{
    return EraseLayer(nullptr, nullptr, &name);
}

bool CMapImpl::EraseLayer(IMapLayer* target, IMapLayer** caller, const std::string* requestedName)
{
    if(!target && !requestedName) return false;
    std::string name;
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto it = std::find_if(m_layers.begin(), m_layers.end(),
                              [&](const auto& layer)
                              {
                                  return requestedName ? layer->m_name == *requestedName : layer.get() == target;
                              });
        if(it == m_layers.end()) return false;
        // The name argument may alias GetLayerName(); retain it across erase
        // and observer callbacks. A foreign handle is never dereferenced.
        name = (*it)->m_name;
        if(caller) *caller = nullptr;
        m_layers.erase(it);
        m_state.layers.erase(std::remove_if(m_state.layers.begin(), m_state.layers.end(),
                                            [&](const MapLayerState& layer) { return layer.name == name; }),
                             m_state.layers.end());
        RebuildChildrenLocked();
    }
    RequestRender();
    m_observers.Notify([&](IMapMessageObserver* observer) { observer->RemoveLayer(name); });
    return true;
}

void CMapImpl::ClearLayers()
{
    std::vector<std::string> names;
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(m_layers.empty()) return;
        for(const auto& layer : m_layers) names.push_back(layer->m_name);
        m_layers.clear();
        m_state.layers.erase(std::remove_if(m_state.layers.begin(), m_state.layers.end(),
                                            [](const MapLayerState& layer) { return layer.name != "earth-image"; }),
                             m_state.layers.end());
        RebuildChildrenLocked();
    }
    RequestRender();
    for(const auto& name : names)
        m_observers.Notify([&](IMapMessageObserver* observer) { observer->RemoveLayer(name); });
}

void CMapImpl::ChangeMapType(MapType type)
{
    if(type != MAP_2D && type != MAP_3D) return;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(m_state.pendingWorld && m_state.pendingWorld->source == MapSource::Default &&
            m_state.pendingWorld->dimension == type) return;
        if(!m_state.pendingWorld && m_state.source == MapSource::Default && m_state.dimension == type) return;
        m_state.pendingWorld = MapWorldRequest{MapSource::Default, type, {}, ++m_nextWorldRevision, false};
    }
    RequestRender();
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

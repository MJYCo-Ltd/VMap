#include "SceneChildren.h"
#include "ResourcePaths.h"
#include "PlotNodes.h"
#include <Inner/PointSequence.h>
using namespace PointSequence;
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "QtViewPort.h"
#include <Inner/IOsgSceneNode.h>
#include "HudNodes.h"
#include "SpaceEnv.h"
#include "SatelliteNodes.h"
#include "SceneGroupImpl.h"
#include "ExtraNodes.h"
#include "SceneGroups.h"
#include <QFileInfo>
#include <ISceneCore.h>
#include <SceneGraph/ISceneGraph.h>
#include <algorithm>
#include <atomic>

namespace
{
std::atomic<unsigned int> g_pickId{1};

unsigned int NextPickId()
{
    return g_pickId.fetch_add(1);
}


}

bool IPolygon::IsShowOutLine()
{
    return ReadShapeProperty(m_drawProperties.m_bShowOutLine);
}

CPlotNodeBase::CPlotNodeBase(ISceneGraph* scene):
    m_scene(scene)
{
}

std::uint64_t CPlotNodeBase::Revision() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_revision;
}

void CPlotNodeBase::Touch()
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        ++m_revision;
    }
    if(auto* scene = dynamic_cast<QtSceneGraph*>(m_scene)) scene->PlotChanges().Publish(this);
    RequestRender();
}

void CPlotNodeBase::RequestRender()
{
    QtSceneGraph::RequestRender(m_scene);
}

CPointImpl::CPointImpl(ISceneGraph* scene):
    IPoint(scene),
    CPlotNodeBase(scene)
{
    m_unID = NextPickId();
}

void CPointImpl::AddPoint(int index, const ScenePos& pos)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Add(index, pos); }
void CPointImpl::AddPoint(const ScenePos& pos)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Add(-1, pos); }
bool CPointImpl::RemovePoint(int index)
{ return PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Remove(index); }
bool CPointImpl::UpdatePoint(int index, const ScenePos& pos)
{ return PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Update(index, pos); }
void CPointImpl::SetMultPos(const std::vector<ScenePos>& positions)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Set(positions); }
std::vector<ScenePos> CPointImpl::GetMulPos() const
{ return PointSequence::Snapshot(m_points, m_plotMutex); }
int CPointImpl::GetCount() const
{ return PointSequence::Count(m_points, m_plotMutex); }
ScenePos CPointImpl::GetPoint(int index) const
{ return PointSequence::Read(m_points, m_plotMutex, index); }
void CPointImpl::Clear()
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Clear(); }
void CPointImpl::NeedUpdate()
{ Touch(); }

ScenePos CPointImpl::Position() const
{
    return GetPoint(0);
}

CLineImpl::CLineImpl(ISceneGraph* scene):
    ILine(scene),
    CPlotNodeBase(scene)
{
    m_unID = NextPickId();
}

void CLineImpl::AddPoint(int index, const ScenePos& pos)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Add(index, pos); }
void CLineImpl::AddPoint(const ScenePos& pos)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Add(-1, pos); }
bool CLineImpl::RemovePoint(int index)
{ return PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Remove(index); }
bool CLineImpl::UpdatePoint(int index, const ScenePos& pos)
{ return PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Update(index, pos); }
void CLineImpl::SetMultPos(const std::vector<ScenePos>& positions)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Set(positions); }
std::vector<ScenePos> CLineImpl::GetMulPos() const
{ return PointSequence::Snapshot(m_points, m_plotMutex); }
int CLineImpl::GetCount() const
{ return PointSequence::Count(m_points, m_plotMutex); }
ScenePos CLineImpl::GetPoint(int index) const
{ return PointSequence::Read(m_points, m_plotMutex, index); }
void CLineImpl::Clear()
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Clear(); }
void CLineImpl::NeedUpdate()
{ Touch(); }

CPolygonImpl::CPolygonImpl(ISceneGraph* scene):
    IPolygon(scene),
    CPlotNodeBase(scene)
{
    m_unID = NextPickId();
}

void CPolygonImpl::AddPoint(int index, const ScenePos& pos)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Add(index, pos); }
void CPolygonImpl::AddPoint(const ScenePos& pos)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Add(-1, pos); }
bool CPolygonImpl::RemovePoint(int index)
{ return PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Remove(index); }
bool CPolygonImpl::UpdatePoint(int index, const ScenePos& pos)
{ return PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Update(index, pos); }
void CPolygonImpl::SetMultPos(const std::vector<ScenePos>& positions)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Set(positions); }
std::vector<ScenePos> CPolygonImpl::GetMulPos() const
{ return PointSequence::Snapshot(m_points, m_plotMutex); }
int CPolygonImpl::GetCount() const
{ return PointSequence::Count(m_points, m_plotMutex); }
ScenePos CPolygonImpl::GetPoint(int index) const
{ return PointSequence::Read(m_points, m_plotMutex, index); }
void CPolygonImpl::Clear()
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Clear(); }
void CPolygonImpl::NeedUpdate()
{ Touch(); }

CLabelImpl::CLabelImpl(ISceneGraph* scene):
    ILabel(scene),
    CPlotNodeBase(scene)
{
    m_unID = NextPickId();
}

bool CLabelImpl::SetAttachNode(ISceneNode* node)
{
    if(!node || node == this || node->GetBoundSceneGraph() != GetBoundSceneGraph())
    {
        return false;
    }
    {
        // Collection takes this edge lock before reading attachment properties.
        // Publish the pointer and its weak identity together before it can retire.
        std::lock_guard edges(SceneTree::edgeMutex);
        auto* internal = dynamic_cast<IOsgSceneNode*>(node);
        const auto lifetime = internal ? internal->GetLifetime() : std::weak_ptr<void>{};
        if(lifetime.expired()) return false;
        std::lock_guard lock(m_propertyMutex);
        if(m_pAttachNode == node && !m_attachLifetime.expired())
        {
            return true;
        }
        m_pAttachNode = node;
        m_attachLifetime = lifetime;
    }
    Touch();
    return true;
}

bool CLabelImpl::DisAttachNode(ISceneNode* node)
{
    {
        std::lock_guard lock(m_propertyMutex);
        if(m_pAttachNode != node)
        {
            return false;
        }
        m_pAttachNode = nullptr;
        m_attachLifetime.reset();
    }
    Touch();
    return true;
}

ScenePos CLabelImpl::DrawPos(ISceneNode* host) const
{
    if(host)
    {
        if(auto* point = dynamic_cast<CPointImpl*>(host); point && point->GetCount() > 0)
        {
            return point->Position();
        }
        if(auto* mapPoint = dynamic_cast<CMapPointImpl*>(host); mapPoint && mapPoint->DrawPoint() && mapPoint->DrawPoint()->GetCount() > 0)
        {
            return mapPoint->DrawPoint()->Position();
        }
        if(auto* location = dynamic_cast<CMapLocationImpl*>(host))
        {
            return location->GeoPos();
        }
    }
    return Pos();
}

CMapPointImpl::CMapPointImpl(ISceneGraph* scene):
    IMapPoint(scene),
    CPlotNodeBase(scene)
{
    m_point = new CPointImpl(scene);
    m_pDrawPoint = m_point;
}

CMapPointImpl::~CMapPointImpl()
{
    delete m_point;
}

CMapLineImpl::CMapLineImpl(ISceneGraph* scene):
    IMapLine(scene),
    CPlotNodeBase(scene)
{
    m_line = new CLineImpl(scene);
    m_pDrawLine = m_line;
}

CMapLineImpl::~CMapLineImpl()
{
    delete m_line;
}

CMapPolygonImpl::CMapPolygonImpl(ISceneGraph* scene):
    IMapPolygon(scene),
    CPlotNodeBase(scene)
{
    m_polygon = new CPolygonImpl(scene);
    m_pDrawPolygon = m_polygon;
}

CMapPolygonImpl::~CMapPolygonImpl()
{
    delete m_polygon;
}

CMapLocationImpl::CMapLocationImpl(ISceneGraph* scene):
    IMapLocation(scene),
    CPlotNodeBase(scene)
{
}

void CMapLocationImpl::SetSceneNode(ISceneNode* node)
{
    if(node && (node == this || node->GetBoundSceneGraph() != m_scene)) return;
    auto* internalNode = dynamic_cast<IOsgSceneNode*>(node);
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        if(node && SceneTree::Reaches(node, this)) return;
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_pSceneNode == node) return;
        auto* previous = m_sceneNodeLifetime.expired() ? nullptr : m_pSceneNode;
        m_pSceneNode = node;
        m_sceneNodeLifetime = internalNode ? internalNode->GetLifetime() : std::weak_ptr<void>{};
        if(previous != (m_sceneNodeLifetime.expired() ? nullptr : node))
            QtSceneGraph::StructureChanged(GetBoundSceneGraph());
    }
    Touch();
}

ISceneNode* CMapLocationImpl::SceneNode()
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_sceneNodeLifetime.expired() ? nullptr : m_pSceneNode;
}

CPlot::CPlot(ISceneGraph* scene):
    IPlot(scene)
{
}

CPlot::~CPlot() = default;

void CPlot::FreeNoUseSceneNode()
{
    auto* scene = dynamic_cast<QtSceneGraph*>(m_pSceneGraph);
    if(!scene) return;
    SceneNodeLifetime::Owners retired;
    {
        std::lock_guard edges(SceneTree::edgeMutex);
        std::lock_guard nodes(m_nodesMutex);
        std::unordered_set<ISceneNode*> retained;
        std::vector<ISceneNode*> pending{scene->userRoot()};
        if(auto* map = scene->mapImpl())
        {
            pending.push_back(map);
            pending.push_back(map->GetSpaceEnv());
            // Hidden layers still own business membership, although absent
            // from the visible render projection.
            std::lock_guard state(map->m_stateMutex);
            for(const auto& layer : map->m_layers)
                pending.insert(pending.end(), layer->m_nodes.begin(), layer->m_nodes.end());
        }
        if(auto* window = scene->mainQtWindow())
            if(auto* view = window->mainView())
            {
                pending.push_back(view->GetTrackNode());
                if(auto* hud = view->hudImpl())
                    for(auto* child : hud->Children()) pending.push_back(child);
            }
        for(;;)
        {
            while(!pending.empty())
            {
                auto* node = pending.back();
                pending.pop_back();
                if(!node || !retained.insert(node).second) continue;
                const auto children = SceneTree::Children(node);
                pending.insert(pending.end(), children.begin(), children.end());
                if(auto* layout = dynamic_cast<CHudLayoutImpl*>(node))
                    for(auto* child : layout->Children()) pending.push_back(child);
                if(auto* label = dynamic_cast<CLabelImpl*>(node)) pending.push_back(label->AttachNode());
                if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node)) pending.push_back(env->BackgroundImpl());
            }
            // A directly attached private draw proxy must retain its owner.
            for(const auto& owner : m_nodes)
            {
                auto* node = dynamic_cast<ISceneNode*>(owner.get());
                if(retained.contains(node)) continue;
                if(dynamic_cast<CMapPointImpl*>(node) || dynamic_cast<CMapLineImpl*>(node) ||
                   dynamic_cast<CMapPolygonImpl*>(node) || dynamic_cast<CMapPolygon3DImpl*>(node))
                    for(auto* child : SceneTree::Children(node))
                        if(retained.contains(child)) { pending.push_back(node); break; }
            }
            if(pending.empty()) break;
        }
        const auto firstRetired = std::partition(m_nodes.begin(), m_nodes.end(), [&](const auto& owner)
        {
            return retained.contains(dynamic_cast<ISceneNode*>(owner.get()));
        });
        for(auto it = firstRetired; it != m_nodes.end(); ++it) retired.push_back(std::move(*it));
        m_nodes.erase(firstRetired, m_nodes.end());
        if(retired.empty()) return;
        // Invalidate cached pointer topology before the next frame starts.
        QtSceneGraph::StructureChanged(scene);
    }
    scene->NodeLifetime().Retire(std::move(retired));
    QtSceneGraph::RequestRender(scene);
}
ISceneGroup* CPlot::CreateSceneGroup(SCENE_GROUP_TYPE type)
{
    ISceneGroup* group = nullptr;
    switch(type)
    {
    case ATTITUDE_GROUP: group = new CAttitudeGroupImpl(m_pSceneGraph); break;
    case FLASH_GROUP: group = new CFlashGroupImpl(m_pSceneGraph); break;
    case LOD_GROUP: group = new CLodGroupImpl(m_pSceneGraph); break;
    case SCALE_GROUP: group = new CScaleGroupImpl(m_pSceneGraph); break;
    case SCREEN_GROUP: group = new CScreenGroupImpl(m_pSceneGraph); break;
    case CAMERA_GROUP: group = new CCameraGroupImpl(m_pSceneGraph); break;
    case VISUAL_GROUP: group = new CVisualGroupImpl(m_pSceneGraph); break;
    default: group = new CSceneGroupImpl(m_pSceneGraph); break;
    }
    {
        std::lock_guard lock(m_nodesMutex);
        m_nodes.emplace_back(dynamic_cast<IOsgSceneNode*>(group));
    }
    return group;
}

ISceneNode* CPlot::CreateSceneNode(const std::string& name)
{
    ISceneNode* node = nullptr;
    if(name == "IPoint") node = new CPointImpl(m_pSceneGraph);
    else if(name == "ILine") node = new CLineImpl(m_pSceneGraph);
    else if(name == "IPolygon") node = new CPolygonImpl(m_pSceneGraph);
    else if(name == "ILabel") node = new CLabelImpl(m_pSceneGraph);
    else if(name == "IMapPoint") node = new CMapPointImpl(m_pSceneGraph);
    else if(name == "IMapLine") node = new CMapLineImpl(m_pSceneGraph);
    else if(name == "IMapPolygon") node = new CMapPolygonImpl(m_pSceneGraph);
    else if(name == "IMapLocation") node = new CMapLocationImpl(m_pSceneGraph);
    else if(name == "IHudText") node = new CHudTextImpl(m_pSceneGraph);
    else if(name == "IHudImage") node = new CHudImageImpl(m_pSceneGraph);
    else if(name == "IHudButton") node = new CHudButtonImpl(m_pSceneGraph);
    else if(name == "IHudLayout") node = new CHudLayoutImpl(m_pSceneGraph);
    else if(name == "ISpaceBackGround") node = new CSpaceBackGroundImpl(m_pSceneGraph);
    else if(name == "ISatellite") node = new CSatelliteImpl(m_pSceneGraph);
    else if(name == "IOribit") node = new COribitImpl(m_pSceneGraph);
    else if(name == "IImage") node = new CImageImpl(m_pSceneGraph);
    else if(name == "IMapCoverImage") node = new CMapCoverImageImpl(m_pSceneGraph);
    else if(name == "IPolygon3D") node = new CPolygon3DImpl(m_pSceneGraph);
    else if(name == "IMapPolygon3D") node = new CMapPolygon3DImpl(m_pSceneGraph);
    else if(name == "IConeSensor") node = new CConeSensorImpl(m_pSceneGraph);
    else if(name == "IBoxSensor") node = new CBoxSensorImpl(m_pSceneGraph);
    else if(name == "ISConeSensor") node = new CSConeSensorImpl(m_pSceneGraph);
    else if(name == "IEllipsoidSensor") node = new CEllipsoidSensorImpl(m_pSceneGraph);
    else if(name == "IRadarSensor") node = new CRadarSensorImpl(m_pSceneGraph);
    else if(name == "IBeamSensor") node = new CBeamSensorImpl(m_pSceneGraph);
    else if(name == "ISceneDonut") node = new CDonutImpl(m_pSceneGraph);
    if(node)
    {
        std::lock_guard lock(m_nodesMutex);
        m_nodes.emplace_back(dynamic_cast<IOsgSceneNode*>(node));
    }
    return node;
}

ISceneNode* CPlot::LoadSceneNode(const std::string& path, bool relative)
{
    if(path.empty())
    {
        return nullptr;
    }
    auto* model = new CSceneModelImpl(m_pSceneGraph);
    const std::string resolved = ResourcePaths::Resolve(path, relative ? ResourcePaths::Search::Data : ResourcePaths::Search::Direct).toStdString();
    model->SetPath(resolved);
    {
        std::lock_guard lock(m_nodesMutex);
        m_nodes.emplace_back(model);
    }
    return model;
}

ISceneNode* CPlot::FindNodeByID(unsigned int id)
{
    if(id == 0)
    {
        return nullptr;
    }
    std::lock_guard lock(m_nodesMutex);
    for(const auto& owner : m_nodes)
    {
        auto* node = dynamic_cast<ISceneNode*>(owner.get());
        if(auto* common = node ? node->AsCommonSceneNode() : nullptr)
        {
            if(common->PickID() == id)
            {
                return node;
            }
        }
        if(auto* point = dynamic_cast<CMapPointImpl*>(node); point && point->DrawPoint() && point->DrawPoint()->PickID() == id)
        {
            return node;
        }
        if(auto* line = dynamic_cast<CMapLineImpl*>(node); line && line->DrawLine() && line->DrawLine()->PickID() == id)
        {
            return node;
        }
        if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node); polygon && polygon->DrawPolygon() && polygon->DrawPolygon()->PickID() == id)
        {
            return node;
        }
    }
    return nullptr;
}

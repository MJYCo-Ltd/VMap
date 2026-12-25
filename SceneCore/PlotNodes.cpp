#include "PlotNodes.h"
#include "HudNodes.h"
#include "SpaceEnv.h"
#include "SatelliteNodes.h"
#include "SceneGroupImpl.h"
#include "ExtraNodes.h"
#include "SceneGroups.h"
#include <QFileInfo>
#include <ISceneCore.h>
#include <Inner/IRender.h>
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

void InsertPoint(std::vector<ScenePos>& points, int index, const ScenePos& pos)
{
    if(index < 0 || index > static_cast<int>(points.size()))
    {
        points.push_back(pos);
        return;
    }
    points.insert(points.begin() + index, pos);
}

bool ErasePoint(std::vector<ScenePos>& points, int index)
{
    if(index < 0 || index >= static_cast<int>(points.size()))
    {
        return false;
    }
    points.erase(points.begin() + index);
    return true;
}

bool ReplacePoint(std::vector<ScenePos>& points, int index, const ScenePos& pos)
{
    if(index < 0 || index >= static_cast<int>(points.size()))
    {
        return false;
    }
    points[static_cast<size_t>(index)] = pos;
    return true;
}

ScenePos PointAt(const std::vector<ScenePos>& points, int index)
{
    if(index < 0 || index >= static_cast<int>(points.size()))
    {
        return {};
    }
    return points[static_cast<size_t>(index)];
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
    RequestRender();
}

void CPlotNodeBase::InitNode()
{
    m_pProgramNode = vsg::Group::create();
    m_pRootNode = m_pProgramNode;
}

void CPlotNodeBase::RequestRender()
{
    if(m_scene && m_scene->SceneGraphRender())
    {
        m_scene->SceneGraphRender()->RequestRender();
    }
}

CPointImpl::CPointImpl(ISceneGraph* scene):
    IPoint(scene),
    CPlotNodeBase(scene)
{
    m_unID = NextPickId();
    Init();
}

void CPointImpl::AddPoint(int index, const ScenePos& pos)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        InsertPoint(m_points, index, pos);
    }
    Touch();
}

void CPointImpl::AddPoint(const ScenePos& pos)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points.push_back(pos);
    }
    Touch();
}

bool CPointImpl::RemovePoint(int index)
{
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        ok = ErasePoint(m_points, index);
    }
    if(ok) Touch();
    return ok;
}

bool CPointImpl::UpdatePoint(int index, const ScenePos& pos)
{
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        ok = ReplacePoint(m_points, index, pos);
    }
    if(ok) Touch();
    return ok;
}

void CPointImpl::SetMultPos(const std::vector<ScenePos>& positions)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points = positions;
    }
    Touch();
}

std::vector<ScenePos> CPointImpl::GetMulPos() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_points;
}

int CPointImpl::GetCount() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return static_cast<int>(m_points.size());
}

ScenePos CPointImpl::GetPoint(int index) const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return PointAt(m_points, index);
}

void CPointImpl::Clear()
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points.clear();
    }
    Touch();
}

void CPointImpl::NeedUpdate()
{
    Touch();
}

ScenePos CPointImpl::Position() const
{
    return GetPoint(0);
}

CLineImpl::CLineImpl(ISceneGraph* scene):
    ILine(scene),
    CPlotNodeBase(scene)
{
    m_unID = NextPickId();
    Init();
}

void CLineImpl::AddPoint(int index, const ScenePos& pos)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        InsertPoint(m_points, index, pos);
    }
    Touch();
}

void CLineImpl::AddPoint(const ScenePos& pos)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points.push_back(pos);
    }
    Touch();
}

bool CLineImpl::RemovePoint(int index)
{
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        ok = ErasePoint(m_points, index);
    }
    if(ok) Touch();
    return ok;
}

bool CLineImpl::UpdatePoint(int index, const ScenePos& pos)
{
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        ok = ReplacePoint(m_points, index, pos);
    }
    if(ok) Touch();
    return ok;
}

void CLineImpl::SetMultPos(const std::vector<ScenePos>& positions)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points = positions;
    }
    Touch();
}

std::vector<ScenePos> CLineImpl::GetMulPos() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_points;
}

int CLineImpl::GetCount() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return static_cast<int>(m_points.size());
}

ScenePos CLineImpl::GetPoint(int index) const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return PointAt(m_points, index);
}

void CLineImpl::Clear()
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points.clear();
    }
    Touch();
}

void CLineImpl::NeedUpdate()
{
    Touch();
}

CPolygonImpl::CPolygonImpl(ISceneGraph* scene):
    IPolygon(scene),
    CPlotNodeBase(scene)
{
    m_unID = NextPickId();
    Init();
}

void CPolygonImpl::AddPoint(int index, const ScenePos& pos)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        InsertPoint(m_points, index, pos);
    }
    Touch();
}

void CPolygonImpl::AddPoint(const ScenePos& pos)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points.push_back(pos);
    }
    Touch();
}

bool CPolygonImpl::RemovePoint(int index)
{
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        ok = ErasePoint(m_points, index);
    }
    if(ok) Touch();
    return ok;
}

bool CPolygonImpl::UpdatePoint(int index, const ScenePos& pos)
{
    bool ok = false;
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        ok = ReplacePoint(m_points, index, pos);
    }
    if(ok) Touch();
    return ok;
}

void CPolygonImpl::SetMultPos(const std::vector<ScenePos>& positions)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points = positions;
    }
    Touch();
}

std::vector<ScenePos> CPolygonImpl::GetMulPos() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_points;
}

int CPolygonImpl::GetCount() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return static_cast<int>(m_points.size());
}

ScenePos CPolygonImpl::GetPoint(int index) const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return PointAt(m_points, index);
}

void CPolygonImpl::Clear()
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points.clear();
    }
    Touch();
}

void CPolygonImpl::NeedUpdate()
{
    Touch();
}

CLabelImpl::CLabelImpl(ISceneGraph* scene):
    ILabel(scene),
    CPlotNodeBase(scene)
{
    m_unID = NextPickId();
    Init();
}

bool CLabelImpl::SetAttachNode(ISceneNode* node)
{
    if(node == nullptr || node == this)
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_attachNode == node)
        {
            return true;
        }
        m_attachNode = node;
    }
    Touch();
    return true;
}

bool CLabelImpl::DisAttachNode(ISceneNode* node)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_attachNode != node)
        {
            return false;
        }
        m_attachNode = nullptr;
    }
    Touch();
    return true;
}

ISceneNode* CLabelImpl::AttachNode() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_attachNode;
}

ScenePos CLabelImpl::DrawPos() const
{
    if(auto* host = AttachNode())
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
    Init();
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
    Init();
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
    Init();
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
    Init();
}

void CMapLocationImpl::SetSceneNode(ISceneNode* node)
{
    if(node && node->GetBoundSceneGraph() != m_scene)
    {
        return;
    }
    if(node)
    {
        if(auto* osg = node->AsOsgSceneNode())
        {
            osg->Init();
        }
        m_pSceneNode = node;
        m_sceneNodeLifetime = node->AsOsgSceneNode() ? node->AsOsgSceneNode()->GetLifetime() : std::weak_ptr<void>{};
    }
    else
    {
        m_pSceneNode = nullptr;
        m_sceneNodeLifetime.reset();
    }
    Touch();
}

CPlot::CPlot(ISceneGraph* scene):
    IPlot(scene)
{
}

CPlot::~CPlot()
{
    for(auto* node : m_nodes)
    {
        if(auto* group = dynamic_cast<CSceneGroupImpl*>(node)) delete group;
        else if(auto* point = dynamic_cast<CPointImpl*>(node)) delete point;
        else if(auto* line = dynamic_cast<CLineImpl*>(node)) delete line;
        else if(auto* polygon = dynamic_cast<CPolygonImpl*>(node)) delete polygon;
        else if(auto* label = dynamic_cast<CLabelImpl*>(node)) delete label;
        else if(auto* mapPoint = dynamic_cast<CMapPointImpl*>(node)) delete mapPoint;
        else if(auto* mapLine = dynamic_cast<CMapLineImpl*>(node)) delete mapLine;
        else if(auto* mapPolygon = dynamic_cast<CMapPolygonImpl*>(node)) delete mapPolygon;
        else if(auto* location = dynamic_cast<CMapLocationImpl*>(node)) delete location;
        else if(auto* hudText = dynamic_cast<CHudTextImpl*>(node)) delete hudText;
        else if(auto* hudImage = dynamic_cast<CHudImageImpl*>(node)) delete hudImage;
        else if(auto* hudButton = dynamic_cast<CHudButtonImpl*>(node)) delete hudButton;
        else if(auto* hudLayout = dynamic_cast<CHudLayoutImpl*>(node)) delete hudLayout;
        else if(auto* background = dynamic_cast<CSpaceBackGroundImpl*>(node)) delete background;
        else if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node)) delete satellite;
        else if(auto* orbit = dynamic_cast<COribitImpl*>(node)) delete orbit;
        else if(auto* image = dynamic_cast<CImageImpl*>(node)) delete image;
        else if(auto* cover = dynamic_cast<CMapCoverImageImpl*>(node)) delete cover;
        else if(auto* polygon3d = dynamic_cast<CPolygon3DImpl*>(node)) delete polygon3d;
        else if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node)) delete mapPolygon3d;
        else if(auto* model = dynamic_cast<CSceneModelImpl*>(node)) delete model;
        else if(auto* cone = dynamic_cast<CConeSensorImpl*>(node)) delete cone;
        else if(auto* box = dynamic_cast<CBoxSensorImpl*>(node)) delete box;
        else if(auto* scone = dynamic_cast<CSConeSensorImpl*>(node)) delete scone;
        else if(auto* ellipsoid = dynamic_cast<CEllipsoidSensorImpl*>(node)) delete ellipsoid;
        else if(auto* radar = dynamic_cast<CRadarSensorImpl*>(node)) delete radar;
        else if(auto* beam = dynamic_cast<CBeamSensorImpl*>(node)) delete beam;
        else if(auto* donut = dynamic_cast<CDonutImpl*>(node)) delete donut;
        else if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node)) delete flash;
        else if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node)) delete scale;
        else if(auto* lod = dynamic_cast<CLodGroupImpl*>(node)) delete lod;
        else if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node)) delete camera;
        else if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node)) delete attitude;
        else if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node)) delete screen;
        else if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node)) delete visual;
    }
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
    m_nodes.push_back(group);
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
        m_nodes.push_back(node);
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
    std::string resolved = path;
    if(relative && QFileInfo(QString::fromStdString(path)).isRelative())
    {
        resolved = GetDataPath() + path;
    }
    model->SetPath(resolved);
    m_nodes.push_back(model);
    return model;
}

ISceneNode* CPlot::FindNodeByID(unsigned int id)
{
    if(id == 0)
    {
        return nullptr;
    }
    for(auto* node : m_nodes)
    {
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

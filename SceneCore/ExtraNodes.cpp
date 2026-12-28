#include "ExtraNodes.h"
#include <Inner/PointSequence.h>
#include <algorithm>

CImageImpl::CImageImpl(ISceneGraph* scene):
    IImage(scene),
    CPlotNodeBase(scene)
{
}

void CImageImpl::SetQImage(const QImage& image)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_image = image.convertToFormat(QImage::Format_RGBA8888);
    }
    Touch();
}

QImage CImageImpl::Image() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_image;
}

CMapCoverImageImpl::CMapCoverImageImpl(ISceneGraph* scene):
    IMapCoverImage(scene),
    CPlotNodeBase(scene)
{
}

void CMapCoverImageImpl::SetCoverInfo(const CoverInfo& info)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_cover = info;
        m_waterCover.reset();
        ++m_coverGeneration;
    }
    Touch();
}

void CMapCoverImageImpl::SetCeDian(const std::vector<CeDian>& points)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points = points;
        ++m_coverGeneration;
    }
    Touch();
}

void CMapCoverImageImpl::SetMinValueColor(const SceneColor& color)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_minColor = color;
    }
    Touch();
}

void CMapCoverImageImpl::SetMaxValueColor(const SceneColor& color)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_maxColor = color;
    }
    Touch();
}

void CMapCoverImageImpl::SetBound(const ScenePos& leftUp, const ScenePos& rightDown, const std::string& image)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_leftUp = leftUp;
        m_rightDown = rightDown;
        m_boundImage = image;
        if(m_waterCover) m_cover = {};
        m_waterCover.reset();
        ++m_coverGeneration;
    }
    Touch();
}

CoverRenderState CMapCoverImageImpl::CoverState() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return {m_cover, m_waterCover};
}

WaterCoverInput CMapCoverImageImpl::WaterInput() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    const bool blank = m_cover.vPosInfo.empty() && m_points.empty() && m_boundImage.empty() &&
        m_leftUp.dX == 0.0 && m_leftUp.dY == 0.0 && m_leftUp.dZ == 0.0 &&
        m_rightDown.dX == 0.0 && m_rightDown.dY == 0.0 && m_rightDown.dZ == 0.0;
    return {m_coverGeneration, bool(m_waterCover) || blank};
}

bool CMapCoverImageImpl::SetWaterCover(CoverInfo info, std::shared_ptr<const WaterCoverData> water, std::uint64_t generation)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_coverGeneration != generation) return false;
        m_cover = std::move(info);
        m_waterCover = std::move(water);
        ++m_coverGeneration;
    }
    Touch();
    return true;
}

void CMapCoverImageImpl::DisableWaterCover(std::uint64_t generation)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(!m_waterCover || m_coverGeneration != generation) return;
        // Keep an explicit water marker: an invalid/expired layer must never
        // fall back to an ordinary coloured rectangle or background terrain.
        m_cover = {};
        m_waterCover = std::make_shared<const WaterCoverData>();
        ++m_coverGeneration;
    }
    Touch();
}

std::vector<CeDian> CMapCoverImageImpl::Points() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_points;
}

SceneColor CMapCoverImageImpl::MinColor() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_minColor;
}

SceneColor CMapCoverImageImpl::MaxColor() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_maxColor;
}

ScenePos CMapCoverImageImpl::LeftUp() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_leftUp;
}

ScenePos CMapCoverImageImpl::RightDown() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_rightDown;
}

std::string CMapCoverImageImpl::BoundImage() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_boundImage;
}

CPolygon3DImpl::CPolygon3DImpl(ISceneGraph* scene):
    IPolygon3D(scene),
    CPlotNodeBase(scene)
{
}

void CPolygon3DImpl::AddPoint(int index, const ScenePos& pos)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Add(index, pos); }
void CPolygon3DImpl::AddPoint(const ScenePos& pos)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Add(-1, pos); }
bool CPolygon3DImpl::RemovePoint(int index)
{ return PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Remove(index); }
bool CPolygon3DImpl::UpdatePoint(int index, const ScenePos& pos)
{ return PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Update(index, pos); }
void CPolygon3DImpl::SetMultPos(const std::vector<ScenePos>& positions)
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Set(positions); }
std::vector<ScenePos> CPolygon3DImpl::GetMulPos() const
{ return PointSequence::Snapshot(m_points, m_plotMutex); }
int CPolygon3DImpl::GetCount() const
{ return PointSequence::Count(m_points, m_plotMutex); }
ScenePos CPolygon3DImpl::GetPoint(int index) const
{ return PointSequence::Read(m_points, m_plotMutex, index); }
void CPolygon3DImpl::Clear()
{ PointSequence::Operations(m_points, m_plotMutex, [this]{ Touch(); }).Clear(); }
void CPolygon3DImpl::NeedUpdate()
{ Touch(); }

CMapPolygon3DImpl::CMapPolygon3DImpl(ISceneGraph* scene):
    IMapPolygon3D(scene),
    CPlotNodeBase(scene)
{
    m_polygon = new CPolygon3DImpl(scene);
    m_pDrawPolygon = m_polygon;
}

CMapPolygon3DImpl::~CMapPolygon3DImpl()
{
    delete m_polygon;
}

CSceneModelImpl::CSceneModelImpl(ISceneGraph* scene):
    ISceneModel(scene),
    CPlotNodeBase(scene)
{
}

CSensorImpl::CSensorImpl(ISceneGraph* scene):
    CPlotNodeBase(scene)
{
}

SceneColor CSensorImpl::DrawColor() const
{
    if(auto* shape = dynamic_cast<IShape*>(m_sensor))
    {
        return shape->Color();
    }
    return SceneColor(0.2f, 0.8f, 1.0f, 0.35f);
}

double CSensorImpl::DrawDistance() const
{
    return m_sensor ? m_sensor->Distance() : 1.0;
}

CConeSensorImpl::CConeSensorImpl(ISceneGraph* scene):
    IConeSensor(scene),
    CSensorImpl(scene)
{
    m_sensor = this;
}

CBoxSensorImpl::CBoxSensorImpl(ISceneGraph* scene):
    IBoxSensor(scene),
    CSensorImpl(scene)
{
    m_sensor = this;
}

CSConeSensorImpl::CSConeSensorImpl(ISceneGraph* scene):
    ISConeSensor(scene),
    CSensorImpl(scene)
{
    m_sensor = this;
}

CEllipsoidSensorImpl::CEllipsoidSensorImpl(ISceneGraph* scene):
    IEllipsoidSensor(scene),
    CSensorImpl(scene)
{
    m_sensor = this;
}

CRadarSensorImpl::CRadarSensorImpl(ISceneGraph* scene):
    IRadarSensor(scene),
    CSensorImpl(scene)
{
    m_sensor = this;
}

void CRadarSensorImpl::SetRadarData(const std::string& path, bool)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_path = path;
    }
    Touch();
}

CBeamSensorImpl::CBeamSensorImpl(ISceneGraph* scene):
    IBeamSensor(scene),
    CSensorImpl(scene)
{
    m_sensor = this;
}

CDonutImpl::CDonutImpl(ISceneGraph* scene):
    ISceneDonut(scene),
    CSensorImpl(scene)
{
    m_sensor = this;
}

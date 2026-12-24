#include <SceneGraph/ISceneGraph.h>
#include <Plot/IPlot.h>
#include <ExternShape/MapArc.h>
#include <Plot/NodeCreate.h>
#include <VersionMathCommon.h>
#include <GisMath/GisMath.h>
#include <cmath>

namespace
{
void EnsureGis()
{
    static bool ready = false;
    if(!ready)
    {
        GisMath::InitGis(GisMath::WGS_84);
        ready = true;
    }
}
}

CMapArc::CMapArc(ISceneGraph* pSceneGraph)
{
    m_dStartAngle = 0.0;
    m_dEndAngle = D2PI;
    m_pSceneGraph = pSceneGraph;
    InitNode();
}

void CMapArc::SetCenter(const ScenePos& pos)
{
    if(pos != m_stCenter)
    {
        m_stCenter = pos;
        UpdateNode();
    }
}

void CMapArc::SetRadius(const float& radius)
{
    if(m_fRadius != radius)
    {
        m_fRadius = radius;
        UpdateNode();
    }
}

void CMapArc::SetColor(const SceneColor& color)
{
    if(m_pMapLine)
    {
        m_pMapLine->GetDrawLine()->SetColor(color);
    }
}

void CMapArc::SetFineness(int fineness)
{
    if(m_nFineness != fineness)
    {
        m_nFineness = fineness;
        UpdateNode();
    }
}

void CMapArc::SetAngle(double dStartAngle, double dEndAngle)
{
    m_dStartAngle = dStartAngle;
    m_dEndAngle = dEndAngle;
    UpdateNode();
}

void CMapArc::InitNode()
{
    m_pMapLine = PlotCreate::Node<IMapLine>(m_pSceneGraph ? m_pSceneGraph->GetPlot() : nullptr, "IMapLine");
}

void CMapArc::UpdateNode()
{
    if(!m_pMapLine || m_nFineness <= 0 || m_fRadius < 0.01f || m_dStartAngle == m_dEndAngle)
    {
        return;
    }
    EnsureGis();
    double start = std::fmod(m_dStartAngle + DPI * 1.5, D2PI);
    double end = std::fmod(m_dEndAngle + DPI * 1.5, D2PI);
    if(end <= start)
    {
        end += D2PI;
    }
    const double step = D2PI / m_nFineness;
    ScenePos pos;
    std::vector<ScenePos> points;
    for(double angle = start; angle <= end + 1.0e-9; angle += step)
    {
        const double sample = angle > end ? end : angle;
        GisMath::GeoCalEndGeo(m_stCenter.dX * DD2R, m_stCenter.dY * DD2R, 0,
                              sample > D2PI ? sample - D2PI : sample, 0,
                              m_fRadius, pos.dX, pos.dY, pos.dZ);
        pos.dX *= DR2D;
        pos.dY *= DR2D;
        points.push_back(pos);
        if(sample >= end)
        {
            break;
        }
    }
    m_pMapLine->GetDrawLine()->SetMultPos(points);
}

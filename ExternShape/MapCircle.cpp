#include <SceneGraph/ISceneGraph.h>
#include <Plot/IPlot.h>
#include <ExternShape/MapCircle.h>
#include <Plot/NodeCreate.h>
#include <VersionMathCommon.h>
#include <GisMath/GisMath.h>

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

CMapCircle::CMapCircle(ISceneGraph* pSceneGraph)
{
    m_pSceneGraph = pSceneGraph;
    InitNode();
}

void CMapCircle::SetCenter(const ScenePos& pos)
{
    if(pos != m_stCenter)
    {
        m_stCenter = pos;
        UpdateNode();
    }
}

void CMapCircle::SetRadius(const float& radius)
{
    if(m_fRadius != radius)
    {
        m_fRadius = radius;
        UpdateNode();
    }
}

void CMapCircle::SetColor(const SceneColor& color)
{
    if(m_pPolygon)
    {
        m_pPolygon->GetDrawPolygon()->SetColor(color);
    }
}

void CMapCircle::SetFineness(int fineness)
{
    if(m_nFineness != fineness)
    {
        m_nFineness = fineness;
        UpdateNode();
    }
}

void CMapCircle::InitNode()
{
    m_pPolygon = PlotCreate::Node<IMapPolygon>(m_pSceneGraph ? m_pSceneGraph->GetPlot() : nullptr, "IMapPolygon");
}

void CMapCircle::UpdateNode()
{
    if(!m_pPolygon || m_nFineness <= 0 || m_fRadius < 0.01f)
    {
        return;
    }
    EnsureGis();
    const double offset = D2PI / m_nFineness;
    ScenePos pos;
    std::vector<ScenePos> points;
    for(int i = 0; i <= m_nFineness; ++i)
    {
        GisMath::GeoCalEndGeo(m_stCenter.dX * DD2R, m_stCenter.dY * DD2R, m_stCenter.dZ, i * offset, 0,
                              m_fRadius, pos.dX, pos.dY, pos.dZ);
        pos.dX *= DR2D;
        pos.dY *= DR2D;
        points.push_back(pos);
    }
    m_pPolygon->GetDrawPolygon()->SetMultPos(points);
}

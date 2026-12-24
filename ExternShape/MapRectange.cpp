#include <SceneGraph/ISceneGraph.h>
#include <Plot/IPlot.h>
#include <ExternShape/MapRectange.h>
#include <Plot/NodeCreate.h>

CMapRectange::CMapRectange(ISceneGraph* pSceneGraph):
    m_pSceneGraph(pSceneGraph)
{
    InitNode();
}

void CMapRectange::SetPos1(const ScenePos& pos)
{
    if(pos != m_stPos1)
    {
        m_stPos1 = pos;
        UpdateNode();
    }
}

void CMapRectange::SetPos2(const ScenePos& pos)
{
    if(pos != m_stPos2)
    {
        m_stPos2 = pos;
        UpdateNode();
    }
}

void CMapRectange::SetColor(const SceneColor& color)
{
    if(m_pPolygon)
    {
        m_pPolygon->GetDrawPolygon()->SetColor(color);
    }
}

void CMapRectange::InitNode()
{
    m_pPolygon = PlotCreate::Node<IMapPolygon>(m_pSceneGraph ? m_pSceneGraph->GetPlot() : nullptr, "IMapPolygon");
}

void CMapRectange::UpdateNode()
{
    if(!m_pPolygon)
    {
        return;
    }
    ScenePos p2;
    ScenePos p4;
    p2.dX = m_stPos2.dX;
    p2.dY = m_stPos1.dY;
    p2.dZ = m_stPos1.dZ;
    p4.dX = m_stPos1.dX;
    p4.dY = m_stPos2.dY;
    p4.dZ = m_stPos1.dZ;
    if(m_pPolygon->GetDrawPolygon()->GetCount() == 0)
    {
        m_pPolygon->GetDrawPolygon()->AddPoint(0, m_stPos1);
        m_pPolygon->GetDrawPolygon()->AddPoint(1, p2);
        m_pPolygon->GetDrawPolygon()->AddPoint(2, m_stPos2);
        m_pPolygon->GetDrawPolygon()->AddPoint(3, p4);
    }
    else
    {
        m_pPolygon->GetDrawPolygon()->UpdatePoint(0, m_stPos1);
        m_pPolygon->GetDrawPolygon()->UpdatePoint(1, p2);
        m_pPolygon->GetDrawPolygon()->UpdatePoint(2, m_stPos2);
        m_pPolygon->GetDrawPolygon()->UpdatePoint(3, p4);
    }
}

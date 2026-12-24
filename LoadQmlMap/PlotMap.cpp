#include "PlotMap.h"
#include <Plot/IPlot.h>
#include <Plot/Map/IMap.h>
#include <Plot/Map/IMapLayer.h>
#include <Plot/Map/IMapLine.h>
#include <Plot/Map/IMapPoint.h>
#include <Plot/Map/IMapPolygon.h>
#include <Plot/NodeCreate.h>
#include <SceneGraph/ISceneGraph.h>

void CPlotMap::SetSceneGraph(ISceneGraph* scene)
{
    m_pSceneGraph = scene;
    m_pMap = scene ? scene->GetMap() : nullptr;
    m_pPlot = scene ? scene->GetPlot() : nullptr;
    PlotLine();
}

void CPlotMap::PlotLine()
{
    if(!m_pMap || !m_pPlot)
    {
        return;
    }
    if(!m_pLayer)
    {
        m_pLayer = m_pMap->CreateLayer("qml-plot");
    }
    if(!m_pLayer)
    {
        return;
    }
    if(auto* point = PlotCreate::Node<IMapPoint>(m_pPlot, "IMapPoint"))
    {
        ScenePos pos;
        pos.dX = 116.0;
        pos.dY = 28.0;
        pos.dZ = 120000.0;
        point->GetDrawPoint()->AddPoint(pos);
        point->GetDrawPoint()->SetColor(SceneColor(1.0f, 0.2f, 0.2f, 1.0f));
        m_pLayer->AddSceneNode(point);
    }
    if(auto* line = PlotCreate::Node<IMapLine>(m_pPlot, "IMapLine"))
    {
        ScenePos a; a.dX = 112.0; a.dY = 24.0; a.dZ = 120000.0;
        ScenePos b; b.dX = 120.0; b.dY = 32.0; b.dZ = 120000.0;
        line->GetDrawLine()->AddPoint(a);
        line->GetDrawLine()->AddPoint(b);
        line->GetDrawLine()->SetColor(SceneColor(1.0f, 0.9f, 0.2f, 1.0f));
        m_pLayer->AddSceneNode(line);
    }
}

void CPlotMap::ClearLayer()
{
    if(m_pLayer)
    {
        m_pLayer->Clear();
    }
}

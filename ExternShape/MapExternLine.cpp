#include <VersionMathCommon.h>
#include <GisMath/GisMath.h>
#include <SceneGraph/ISceneGraph.h>
#include <Plot/IPlot.h>
#include <ExternShape/MapExternLine.h>
#include <Plot/NodeCreate.h>

CMapExternLine::CMapExternLine(ISceneGraph* pSceneGraph):
    m_pSceneGraph(pSceneGraph)
{
    m_pMapLine = PlotCreate::Node<IMapLine>(m_pSceneGraph ? m_pSceneGraph->GetPlot() : nullptr, "IMapLine");
}

bool CMapExternLine::AddPoint(int nIndex, const ScenePos& rScenePos)
{
    if(!m_pMapLine)
    {
        return false;
    }
    if(nIndex <= 0)
    {
        m_listAllPos.insert(m_listAllPos.begin(), rScenePos);
    }
    else if(nIndex >= static_cast<int>(m_listAllPos.size()))
    {
        m_listAllPos.push_back(rScenePos);
    }
    else
    {
        m_listAllPos.insert(m_listAllPos.begin() + nIndex, rScenePos);
    }
    PointUpdate();
    return true;
}

void CMapExternLine::SetColor(SceneColor color)
{
    if(m_pMapLine)
    {
        m_pMapLine->GetDrawLine()->SetColor(color);
    }
}

void CMapExternLine::SetLineWidth(float fLineWidth)
{
    if(m_pMapLine)
    {
        m_pMapLine->GetDrawLine()->SetLineWidth(fLineWidth);
    }
}

void CMapExternLine::SetVisible(bool bVisible)
{
    if(m_pMapLine)
    {
        m_pMapLine->SetVisible(bVisible);
    }
}

bool CMapExternLine::UpdatePoint(int nIndex, const ScenePos& rPos)
{
    if(!m_pMapLine || nIndex < 0 || nIndex >= static_cast<int>(m_listAllPos.size()))
    {
        return false;
    }
    m_listAllPos[static_cast<size_t>(nIndex)] = rPos;
    PointUpdate();
    return true;
}

bool CMapExternLine::DelPoint(int nIndex)
{
    if(!m_pMapLine || nIndex < 0 || nIndex >= static_cast<int>(m_listAllPos.size()))
    {
        return false;
    }
    m_listAllPos.erase(m_listAllPos.begin() + nIndex);
    PointUpdate();
    return true;
}

ScenePos CMapExternLine::GetPoint(int nIndex)
{
    if(nIndex < 0 || nIndex >= static_cast<int>(m_listAllPos.size()))
    {
        return {};
    }
    return m_listAllPos[static_cast<size_t>(nIndex)];
}

void CMapExternLine::SetTerrainType(IMapSceneNode::MAP_TERRAIN type)
{
    if(!m_pMapLine)
    {
        return;
    }
    m_pMapLine->SetTerrainType(type);
    mTerrainType = type;
    PointUpdate();
}

void CMapExternLine::SetMultPos(const std::vector<ScenePos>& posVec)
{
    m_listAllPos = posVec;
    PointUpdate();
}

void CMapExternLine::PointUpdate()
{
    if(!m_pMapLine)
    {
        return;
    }
    m_listVirtualPos = m_listAllPos;
    m_pMapLine->GetDrawLine()->SetMultPos(m_listVirtualPos);
}

void CMapExternLine::Update()
{
    PointUpdate();
}

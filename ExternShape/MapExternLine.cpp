#include <VersionMathCommon.h>
#include <Inner/PointSequence.h>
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
    PointSequence::InsertPoint(m_listAllPos, nIndex, rScenePos, PointSequence::NegativeIndex::Prepend);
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
    if(!m_pMapLine || !PointSequence::ReplacePoint(m_listAllPos, nIndex, rPos))
    {
        return false;
    }
    PointUpdate();
    return true;
}

bool CMapExternLine::DelPoint(int nIndex)
{
    if(!m_pMapLine || !PointSequence::ErasePoint(m_listAllPos, nIndex))
    {
        return false;
    }
    PointUpdate();
    return true;
}

ScenePos CMapExternLine::GetPoint(int nIndex)
{
    return PointSequence::PointAt(m_listAllPos, nIndex);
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

#include <ISceneCore.h>
#include <Plot/Map/IMapLocation.h>
#include <Plot/SceneShape/ILabel.h>
#include <Plot/SceneShape/IImage.h>
#include <Plot/Common/ISceneScaleGroup.h>
#include <Plot/Common/ISceneAttitudeGroup.h>
#include <ExternShape/MapPlaceNode.h>
#include <Plot/NodeCreate.h>

CPlaceNode::CPlaceNode(ISceneGraph* pSceneGraph):
    m_pSceneGraph(pSceneGraph)
{
    InitNode();
}

void CPlaceNode::SetPos(double fLon, double fLat, double dHeight)
{
    if(!m_pLocation)
    {
        return;
    }
    ScenePos pos;
    pos.dX = fLon;
    pos.dY = fLat;
    pos.dZ = dHeight;
    m_pLocation->SetGeoPos(pos);
    if(m_pLabel)
    {
        m_pLabel->SetPos(pos);
    }
}

const ScenePos CPlaceNode::GetPos()
{
    return m_pLocation ? m_pLocation->GeoPos() : ScenePos();
}

void CPlaceNode::SetText(const std::string& sTextInfo)
{
    if(m_pLabel)
    {
        m_pLabel->SetText(sTextInfo);
    }
}

void CPlaceNode::SetAttitude(const SceneAttitude& attitude)
{
    if(m_pAttitudeGroup)
    {
        m_pAttitudeGroup->SetAttitude(attitude);
    }
}

void CPlaceNode::SetColor(const SceneColor& rColor)
{
    if(!m_pImage)
    {
        CreateImage();
    }
    if(m_pImage)
    {
        m_pImage->SetColor(rColor);
    }
}

void CPlaceNode::SetQImage(const QImage& image)
{
    if(!m_pImage)
    {
        CreateImage();
    }
    if(m_pImage)
    {
        m_pImage->SetQImage(image);
    }
}

void CPlaceNode::SetImagePath(const std::string& sPath)
{
    if(!m_pImage)
    {
        CreateImage();
    }
    if(m_pImage)
    {
        m_pImage->SetImagePath(sPath);
    }
}

void CPlaceNode::SetImageSize(const SceneImageSize& stSize)
{
    if(!m_pImage)
    {
        CreateImage();
    }
    if(m_pImage)
    {
        m_pImage->SetImageSize(stSize);
    }
}

void CPlaceNode::SetCanPick(bool flag)
{
    if(m_pScaleGroup)
    {
        m_pScaleGroup->SetCanPick(flag);
    }
}

unsigned int CPlaceNode::PickID()
{
    return m_pScaleGroup ? m_pScaleGroup->PickID() : 0;
}

void CPlaceNode::InitNode()
{
    auto* plot = m_pSceneGraph ? m_pSceneGraph->GetPlot() : nullptr;
    auto* attitudeGroup = PlotCreate::Group<ISceneAttitudeGroup>(plot, ATTITUDE_GROUP);
    auto* scaleGroup = PlotCreate::Group<ISceneScaleGroup>(plot, SCALE_GROUP);
    auto* location = PlotCreate::Node<IMapLocation>(plot, "IMapLocation");
    auto* label = PlotCreate::Node<ILabel>(plot, "ILabel");
    if(!attitudeGroup || !scaleGroup || !location || !label)
    {
        return;
    }
    scaleGroup->SetAutoScal(true);
    label->SetFontSize(14);
    attitudeGroup->AddSceneNode(scaleGroup);
    attitudeGroup->AddSceneNode(label);
    location->SetSceneNode(attitudeGroup);
    m_pAttitudeGroup = attitudeGroup;
    m_pScaleGroup = scaleGroup;
    m_pLabel = label;
    m_pLocation = location;
}

void CPlaceNode::CreateImage()
{
    if(!m_pLocation || m_pImage || !m_pSceneGraph)
    {
        return;
    }
    auto* image = PlotCreate::Node<IImage>(m_pSceneGraph->GetPlot(), "IImage");
    if(!image)
    {
        return;
    }
    SceneImageSize size;
    size.unHeight = 10;
    size.unWidth = 10;
    size.bOutSet = true;
    image->SetImageSize(size);
    if(m_pScaleGroup)
    {
        m_pScaleGroup->AddSceneNode(image);
    }
    m_pImage = image;
}

#ifndef VMAP_HUDNODES_H
#define VMAP_HUDNODES_H

#include "PlotNodes.h"
#include <SceneCore_Global.h>
#include <Hud/IViewHud.h>
#include <Plot/Hud/IHudButton.h>
#include <Plot/Hud/IHudImage.h>
#include <Plot/Hud/IHudLayout.h>
#include <Plot/Hud/IHudText.h>
#include <Detail/ObserverList.h>
#include <list>
#include <vector>

struct HudScreenBox
{
    float x{0.0f};
    float y{0.0f};
    float w{0.0f};
    float h{0.0f};
};

struct HudNodeSnapshot
{
    enum Kind { Other, Text, Button, Image, Layout } kind{Other};
    IHudNode* node{};
    std::uint64_t revision{};
    bool visible{};
    HudPos pos;
    HUD_POS_TYPE posType{HUD_DOWN_LEFT};
    std::string text, image;
    int fontSize{30};
    SceneColor color;
    SceneImageSize imageSize;
    IHudLayout::LAYOUT_TYPE layoutType{IHudLayout::LAYOUT_HORIZONTAL};
    HudScreenBox box;
    std::vector<HudNodeSnapshot> children;
};

SCENECORESHARED_EXPORT std::vector<HudNodeSnapshot> SnapshotHud(class CViewHud* hud, int width, int height);

class CHudNodeBase : public CPlotNodeBase
{
public:
    explicit CHudNodeBase(ISceneGraph* scene);
    static HudNodeSnapshot Snapshot(IHudNode* node);
};

class CHudTextImpl : public IHudText, public CHudNodeBase
{
public:
    explicit CHudTextImpl(ISceneGraph* scene);
    IHudNode* AsHudNode() override { return this; }

protected:
    void VisibleChanged() override { Touch(); }
    void HudPosChanged() override { Touch(); }
    void HudTypeChanged() override { Touch(); }
    void FontSizeChanged() override { Touch(); }
    void TextChanged() override { Touch(); }
    void FontChanged() override { Touch(); }
    void ColorChanged() override { Touch(); }
    void OutColorChanged() override { Touch(); }
};

class CHudImageImpl : public IHudImage, public CHudNodeBase
{
public:
    explicit CHudImageImpl(ISceneGraph* scene);
    IHudNode* AsHudNode() override { return this; }
    double Angle() const { std::lock_guard<std::mutex> lock(m_propertyMutex); return m_dAngle; }
    SceneImageSize ImageSize() const { std::lock_guard<std::mutex> lock(m_propertyMutex); return m_stImageSize; }

protected:
    void VisibleChanged() override { Touch(); }
    void HudPosChanged() override { Touch(); }
    void HudTypeChanged() override { Touch(); }
    void ImageChanged() override { Touch(); }
    void AngleChanged() override { Touch(); }
    void ImageSizeChanged() override { Touch(); }
};

class CHudButtonImpl : public IHudButton, public CHudNodeBase
{
public:
    explicit CHudButtonImpl(ISceneGraph* scene);
    ~CHudButtonImpl() override;
    IHudNode* AsHudNode() override { return this; }
    bool SubObserver(IHudButtonObserver* observer) override;
    bool UnSubObserver(IHudButtonObserver* observer) override;
    void NotifyClick();

protected:
    void VisibleChanged() override { Touch(); }
    void HudPosChanged() override { Touch(); }
    void HudTypeChanged() override { Touch(); }
    void FontSizeChanged() override { Touch(); }
    void TextChanged() override { Touch(); }
    void FontChanged() override { Touch(); }
    void ColorChanged() override { Touch(); }
    void OutColorChanged() override { Touch(); }

    ObserverList<IHudButtonObserver> m_observers;
};

class CHudLayoutImpl : public IHudLayout, public CHudNodeBase
{
public:
    explicit CHudLayoutImpl(ISceneGraph* scene);
    IHudNode* AsHudNode() override { return this; }
    bool AddHudNode(IHudNode* node) override;
    bool RemoveHudNode(IHudNode* node) override;
    std::list<IHudNode*> GetAllChildrenNode() override;
    void SetModelScenePos(ScenePos* pos) override;
    ScenePos* ModelScenePos() override { std::lock_guard<std::mutex> lock(m_plotMutex); return m_modelPos; }
    void SetMoveModelScenePos(ScenePos* pos) override;
    ScenePos* MoveModelScenePos() override { std::lock_guard<std::mutex> lock(m_plotMutex); return m_movePos; }
    bool SubObserver(const IHudLayoutMouseObserver* observer) override;
    bool UnSubObserver(const IHudLayoutMouseObserver* observer) override;
    std::vector<IHudNode*> Children() const;

protected:
    void VisibleChanged() override { Touch(); }
    void HudPosChanged() override { Touch(); }
    void HudTypeChanged() override { Touch(); }
    void LayoutTypeChanged() override { Touch(); }
    void ColorChanged() override { Touch(); }
    void OutLineColorChanged() override { Touch(); }

    std::vector<IHudNode*> m_children;
    ScenePos* m_modelPos{};
    ScenePos* m_movePos{};
    ObserverList<IHudLayoutMouseObserver> m_observers;
};

class CViewHud : public IViewHud, public CPlotNodeBase
{
public:
    explicit CViewHud(ISceneGraph* scene);
    bool AddHudNode(IHudNode* node) override;
    bool RemoveHudNode(IHudNode* node) override;
    void Clear() override;
    bool CurrentHaveSelect() override { std::lock_guard<std::mutex> lock(m_plotMutex); return m_selected; }
    void SetCurrentHaveSelect(bool selected) override { std::lock_guard<std::mutex> lock(m_plotMutex); m_selected = selected; }
    std::vector<IHudNode*> Children() const;
    SCENECORESHARED_EXPORT bool HandleClick(int x, int y, int width, int height);

protected:
    void VisibleChanged() override { Touch(); }

    std::vector<IHudNode*> m_children;
    bool m_selected{false};
};

inline HudNodeSnapshot CHudNodeBase::Snapshot(IHudNode* node)
{
    HudNodeSnapshot state;
    if(!node) return state;
    std::lock_guard<std::mutex> lock(node->m_propertyMutex);
    state.node = node;
    state.visible = node->m_bVisible;
    state.pos = node->m_stHudPos;
    state.posType = node->m_emHudPosType;
    if(auto* plot = dynamic_cast<CHudNodeBase*>(node))
    {
        std::lock_guard<std::mutex> version(plot->m_plotMutex);
        state.revision = plot->m_revision;
    }
    if(auto* text = dynamic_cast<IHudText*>(node))
    {
        state.kind = HudNodeSnapshot::Text;
        state.text = text->m_sText;
        state.fontSize = text->m_nFontSize;
        state.color = text->m_stColor;
    }
    else if(auto* button = dynamic_cast<IHudButton*>(node))
    {
        state.kind = HudNodeSnapshot::Button;
        state.text = button->m_sText;
        state.fontSize = button->m_nFontSize;
        state.color = button->m_stColor;
    }
    else if(auto* image = dynamic_cast<IHudImage*>(node))
    {
        state.kind = HudNodeSnapshot::Image;
        state.image = image->m_sImagePath;
        state.imageSize = image->m_stImageSize;
    }
    else if(auto* layout = dynamic_cast<IHudLayout*>(node))
    {
        state.kind = HudNodeSnapshot::Layout;
        state.layoutType = layout->m_emType;
        state.color = layout->m_stColor;
    }
    return state;
}

#endif

#ifndef VMAP_HUDNODES_H
#define VMAP_HUDNODES_H

#include "PlotNodes.h"
#include <Hud/IViewHud.h>
#include <Plot/Hud/IHudButton.h>
#include <Plot/Hud/IHudImage.h>
#include <Plot/Hud/IHudLayout.h>
#include <Plot/Hud/IHudText.h>
#include <Inner/ThreadSafety/ObserverList.h>
#include <list>
#include <utility>
#include <vector>

struct HudScreenBox
{
    float x{0.0f};
    float y{0.0f};
    float w{0.0f};
    float h{0.0f};
};

HudScreenBox MeasureHudNode(IHudNode* node);
HudScreenBox PlaceHudNode(IHudNode* node, int width, int height);
void LayoutHudChildren(IHudNode* layout, const HudScreenBox& parent, std::vector<std::pair<IHudNode*, HudScreenBox>>& children);

class CHudNodeBase : public CPlotNodeBase
{
public:
    explicit CHudNodeBase(ISceneGraph* scene);
};

class CHudTextImpl : public IHudText, public CHudNodeBase
{
public:
    explicit CHudTextImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IHudNode* AsHudNode() override { return this; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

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
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IHudNode* AsHudNode() override { return this; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
    double Angle() const { return m_dAngle; }
    SceneImageSize ImageSize() const { return m_stImageSize; }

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
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IHudNode* AsHudNode() override { return this; }
    bool SubObserver(IHudButtonObserver* observer) override;
    bool UnSubObserver(IHudButtonObserver* observer) override;
    void NotifyClick();
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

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
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    IHudNode* AsHudNode() override { return this; }
    bool AddHudNode(IHudNode* node) override;
    bool RemoveHudNode(IHudNode* node) override;
    std::list<IHudNode*> GetAllChildrenNode() override;
    void SetModelScenePos(ScenePos* pos) override;
    ScenePos* ModelScenePos() override { return m_modelPos; }
    void SetMoveModelScenePos(ScenePos* pos) override;
    ScenePos* MoveModelScenePos() override { return m_movePos; }
    bool SubObserver(const IHudLayoutMouseObserver* observer) override;
    bool UnSubObserver(const IHudLayoutMouseObserver* observer) override;
    std::vector<IHudNode*> Children() const;
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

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
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    bool AddHudNode(IHudNode* node) override;
    bool RemoveHudNode(IHudNode* node) override;
    void Clear() override;
    bool CurrentHaveSelect() override { return m_selected; }
    void SetCurrentHaveSelect(bool selected) override { m_selected = selected; }
    std::vector<IHudNode*> Children() const;
    bool HandleClick(int x, int y, int width, int height);
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

protected:
    void VisibleChanged() override { Touch(); }

    std::vector<IHudNode*> m_children;
    bool m_selected{false};
};

#endif

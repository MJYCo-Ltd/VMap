#include "HudNodes.h"

#include <algorithm>

namespace
{
bool HitBox(const HudScreenBox& box, float x, float y)
{
    return x >= box.x && x <= box.x + box.w && y >= box.y && y <= box.y + box.h;
}

bool HitHud(IHudNode* node, float x, float y, int width, int height)
{
    if(!node || !node->IsVisible())
    {
        return false;
    }
    const auto box = PlaceHudNode(node, width, height);
    if(!HitBox(box, x, y))
    {
        return false;
    }
    if(auto* button = dynamic_cast<CHudButtonImpl*>(node))
    {
        button->NotifyClick();
        return true;
    }
    if(dynamic_cast<CHudLayoutImpl*>(node))
    {
        std::vector<std::pair<IHudNode*, HudScreenBox>> children;
        LayoutHudChildren(node, box, children);
        for(const auto& child : children)
        {
            if(child.first && child.first->IsVisible() && HitBox(child.second, x, y))
            {
                if(auto* button = dynamic_cast<CHudButtonImpl*>(child.first))
                {
                    button->NotifyClick();
                }
                return true;
            }
        }
        return true;
    }
    return true;
}
}

HudScreenBox MeasureHudNode(IHudNode* node)
{
    HudScreenBox box;
    if(auto* text = dynamic_cast<CHudTextImpl*>(node))
    {
        box.w = std::max(24.0f, static_cast<float>(text->Text().size()) * static_cast<float>(text->FontSize()) * 0.58f);
        box.h = static_cast<float>(std::max(12, text->FontSize())) + 8.0f;
        return box;
    }
    if(auto* button = dynamic_cast<CHudButtonImpl*>(node))
    {
        box.w = std::max(48.0f, static_cast<float>(button->Text().size()) * static_cast<float>(button->FontSize()) * 0.58f + 16.0f);
        box.h = static_cast<float>(std::max(12, button->FontSize())) + 14.0f;
        return box;
    }
    if(auto* image = dynamic_cast<CHudImageImpl*>(node))
    {
        const auto size = image->ImageSize();
        box.w = size.unWidth > 0 ? static_cast<float>(size.unWidth) : 64.0f;
        box.h = size.unHeight > 0 ? static_cast<float>(size.unHeight) : 64.0f;
        return box;
    }
    if(auto* layout = dynamic_cast<CHudLayoutImpl*>(node))
    {
        const bool vertical = layout->LayoutType() == IHudLayout::LAYOUT_VERTICAL;
        for(auto* child : layout->Children())
        {
            const auto childBox = MeasureHudNode(child);
            if(vertical)
            {
                box.w = std::max(box.w, childBox.w);
                box.h += childBox.h + 4.0f;
            }
            else
            {
                box.w += childBox.w + 4.0f;
                box.h = std::max(box.h, childBox.h);
            }
        }
        box.w += 8.0f;
        box.h += 8.0f;
        return box;
    }
    box.w = 32.0f;
    box.h = 32.0f;
    return box;
}

HudScreenBox PlaceHudNode(IHudNode* node, int width, int height)
{
    HudScreenBox box = MeasureHudNode(node);
    if(!node)
    {
        return box;
    }
    const float margin = 8.0f;
    const auto type = node->PosType();
    const auto pos = node->GetHudPos();
    switch(type)
    {
    case HUD_FIXED:
        box.x = static_cast<float>(pos.nX);
        box.y = static_cast<float>(pos.nY);
        break;
    case HUD_UP_CENTER:
        box.x = (static_cast<float>(width) - box.w) * 0.5f;
        box.y = static_cast<float>(height) - box.h - margin;
        break;
    case HUD_RIGHT_CENTER:
        box.x = static_cast<float>(width) - box.w - margin;
        box.y = (static_cast<float>(height) - box.h) * 0.5f;
        break;
    case HUD_LEFT_CENTER:
        box.x = margin;
        box.y = (static_cast<float>(height) - box.h) * 0.5f;
        break;
    case HUD_UP_RIGHT:
        box.x = static_cast<float>(width) - box.w - margin;
        box.y = static_cast<float>(height) - box.h - margin;
        break;
    case HUD_DOWN_RIGHT:
        box.x = static_cast<float>(width) - box.w - margin;
        box.y = margin;
        break;
    case HUD_UP_LEFT:
        box.x = margin;
        box.y = static_cast<float>(height) - box.h - margin;
        break;
    case HUD_DOWN_CENTER:
        box.x = (static_cast<float>(width) - box.w) * 0.5f;
        box.y = margin;
        break;
    case HUD_CENTER_CENTER:
        box.x = (static_cast<float>(width) - box.w) * 0.5f;
        box.y = (static_cast<float>(height) - box.h) * 0.5f;
        break;
    case HUD_DOWN_LEFT:
    default:
        box.x = margin;
        box.y = margin;
        break;
    }
    return box;
}

void LayoutHudChildren(IHudNode* node, const HudScreenBox& parent, std::vector<std::pair<IHudNode*, HudScreenBox>>& children)
{
    children.clear();
    auto* layout = dynamic_cast<CHudLayoutImpl*>(node);
    if(!layout)
    {
        return;
    }
    float cursorX = parent.x + 4.0f;
    float cursorY = parent.y + parent.h - 4.0f;
    const bool vertical = layout->LayoutType() == IHudLayout::LAYOUT_VERTICAL;
    for(auto* child : layout->Children())
    {
        const auto childSize = MeasureHudNode(child);
        HudScreenBox childBox = childSize;
        if(vertical)
        {
            childBox.x = cursorX;
            childBox.y = cursorY - childSize.h;
            cursorY -= childSize.h + 4.0f;
        }
        else
        {
            childBox.x = cursorX;
            childBox.y = parent.y + 4.0f;
            cursorX += childSize.w + 4.0f;
        }
        children.emplace_back(child, childBox);
    }
}

CHudNodeBase::CHudNodeBase(ISceneGraph* scene):
    CPlotNodeBase(scene)
{
}

CHudTextImpl::CHudTextImpl(ISceneGraph* scene):
    IHudText(scene),
    CHudNodeBase(scene)
{
    Init();
}

CHudImageImpl::CHudImageImpl(ISceneGraph* scene):
    IHudImage(scene),
    CHudNodeBase(scene)
{
    Init();
}

CHudButtonImpl::CHudButtonImpl(ISceneGraph* scene):
    IHudButton(scene),
    CHudNodeBase(scene)
{
    Init();
}

CHudButtonImpl::~CHudButtonImpl()
{
    m_observers.Close();
}

bool CHudButtonImpl::SubObserver(IHudButtonObserver* observer)
{
    return m_observers.Add(observer, false);
}

bool CHudButtonImpl::UnSubObserver(IHudButtonObserver* observer)
{
    return m_observers.Remove(observer);
}

void CHudButtonImpl::NotifyClick()
{
    m_observers.Notify([this](IHudButtonObserver* observer) { observer->ButtonOnClick(this); });
}

CHudLayoutImpl::CHudLayoutImpl(ISceneGraph* scene):
    IHudLayout(scene),
    CHudNodeBase(scene)
{
    Init();
}

bool CHudLayoutImpl::AddHudNode(IHudNode* node)
{
    if(!node || node->GetBoundSceneGraph() != m_scene)
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(std::find(m_children.begin(), m_children.end(), node) != m_children.end())
        {
            return false;
        }
        m_children.push_back(node);
    }
    Touch();
    return true;
}

bool CHudLayoutImpl::RemoveHudNode(IHudNode* node)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        const auto it = std::find(m_children.begin(), m_children.end(), node);
        if(it == m_children.end())
        {
            return false;
        }
        m_children.erase(it);
    }
    Touch();
    return true;
}

std::list<IHudNode*> CHudLayoutImpl::GetAllChildrenNode()
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return {m_children.begin(), m_children.end()};
}

void CHudLayoutImpl::SetModelScenePos(ScenePos* pos)
{
    m_modelPos = pos;
    Touch();
}

void CHudLayoutImpl::SetMoveModelScenePos(ScenePos* pos)
{
    m_movePos = pos;
    Touch();
}

bool CHudLayoutImpl::SubObserver(const IHudLayoutMouseObserver* observer)
{
    return m_observers.Add(const_cast<IHudLayoutMouseObserver*>(observer), false);
}

bool CHudLayoutImpl::UnSubObserver(const IHudLayoutMouseObserver* observer)
{
    return m_observers.Remove(const_cast<IHudLayoutMouseObserver*>(observer));
}

std::vector<IHudNode*> CHudLayoutImpl::Children() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_children;
}

CViewHud::CViewHud(ISceneGraph* scene):
    IViewHud(scene),
    CPlotNodeBase(scene)
{
    Init();
}

bool CViewHud::AddHudNode(IHudNode* node)
{
    if(!node || node->GetBoundSceneGraph() != m_scene)
    {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(std::find(m_children.begin(), m_children.end(), node) != m_children.end())
        {
            return false;
        }
        m_children.push_back(node);
    }
    Touch();
    return true;
}

bool CViewHud::RemoveHudNode(IHudNode* node)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        const auto it = std::find(m_children.begin(), m_children.end(), node);
        if(it == m_children.end())
        {
            return false;
        }
        m_children.erase(it);
    }
    Touch();
    return true;
}

void CViewHud::Clear()
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_children.clear();
    }
    Touch();
}

std::vector<IHudNode*> CViewHud::Children() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_children;
}

bool CViewHud::HandleClick(int x, int y, int width, int height)
{
    const float hudX = static_cast<float>(x);
    const float hudY = static_cast<float>(height - y);
    for(auto* node : Children())
    {
        if(HitHud(node, hudX, hudY, width, height))
        {
            m_selected = true;
            return true;
        }
    }
    m_selected = false;
    return false;
}

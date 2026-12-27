#include "HudNodes.h"
#include "SceneChildren.h"
#include <algorithm>
#include <unordered_set>
#include <unordered_map>


namespace
{
HudNodeSnapshot ReadTree(IHudNode* node, std::unordered_map<IHudNode*, HudNodeSnapshot>& cache)
{
    const auto found = cache.find(node);
    if(found != cache.end()) return found->second;
    auto state = CHudNodeBase::Snapshot(node);
    if(auto* layout = dynamic_cast<CHudLayoutImpl*>(node))
        for(auto* child : layout->Children()) state.children.push_back(ReadTree(child, cache));
    auto& box = state.box;
    if(!state.visible)
    {
        cache.emplace(node, state);
        return state;
    }
    switch(state.kind)
    {
    case HudNodeSnapshot::Text:
        box.w = std::max(24.0f, float(state.text.size()) * float(state.fontSize) * 0.58f);
        box.h = float(std::max(12, state.fontSize)) + 8.0f;
        break;
    case HudNodeSnapshot::Button:
        box.w = std::max(48.0f, float(state.text.size()) * float(state.fontSize) * 0.58f + 16.0f);
        box.h = float(std::max(12, state.fontSize)) + 14.0f;
        break;
    case HudNodeSnapshot::Image:
        box.w = state.imageSize.unWidth > 0 ? float(state.imageSize.unWidth) : 64.0f;
        box.h = state.imageSize.unHeight > 0 ? float(state.imageSize.unHeight) : 64.0f;
        break;
    case HudNodeSnapshot::Layout:
        for(const auto& child : state.children)
        {
            if(!child.visible) continue;
            if(state.layoutType == IHudLayout::LAYOUT_VERTICAL)
            {
                box.w = std::max(box.w, child.box.w);
                box.h += child.box.h + 4.0f;
            }
            else
            {
                box.w += child.box.w + 4.0f;
                box.h = std::max(box.h, child.box.h);
            }
        }
        box.w += 8.0f;
        box.h += 8.0f;
        break;
    default: box.w = box.h = 32.0f; break;
    }
    cache.emplace(node, state);
    return state;
}

void PlaceChildren(HudNodeSnapshot& state)
{
    float cursorX = state.box.x + 4.0f;
    float cursorY = state.box.y + state.box.h - 4.0f;
    for(auto& child : state.children)
    {
        if(!child.visible) continue;
        if(state.layoutType == IHudLayout::LAYOUT_VERTICAL)
        {
            child.box.x = cursorX;
            child.box.y = cursorY - child.box.h;
            cursorY -= child.box.h + 4.0f;
        }
        else
        {
            child.box.x = cursorX;
            child.box.y = state.box.y + 4.0f;
            cursorX += child.box.w + 4.0f;
        }
        PlaceChildren(child);
    }
}

void PlaceRoot(HudNodeSnapshot& state, int width, int height)
{
    auto& box = state.box;
    const float margin = 8.0f;
    switch(state.posType)
    {
    case HUD_FIXED: box.x = float(state.pos.nX); box.y = float(state.pos.nY); break;
    case HUD_UP_CENTER: box.x = (float(width) - box.w) * 0.5f; box.y = float(height) - box.h - margin; break;
    case HUD_RIGHT_CENTER: box.x = float(width) - box.w - margin; box.y = (float(height) - box.h) * 0.5f; break;
    case HUD_LEFT_CENTER: box.x = margin; box.y = (float(height) - box.h) * 0.5f; break;
    case HUD_UP_RIGHT: box.x = float(width) - box.w - margin; box.y = float(height) - box.h - margin; break;
    case HUD_DOWN_RIGHT: box.x = float(width) - box.w - margin; box.y = margin; break;
    case HUD_UP_LEFT: box.x = margin; box.y = float(height) - box.h - margin; break;
    case HUD_DOWN_CENTER: box.x = (float(width) - box.w) * 0.5f; box.y = margin; break;
    case HUD_CENTER_CENTER: box.x = (float(width) - box.w) * 0.5f; box.y = (float(height) - box.h) * 0.5f; break;
    default: box.x = box.y = margin; break;
    }
    PlaceChildren(state);
}

bool HitHud(const HudNodeSnapshot& state, float x, float y, CHudButtonImpl*& button)
{
    const auto& box = state.box;
    if(!state.visible || x < box.x || x > box.x + box.w || y < box.y || y > box.y + box.h) return false;
    // Drawing appends children in this order, so the last visible node is on top.
    for(auto it = state.children.rbegin(); it != state.children.rend(); ++it)
        if(HitHud(*it, x, y, button)) return true;
    button = dynamic_cast<CHudButtonImpl*>(state.node);
    return true;
}

bool ReachesHud(IHudNode* node, IHudNode* target)
{
    std::vector<IHudNode*> pending{node};
    std::unordered_set<IHudNode*> visited;
    while(!pending.empty())
    {
        auto* current = pending.back(); pending.pop_back();
        if(current == target) return true;
        if(!current || !visited.insert(current).second) continue;
        if(auto* layout = dynamic_cast<CHudLayoutImpl*>(current))
        {
            const auto children = layout->Children();
            pending.insert(pending.end(), children.begin(), children.end());
        }
    }
    return false;
}
}

std::vector<HudNodeSnapshot> SnapshotHud(CViewHud* hud, int width, int height)
{
    std::vector<HudNodeSnapshot> result;
    if(!hud || !hud->IsVisible()) return result;
    std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
    std::unordered_map<IHudNode*, HudNodeSnapshot> cache;
    for(auto* child : hud->Children())
    {
        auto state = ReadTree(child, cache);
        PlaceRoot(state, width, height);
        result.push_back(std::move(state));
    }
    return result;
}

CHudNodeBase::CHudNodeBase(ISceneGraph* scene):
    CPlotNodeBase(scene)
{
}

CHudTextImpl::CHudTextImpl(ISceneGraph* scene):
    IHudText(scene),
    CHudNodeBase(scene)
{
}

CHudImageImpl::CHudImageImpl(ISceneGraph* scene):
    IHudImage(scene),
    CHudNodeBase(scene)
{
}

CHudButtonImpl::CHudButtonImpl(ISceneGraph* scene):
    IHudButton(scene),
    CHudNodeBase(scene)
{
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
}

bool CHudLayoutImpl::AddHudNode(IHudNode* node)
{
    if(!m_scene || !node || node->GetBoundSceneGraph() != m_scene) return false;
    std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
    if(ReachesHud(node, this)) return false;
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
    std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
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
    { std::lock_guard<std::mutex> lock(m_plotMutex); m_modelPos = pos; }
    Touch();
}

void CHudLayoutImpl::SetMoveModelScenePos(ScenePos* pos)
{
    { std::lock_guard<std::mutex> lock(m_plotMutex); m_movePos = pos; }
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
}

bool CViewHud::AddHudNode(IHudNode* node)
{
    std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
    if(!m_scene || !node || node->GetBoundSceneGraph() != m_scene)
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
    std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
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
    std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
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
    const auto tree = SnapshotHud(this, width, height);
    CHudButtonImpl* button = nullptr;
    bool hit = false;
    for(auto it = tree.rbegin(); it != tree.rend(); ++it)
    {
        if(HitHud(*it, float(x), float(height - y), button)) { hit = true; break; }
    }
    SetCurrentHaveSelect(hit);
    // Snapshot and topology/property locks have been released before callbacks.
    if(button) button->NotifyClick();
    return hit;
}

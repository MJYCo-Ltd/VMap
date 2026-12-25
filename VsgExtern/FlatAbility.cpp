#include "FlatAbility.h"

#include <Inner/ILoadResource.h>
#include <vsg/core/Value.h>

void CFlatAbility::BoundNode(ICommonSceneNode* node)
{
    {
        std::lock_guard<std::mutex> lock(m_abilityMutex);
        if(m_node == node || (node != nullptr && m_node != nullptr))
        {
            return;
        }
        m_node = node;
    }
    if(node)
    {
        node->AbilityChanged();
    }
}

void CFlatAbility::NotifyNode()
{
    ICommonSceneNode* node = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_abilityMutex);
        node = m_node;
    }
    if(node)
    {
        node->AbilityChanged();
    }
}

unsigned CFlatAbility::StateBits() const
{
    std::lock_guard<std::mutex> lock(m_abilityMutex);
    return m_enabled ? static_cast<unsigned>(FLAT_STATE) : 0u;
}

std::shared_ptr<const INodeAbility::FrameState> CFlatAbility::CaptureFrame()
{
    std::lock_guard<std::mutex> lock(m_abilityMutex);
    auto frame = std::make_shared<INodeAbility::FrameState>();
    if(!m_enabled)
    {
        return frame;
    }
    frame->stateBits = FLAT_STATE;
    frame->uniforms.emplace_back(vsg::intValue::create(static_cast<int>(m_holes.size())));
    return frame;
}

int CFlatAbility::AddHole(const FlatArea& flatArea)
{
    int index = -1;
    {
        std::lock_guard<std::mutex> lock(m_abilityMutex);
        if(m_holes.size() >= 10)
        {
            return -1;
        }
        for(int candidate = 0; candidate < 10; ++candidate)
        {
            if(m_holes.find(candidate) == m_holes.end())
            {
                m_holes.emplace(candidate, flatArea);
                index = candidate;
                break;
            }
        }
    }
    if(index >= 0)
    {
        NotifyNode();
    }
    return index;
}

std::map<int, FlatArea> CFlatAbility::Holes() const
{
    std::lock_guard<std::mutex> lock(m_abilityMutex);
    return m_holes;
}

bool CFlatAbility::RemoveHole(int nIndex)
{
    {
        std::lock_guard<std::mutex> lock(m_abilityMutex);
        if(m_holes.erase(nIndex) == 0)
        {
            return false;
        }
    }
    NotifyNode();
    return true;
}

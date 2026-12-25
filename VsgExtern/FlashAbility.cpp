#include "FlashAbility.h"

#include <Inner/ILoadResource.h>
#include <vsg/core/Value.h>

#include <chrono>

namespace
{
float NowSeconds()
{
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration<float>(now).count();
}
}

void CFlashAbility::BoundNode(ICommonSceneNode* node)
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

void CFlashAbility::NotifyNode()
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

void CFlashAbility::FlashStatusChanged()
{
    NotifyNode();
}

void CFlashAbility::FlashColorChanged()
{
    NotifyNode();
}

void CFlashAbility::FlashFlashChanged()
{
    NotifyNode();
}

unsigned CFlashAbility::StateBits() const
{
    std::lock_guard<std::mutex> lock(m_abilityMutex);
    return m_bFlash ? static_cast<unsigned>(FLASH_DRAW_STATE) : 0u;
}

std::shared_ptr<const INodeAbility::FrameState> CFlashAbility::CaptureFrame()
{
    std::lock_guard<std::mutex> lock(m_abilityMutex);
    auto frame = std::make_shared<INodeAbility::FrameState>();
    if(!m_bFlash)
    {
        return frame;
    }
    if(!m_startTimeSet)
    {
        m_flashStartTime = NowSeconds();
        m_startTimeSet = true;
    }
    const int frequency = m_nFlashHZ <= 0 ? -1 : (m_nFlashHZ > 60 ? 60 : m_nFlashHZ);
    frame->stateBits = FLASH_DRAW_STATE;
    frame->uniforms.emplace_back(vsg::floatValue::create(m_flashStartTime));
    frame->uniforms.emplace_back(vsg::floatValue::create(frequency < 0 ? 0.0f : 0.5f / static_cast<float>(frequency)));
    frame->uniforms.emplace_back(vsg::floatValue::create(frequency < 0 ? 0.0f : 1.0f / static_cast<float>(frequency)));
    frame->uniforms.emplace_back(vsg::vec4Value::create(vsg::vec4(
        m_stFlahColor.fR, m_stFlahColor.fG, m_stFlahColor.fB, m_stFlahColor.fA)));
    return frame;
}

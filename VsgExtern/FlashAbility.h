#pragma once

#include <Ability/IFlashAbility.h>
#include <Plot/SceneShape/ICommonSceneNode.h>

class CFlashAbility : public IFlashAbility
{
public:
    void UpdateAbility() override {}
    void BoundNode(ICommonSceneNode* node) override;
    std::shared_ptr<const FrameState> CaptureFrame() override;
    unsigned StateBits() const override;

protected:
    void FlashStatusChanged() override;
    void FlashColorChanged() override;
    void FlashFlashChanged() override;

private:
    void NotifyNode();

    ICommonSceneNode* m_node{};
    float m_flashStartTime{};
    bool m_startTimeSet{false};
};

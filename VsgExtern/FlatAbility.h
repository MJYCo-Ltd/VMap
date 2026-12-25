#pragma once

#include <Ability/IFlatAbility.h>
#include <Plot/SceneShape/ICommonSceneNode.h>
#include <map>

class CFlatAbility : public IFlatAbility
{
public:
    void UpdateAbility() override {}
    void BoundNode(ICommonSceneNode* node) override;
    std::shared_ptr<const FrameState> CaptureFrame() override;
    unsigned StateBits() const override;
    int AddHole(const FlatArea& flatArea) override;
    bool RemoveHole(int nIndex) override;
    std::map<int, FlatArea> Holes() const;

private:
    void NotifyNode();

    ICommonSceneNode* m_node{};
    std::map<int, FlatArea> m_holes;
    bool m_enabled{true};
};

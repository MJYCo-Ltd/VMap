#pragma once

#include <Ability/IFlashAbility.h>
#include <Inner/IOsgSceneNode.h>

class CFlashAbility : public IFlashAbility, public VMapNodeAbilityBinding
{
public:
    CFlashAbility(): VMapNodeAbilityBinding(m_abilityMutex){}

protected:
    void FlashStatusChanged() override;
    void FlashColorChanged() override;
    void FlashFlashChanged() override;
};

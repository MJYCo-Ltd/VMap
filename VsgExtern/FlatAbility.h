#pragma once

#include <Ability/IFlatAbility.h>
#include <Inner/IOsgSceneNode.h>
#include <map>

class CFlatAbility : public IFlatAbility, public VMapNodeAbilityBinding
{
public:
    CFlatAbility(): VMapNodeAbilityBinding(m_abilityMutex){}

    int AddHole(const FlatArea& flatArea) override;
    bool RemoveHole(int nIndex) override;
    std::map<int, FlatArea> Holes() const;

private:
    std::map<int, FlatArea> m_holes;
};

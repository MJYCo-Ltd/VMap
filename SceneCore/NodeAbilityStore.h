#pragma once

#include <Ability/IFlashAbility.h>
#include <Ability/IFlatAbility.h>
#include <SceneGraph/INodeAbility.h>
#include <SceneGraph/SceneType.h>
#include <map>
#include <memory>
#include <mutex>

class ICommonSceneNode;

class NodeAbilityStore
{
public:
    explicit NodeAbilityStore(ICommonSceneNode* owner);
    ~NodeAbilityStore();

    INodeAbility* GetOrCreate(ABILITY_TYPE type);
    bool Remove(ABILITY_TYPE type);
    INodeAbility* Find(ABILITY_TYPE type) const;
    IFlashAbility* Flash() const;
    IFlatAbility* Flat() const;
    unsigned StateBits() const;

    static NodeAbilityStore* Of(const ICommonSceneNode* node);

private:
    ICommonSceneNode* m_owner{};
    mutable std::mutex m_mutex;
    std::map<ABILITY_TYPE, std::shared_ptr<INodeAbility>> m_abilities;
    bool m_retired{false};
};

#define VMAP_NODE_ABILITY \
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE type) override { return m_nodeAbilities.GetOrCreate(type); } \
    bool RemoveAbility(ABILITY_TYPE type) override { return m_nodeAbilities.Remove(type); } \
    unsigned NodeAbilityBits() const { return m_nodeAbilities.StateBits(); } \
    NodeAbilityStore m_nodeAbilities{this};

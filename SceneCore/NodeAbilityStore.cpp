#include "NodeAbilityStore.h"
#include <Inner/IOsgSceneNode.h>

#include <Inner/OsgExtern/NodeAbilityManager.h>
#include <Plot/SceneShape/ICommonSceneNode.h>

#include <unordered_map>
#include <vector>

namespace
{
void BindAbility(INodeAbility* ability, ICommonSceneNode* node)
{
    if(auto* binding = dynamic_cast<VMapNodeAbilityBinding*>(ability))
    {
        binding->BoundNode(node);
    }
}

std::mutex g_registryMutex;
std::unordered_map<const ICommonSceneNode*, NodeAbilityStore*> g_registry;
}

NodeAbilityStore::NodeAbilityStore(ICommonSceneNode* owner):
    m_owner(owner)
{
    std::lock_guard<std::mutex> lock(g_registryMutex);
    g_registry[owner] = this;
}

NodeAbilityStore::~NodeAbilityStore()
{
    std::vector<std::shared_ptr<INodeAbility>> retired;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_retired = true;
        for(auto& one : m_abilities)
        {
            retired.push_back(one.second);
        }
        m_abilities.clear();
    }
    for(auto& ability : retired)
    {
        BindAbility(ability.get(), nullptr);
    }
    std::lock_guard<std::mutex> lock(g_registryMutex);
    g_registry.erase(m_owner);
}

NodeAbilityStore* NodeAbilityStore::Of(const ICommonSceneNode* node)
{
    if(!node)
    {
        return nullptr;
    }
    std::lock_guard<std::mutex> lock(g_registryMutex);
    const auto found = g_registry.find(node);
    return found == g_registry.end() ? nullptr : found->second;
}

INodeAbility* NodeAbilityStore::GetOrCreate(ABILITY_TYPE type)
{
    const ABILITY_TYPE supported[] = {FLASH_ABILITY, FLAT_ABILITY};
    unsigned missing = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_retired)
        {
            return nullptr;
        }
        for(const auto abilityType : supported)
        {
            if((type & abilityType) && m_abilities.find(abilityType) == m_abilities.end())
            {
                missing |= static_cast<unsigned>(abilityType);
            }
        }
    }

    std::map<ABILITY_TYPE, std::shared_ptr<INodeAbility>> candidates;
    for(const auto abilityType : supported)
    {
        if((missing & static_cast<unsigned>(abilityType)) == 0)
        {
            continue;
        }
        auto* raw = CNodeAbilityManager::GetInstance()->CreateAbility(abilityType);
        if(!raw)
        {
            continue;
        }
        std::shared_ptr<INodeAbility> ability(raw, [](INodeAbility* value)
        {
            CNodeAbilityManager::GetInstance()->RemoveAbility(value);
        });
        BindAbility(ability.get(), m_owner);
        candidates.emplace(abilityType, std::move(ability));
    }

    INodeAbility* result = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(!m_retired)
        {
            for(const auto abilityType : supported)
            {
                if((type & abilityType) == 0)
                {
                    continue;
                }
                auto found = m_abilities.find(abilityType);
                if(found == m_abilities.end())
                {
                    auto candidate = candidates.find(abilityType);
                    if(candidate == candidates.end())
                    {
                        continue;
                    }
                    found = m_abilities.emplace(abilityType, candidate->second).first;
                    candidate->second.reset();
                }
                if(!result)
                {
                    result = found->second.get();
                }
            }
        }
    }
    for(auto& one : candidates)
    {
        BindAbility(one.second.get(), nullptr);
    }
    // Binding precedes insertion; publish after the store is observable.
    if(result && missing)
        if(auto* internal = dynamic_cast<IOsgSceneNode*>(m_owner)) internal->AbilityChanged();
    return result;
}

bool NodeAbilityStore::Remove(ABILITY_TYPE type)
{
    std::vector<std::shared_ptr<INodeAbility>> removed;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for(auto it = m_abilities.begin(); it != m_abilities.end();)
        {
            if(type & it->first)
            {
                removed.push_back(it->second);
                it = m_abilities.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    for(auto& ability : removed)
    {
        BindAbility(ability.get(), nullptr);
    }
    if(!removed.empty() && m_owner)
    {
        if(auto* internal = dynamic_cast<IOsgSceneNode*>(m_owner))
        {
            internal->AbilityChanged();
        }
    }
    return !removed.empty();
}

INodeAbility* NodeAbilityStore::Find(ABILITY_TYPE type) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto found = m_abilities.find(type);
    return found == m_abilities.end() ? nullptr : found->second.get();
}

IFlashAbility* NodeAbilityStore::Flash() const
{
    auto* ability = Find(FLASH_ABILITY);
    return ability ? ability->AsFlashAbility() : nullptr;
}

IFlatAbility* NodeAbilityStore::Flat() const
{
    auto* ability = Find(FLAT_ABILITY);
    return ability ? ability->AsFlatAbility() : nullptr;
}

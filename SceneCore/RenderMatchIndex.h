#pragma once
#include "RenderTopology.h"
#include <array>

namespace SceneTree
{
enum class MatchKind : unsigned { Flat, Ability, Visual, Clip, Labels, OnTop, Count };

// One renderer-owned classification of the topology. Consumers borrow ordered
// ancestor closures, so unrelated ordinary nodes never enter their frame walks.
class RenderMatchIndex
{
    static constexpr unsigned Count = static_cast<unsigned>(MatchKind::Count);
    std::array<PlotMatchPlan, Count> m_plans;
    std::array<std::unordered_set<ISceneNode*>, Count> m_members;
    std::array<std::uint64_t, Count> m_revisions{};
    std::unordered_map<const void*, ISceneNode*> m_keys;
    std::uint64_t m_topology{};
    std::unordered_set<ISceneNode*> m_retiringAbilities;
    std::unordered_map<ISceneNode*, std::weak_ptr<void>> m_abilityLifetimes;
    inline static thread_local const RenderMatchIndex* current{};
public:
    static constexpr unsigned Bit(MatchKind kind) { return 1u << static_cast<unsigned>(kind); }
    template<class Classify, class Key>
    void Update(const RenderTopology& topology, const std::unordered_set<const void*>& changes,
                Classify classify, Key key)
    {
        const bool rebuild = m_topology != topology.Rebuilds();
        std::array<bool, Count> dirty{};
        constexpr auto ability = static_cast<unsigned>(MatchKind::Ability);
        for(auto* node : m_retiringAbilities)
        {
            dirty[ability] |= m_members[ability].erase(node) != 0;
            m_abilityLifetimes.erase(node);
        }
        m_retiringAbilities.clear();
        if(rebuild)
        {
            m_topology = topology.Rebuilds();
            m_keys.clear();
            for(unsigned i = 0; i < Count; ++i)
            {
                if(i != ability) m_members[i].clear();
                else
                {
                    // Preserve a former flash owner for recovery only while its
                    // exact weak lifetime remains reachable. Raw pointer reuse is
                    // not continuity, and retired objects must not be visited.
                    std::erase_if(m_members[i], [&](auto* node)
                    {
                        const auto current = topology.Entries().find(node);
                        const auto previous = m_abilityLifetimes.find(node);
                        if(current == topology.Entries().end() || previous == m_abilityLifetimes.end() ||
                           previous->second.expired()) return true;
                        const auto& lifetime = current->second.lifetime;
                        return previous->second.owner_before(lifetime) || lifetime.owner_before(previous->second);
                    });
                    std::erase_if(m_abilityLifetimes, [&](const auto& item) { return !m_members[i].contains(item.first); });
                }
                m_plans[i].Reset(topology);
                dirty[i] = true;
            }
        }
        auto update = [&](ISceneNode* node)
        {
            const auto flags = classify(node);
            for(unsigned i = 0; i < Count; ++i)
            {
                const bool member = (flags & (1u << i)) != 0;
                // Keep former flash owners for the restoration pass. No ordinary
                // node is enrolled merely because it supports capabilities.
                if(member)
                {
                    dirty[i] |= m_members[i].insert(node).second;
                    if(i == ability) m_abilityLifetimes[node] = topology.Entries().at(node).lifetime;
                }
                else if(i != ability) dirty[i] |= m_members[i].erase(node) != 0;
                else if(m_members[i].contains(node)) m_retiringAbilities.insert(node);
                if(m_plans[i].Contains(node) || member) ++m_revisions[i];
            }
        };
        if(rebuild)
            for(const auto& [node, entry] : topology.Entries())
            {
                m_keys.emplace(node, node);
                m_keys.emplace(key(node), node);
                update(node);
            }
        else
            for(const auto* changed : changes)
                if(const auto found = m_keys.find(changed); found != m_keys.end()) update(found->second);
        for(unsigned i = 0; i < Count; ++i)
            if(dirty[i])
            {
                auto& plan = m_plans[i];
                plan.Begin();
                for(auto* node : m_members[i]) plan.Select(node);
                if(i == static_cast<unsigned>(MatchKind::OnTop))
                {
                    std::vector<ISceneNode*> pending(m_members[i].begin(), m_members[i].end());
                    std::unordered_set<ISceneNode*> seen;
                    while(!pending.empty())
                    {
                        auto* node = pending.back(); pending.pop_back();
                        if(!seen.insert(node).second) continue;
                        plan.Select(node);
                        if(MatchMetrics::Enabled()) ++MatchMetrics::counters.children;
                        const auto children = topology.Children(node);
                        pending.insert(pending.end(), children.begin(), children.end());
                    }
                }
                ++m_revisions[i];
            }
    }
    void Invalidate(ISceneNode* node)
    {
        for(unsigned i = 0; i < Count; ++i)
            if(m_plans[i].Contains(node)) ++m_revisions[i];
    }
    class Scope
    {
        const RenderMatchIndex* previous;
    public:
        explicit Scope(const RenderMatchIndex& index): previous(current) { current = &index; }
        ~Scope() { current = previous; }
    };
    static bool Contains(ISceneNode* node, MatchKind kind)
    {
        return !current || current->m_plans[static_cast<unsigned>(kind)].Contains(node);
    }
    static std::span<ISceneNode* const> Children(ISceneNode* node, MatchKind kind)
    {
        if(MatchMetrics::Enabled()) ++MatchMetrics::counters.children;
        return current ? current->m_plans[static_cast<unsigned>(kind)].Children(node) : RenderReadScope::Children(node);
    }
    static std::uint64_t Revision(MatchKind kind)
    {
        return current ? current->m_revisions[static_cast<unsigned>(kind)] : 0;
    }
};
}

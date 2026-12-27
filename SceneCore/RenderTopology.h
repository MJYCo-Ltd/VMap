#pragma once

#include <Inner/IOsgSceneNode.h>
#include "MatchMetrics.h"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace SceneTree
{
// Renderer-owned topology only. Weak lifetimes never prolong business nodes.
// The caller holds the business edge lock while refreshing the snapshot.
class RenderTopology
{
public:
    struct Parent { ISceneNode* node; std::size_t index; };
    struct Entry
    {
        IOsgSceneNode* internal{};
        std::weak_ptr<void> lifetime;
        std::vector<ISceneNode*> children;
    };

    // Read only renderer-owned data and weak lifetimes; no business edge lock.
    bool CanReuse(std::uint64_t revision, ISceneNode* root) const
    {
        if(!m_ready || m_revision != revision || m_root != root || !m_reusable) return false;
        const auto lifetimeRevision = IOsgSceneNode::LifetimeRevision();
        if(m_lifetimeRevision == lifetimeRevision) return true;
        // Other windows can retire nodes independently. Check weak tokens only
        // after a retirement, without rebuilding an unaffected scene's topology.
        if(std::any_of(m_entries.begin(), m_entries.end(), [](const auto& item)
            { return item.second.lifetime.expired(); })) return false;
        m_lifetimeRevision = lifetimeRevision;
        return true;
    }

    template<class ReadChildren>
    bool Refresh(std::uint64_t revision, ISceneNode* root, ReadChildren readChildren)
    {
        const bool same = m_ready && m_revision == revision && m_root == root && m_reusable;
        if(CanReuse(revision, root)) return false;

        const auto lifetimeRevision = IOsgSceneNode::LifetimeRevision();
        decltype(m_entries) next;
        std::vector<ISceneNode*> pending{root};
        m_reusable = true;
        while(!pending.empty())
        {
            auto* node = pending.back();
            pending.pop_back();
            if(!node || next.contains(node)) continue;
            Entry entry;
            if(same)
            {
                // Lifetime expiry alone must not dereference stale pointers.
                const auto found = m_entries.find(node);
                if(found == m_entries.end() || found->second.lifetime.expired()) continue;
                entry = found->second;
            }
            else
            {
                entry.internal = dynamic_cast<IOsgSceneNode*>(node);
                if(entry.internal)
                {
                    entry.lifetime = entry.internal->GetLifetime();
                    if(entry.lifetime.expired()) continue;
                }
                else m_reusable = false; // External nodes offer no lifetime contract.
                entry.children = readChildren(node);
            }
            pending.insert(pending.end(), entry.children.begin(), entry.children.end());
            next.emplace(node, std::move(entry));
        }
        for(auto& [node, entry] : next)
            std::erase_if(entry.children, [&next](auto* child) { return !next.contains(child); });
        m_changedParents.clear();
        for(const auto& [node, entry] : next)
        {
            const auto old = m_entries.find(node);
            if(old == m_entries.end() || old->second.children != entry.children)
                m_changedParents.insert(node);
        }
        m_entries = std::move(next);
        m_parents.clear();
        for(const auto& [node, entry] : m_entries)
        {
            m_parents.try_emplace(node);
            for(std::size_t index = 0; index < entry.children.size(); ++index)
                m_parents[entry.children[index]].push_back({node, index});
        }
        m_root = root;
        m_revision = revision;
        m_ready = true;
        m_lifetimeRevision = lifetimeRevision;
        ++m_rebuilds;
        return true;
    }

    std::span<ISceneNode* const> Children(ISceneNode* node) const
    {
        const auto found = m_entries.find(node);
        return found == m_entries.end() ? std::span<ISceneNode* const>{} : found->second.children;
    }
    const auto& Entries() const { return m_entries; }
    const auto& Parents() const { return m_parents; }
    const auto& ChangedParents() const { return m_changedParents; }
    std::uint64_t Rebuilds() const { return m_rebuilds; }

private:
    std::unordered_map<ISceneNode*, Entry> m_entries;
    std::unordered_map<ISceneNode*, std::vector<Parent>> m_parents;
    std::unordered_set<ISceneNode*> m_changedParents;
    ISceneNode* m_root{};
    std::uint64_t m_revision{}, m_rebuilds{};
    mutable std::uint64_t m_lifetimeRevision{};
    bool m_ready{}, m_reusable{true};
};

// A scoped read table lets recursive rendering modules share one coherent frame
// without changing live business traversal or retaining a global scene cache.
class RenderReadScope
{
    inline static thread_local const RenderTopology* current{};
    const RenderTopology* previous;
public:
    explicit RenderReadScope(const RenderTopology& topology): previous(current) { current = &topology; }
    ~RenderReadScope() { current = previous; }
    RenderReadScope(const RenderReadScope&) = delete;
    RenderReadScope& operator=(const RenderReadScope&) = delete;
    static std::span<ISceneNode* const> Children(ISceneNode* node)
    {
        assert(current);
        return current ? current->Children(node) : std::span<ISceneNode* const>{};
    }
};
inline std::span<ISceneNode* const> ChildrenView(ISceneNode* node)
{
    if(MatchMetrics::Enabled()) ++MatchMetrics::counters.children;
    return RenderReadScope::Children(node);
}

// A frame's plot work is the changed/polled identities and their DAG ancestor
// closure. Unselected branches are not recursively entered at all. The full
// child table remains authoritative for engine attachments and LOD ordering.
class PlotMatchPlan
{
public:
    void Reset(const RenderTopology& topology)
    {
        m_topology = &topology;
        m_children.clear();
        m_usedParents.clear();
        m_selected.clear();
        m_full = false;
    }
    void Begin(bool full = false)
    {
        m_full = full;
        m_selected.clear();
        for(auto* parent : m_usedParents)
        {
            m_children.at(parent).nodes.clear();
            m_children.at(parent).indices.clear();
        }
        m_usedParents.clear();
    }
    void Full() { m_full = true; }
    void Select(ISceneNode* node)
    {
        if(m_full || !m_topology->Parents().contains(node) || m_selected.contains(node)) return;
        m_pending.assign(1, node);
        while(!m_pending.empty())
        {
            auto* current = m_pending.back();
            m_pending.pop_back();
            if(!m_selected.insert(current).second) continue;
            for(const auto& [parent, index] : m_topology->Parents().at(current))
            {
                auto& children = m_children[parent];
                if(children.nodes.empty()) m_usedParents.push_back(parent);
                const auto position = std::lower_bound(children.indices.begin(), children.indices.end(), index);
                const auto offset = position - children.indices.begin();
                children.indices.insert(position, index);
                children.nodes.insert(children.nodes.begin() + offset, current);
                m_pending.push_back(parent);
            }
        }
    }
    bool Contains(ISceneNode* node) const
    {
        return m_full ? m_topology->Parents().contains(node) : m_selected.contains(node);
    }
    std::size_t Count() const { return m_full ? m_topology->Parents().size() : m_selected.size(); }
    std::span<ISceneNode* const> Children(ISceneNode* node) const
    {
        if(m_full) return m_topology->Children(node);
        const auto found = m_children.find(node);
        return found == m_children.end() ? std::span<ISceneNode* const>{} : found->second.nodes;
    }
private:
    const RenderTopology* m_topology{};
    struct SelectedChildren { std::vector<ISceneNode*> nodes; std::vector<std::size_t> indices; };
    std::unordered_map<ISceneNode*, SelectedChildren> m_children;
    std::vector<ISceneNode*> m_usedParents, m_pending;
    std::unordered_set<ISceneNode*> m_selected;
    bool m_full{};
};
}

#pragma once

#include <Inner/IOsgSceneNode.h>
#include <SceneGraph/ISceneNode.h>
#include <vsg/nodes/Group.h>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// One registry belongs to one MapRenderer and is accessed only by its render
// thread. Business identities never own or expose an engine node.
class RenderNodeRegistry
{
    // RecordTraversal::apply(Group) dispatches to this virtual traversal in the
    // installed VSG. Compile/inspection visitors still see every cached child.
    class RenderGroup : public vsg::Inherit<vsg::Group, RenderGroup>
    {
    public:
        bool visible{true};
        using vsg::Group::traverse;
        void traverse(vsg::RecordTraversal& visitor) const override
        {
            if(visible) vsg::Group::traverse(visitor);
        }
    };
public:
    struct Source
    {
        IOsgSceneNode* node;
        const void* sceneKey;
        const void* plotKey;
    };

    // Reachability is the complete business DAG, independently of visibility.
    // Return cache keys before rendering so pointer reuse cannot inherit the
    // previous object's revision, geometry or animation state.
    std::unordered_set<const void*> Synchronize(const std::vector<Source>& sources)
    {
        ++m_generation;
        for(const auto& source : sources)
        {
            if(!source.node || source.node->GetLifetime().expired()) continue;
            const auto& id = source.node->Id();
            auto& entry = m_nodes[id];
            entry.lifetime = source.node->GetLifetime();
            entry.sceneKey = source.sceneKey;
            entry.plotKey = source.plotKey;
            entry.generation = m_generation;
        }
        std::unordered_set<const void*> retired;
        for(auto it = m_nodes.begin(); it != m_nodes.end();)
        {
            const auto& entry = it->second;
            if(entry.generation == m_generation)
            {
                ++it;
                continue;
            }
            if(entry.sceneKey) retired.insert(entry.sceneKey);
            if(entry.plotKey) retired.insert(entry.plotKey);
            it = m_nodes.erase(it);
        }
        return retired;
    }

    vsg::Group* Group(const IOsgSceneNode* node)
    {
        if(!node || node->GetLifetime().expired()) return nullptr;
        auto& entry = m_nodes[node->Id()];
        entry.lifetime = node->GetLifetime();
        entry.generation = m_generation;
        if(!entry.group) entry.group = RenderGroup::create();
        return entry.group.get();
    }

    void SetVisible(const IOsgSceneNode* node, bool visible)
    {
        if(auto* group = Group(node)) static_cast<RenderGroup*>(group)->visible = visible;
    }

    vsg::Group* Find(const IOsgSceneNode* node) const
    {
        if(!node) return nullptr;
        auto found = m_nodes.find(node->Id());
        return found != m_nodes.end() && !found->second.lifetime.expired()
            ? found->second.group.get() : nullptr;
    }

    // Match identities and order before allocating a replacement array. The
    // registry owns resolution, including expired and non-rendering children.
    bool SyncGroup(vsg::Group* parent, std::span<ISceneNode* const> children, vsg::Node* keepFirst = nullptr)
    {
        if(!parent) return false;
        std::size_t index = 0;
        bool same = true;
        auto matches = [&](vsg::Node* node)
        {
            if(index >= parent->children.size() || parent->children[index].get() != node) same = false;
            ++index;
        };
        if(keepFirst) matches(keepFirst);
        for(auto* child : children)
        {
            if(auto* internal = dynamic_cast<IOsgSceneNode*>(child))
                if(auto* node = Group(internal)) matches(node);
        }
        if(same && index == parent->children.size()) return false;
        vsg::Group::Children desired;
        desired.reserve(index);
        if(keepFirst) desired.emplace_back(keepFirst);
        for(auto* child : children)
        {
            if(auto* internal = dynamic_cast<IOsgSceneNode*>(child))
                if(auto* node = Group(internal)) desired.emplace_back(node);
        }
        parent->children = std::move(desired);
        return true;
    }

private:
    struct Entry
    {
        std::weak_ptr<void> lifetime;
        vsg::ref_ptr<vsg::Group> group;
        const void* sceneKey{};
        const void* plotKey{};
        std::uint64_t generation{};
    };
    std::unordered_map<IOsgSceneNode::NodeId, Entry> m_nodes;
    std::uint64_t m_generation{};
};

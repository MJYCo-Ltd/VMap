#pragma once

#include <Inner/IOsgSceneNode.h>
#include "MatchMetrics.h"
#include "RenderPass.h"
#include <SceneGraph/ISceneNode.h>
#include <vsg/nodes/Group.h>
#include <vsg/app/RecordTraversal.h>
#include <vsg/vk/State.h>
#include <vsg/nodes/Bin.h>
#include <cstdint>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// One registry belongs to one MapRenderer and is accessed only by its render
// thread. Business identities never own or expose an engine node.
class RenderNodeRegistry
{
    class RenderGroup;
    struct DeferredDraw
    {
        const RenderGroup* group;
        vsg::dmat4 modelview;
        vsg::State::StateStacks commands;
        std::uint32_t activeSlot;
    };
    struct RecordKey
    {
        const RenderGroup* group;
        vsg::dmat4 modelview;
        std::vector<const vsg::StateCommand*> commands;
        RecordKey(const RenderGroup* node, const vsg::State& state)
            : group(node), modelview(state.modelviewMatrixStack.top())
        {
            commands.reserve(state.stateStacks.size());
            for(const auto& stack : state.stateStacks)
                commands.push_back(stack.empty() ? nullptr : stack.top());
            while(!commands.empty() && !commands.back()) commands.pop_back();
        }
        bool operator==(const RecordKey& rhs) const
        {
            return group == rhs.group && modelview == rhs.modelview && commands == rhs.commands;
        }
    };
    struct RecordKeyHash
    {
        std::size_t operator()(const RecordKey& key) const
        {
            auto hash = std::hash<const RenderGroup*>{}(key.group);
            const auto combine = [&](std::size_t value) { hash ^= value + 0x9e3779b9 + (hash << 6) + (hash >> 2); };
            for(unsigned column = 0; column < 4; ++column)
                for(unsigned row = 0; row < 4; ++row) combine(std::hash<double>{}(key.modelview[column][row]));
            for(auto* command : key.commands) combine(std::hash<const vsg::StateCommand*>{}(command));
            return hash;
        }
    };
    struct RecordPass
    {
        bool overlay{};
        std::vector<DeferredDraw> pending;
        std::unordered_set<RecordKey, RecordKeyHash> recorded;
    };
    mutable std::unordered_map<vsg::RecordTraversal*, RecordPass> m_recordPasses;
    unsigned m_onTopCount{};
    // Compile and inspection still see the original graph. Only actual main
    // color recording is deferred, with the state of its real visible DAG path.
    class RenderGroup : public vsg::Inherit<vsg::Group, RenderGroup>
    {
    public:
        RenderNodeRegistry* owner{};
        bool visible{true};
        bool onTop{};
        bool probeVisible{true};
        bool benchTarget{};
        using vsg::Group::traverse;
        void traverse(vsg::RecordTraversal& visitor) const override
        {
            if(!visible) return;
            if(onTop)
            {
                if((visitor.traversalMask & MapRendererDetail::kColorOnlyMask) == 0) return;
                auto& pass = owner->m_recordPasses[&visitor];
                if(!pass.overlay)
                {
                    if(pass.recorded.emplace(this, *visitor.getState()).second)
                    {
                        auto* state = visitor.getState();
                        pass.pending.push_back({this, state->modelviewMatrixStack.top(), state->stateStacks, state->activeMaxStateSlot});
                    }
                    return;
                }
                if(!pass.recorded.emplace(this, *visitor.getState()).second) return;
            }
            if(benchTarget && MatchMetrics::Enabled()) ++MatchMetrics::counters.records;
            vsg::Group::traverse(visitor);
        }
    };
    class Overlay : public vsg::Inherit<vsg::Group, Overlay>
    {
    public:
        RenderNodeRegistry* owner{};
        using vsg::Group::traverse;
        void traverse(vsg::RecordTraversal& visitor) const override
        {
            if(owner->m_onTopCount == 0 || (visitor.traversalMask & MapRendererDetail::kColorOnlyMask) == 0) return;
            auto* state = visitor.getState();
            const auto savedModelview = state->modelviewMatrixStack;
            // Layers and transparent draws enter VSG bins during the ordinary
            // walk. Resolve them before the overlay; their real paths may also
            // discover on-top descendants. Empty bins are harmless at View exit.
            for(const auto& bin : visitor.bins)
                if(bin) { bin->accept(visitor); bin->clear(); }
            state->modelviewMatrixStack = savedModelview;
            const auto found = owner->m_recordPasses.find(&visitor);
            if(found == owner->m_recordPasses.end()) return;
            auto& pass = found->second;
            const auto savedCommands = state->stateStacks;
            const auto savedSlot = state->activeMaxStateSlot;
            pass.overlay = true;
            pass.recorded.clear();
            for(const auto& draw : pass.pending)
            {
                state->stateStacks = draw.commands;
                state->activeMaxStateSlot = draw.activeSlot;
                state->modelviewMatrixStack.push(draw.modelview);
                state->pushFrustum();
                state->dirtyStateStacks();
                draw.group->accept(visitor);
                state->popFrustum();
                state->modelviewMatrixStack.pop();
            }
            // On-top geometry may itself contain a Layer/DepthSorted node.
            for(const auto& bin : visitor.bins)
                if(bin) { bin->accept(visitor); bin->clear(); }
            state->modelviewMatrixStack = savedModelview;
            state->stateStacks = savedCommands;
            state->activeMaxStateSlot = savedSlot;
            state->dirtyStateStacks();
            pass.pending.clear();
            pass.recorded.clear();
            pass.overlay = false;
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
        m_recordPasses.clear();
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
            if(entry.group && static_cast<RenderGroup*>(entry.group.get())->onTop) --m_onTopCount;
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
        if(!entry.group)
        {
            auto group = RenderGroup::create();
            group->owner = this;
            group->benchTarget = MatchMetrics::Enabled() && MatchMetrics::Target(dynamic_cast<const ISceneNode*>(node));
            entry.group = group;
        }
        return entry.group.get();
    }

    static bool IsBusinessGroup(const vsg::Node* node) { return dynamic_cast<const RenderGroup*>(node) != nullptr; }
    vsg::ref_ptr<vsg::Group> CreateOverlay()
    {
        auto result = Overlay::create();
        result->owner = this;
        return result;
    }
    void SetOnTop(const IOsgSceneNode* node, bool onTop)
    {
        if(auto* group = static_cast<RenderGroup*>(Group(node)))
        {

            if(group->onTop != onTop) { if(onTop) ++m_onTopCount; else --m_onTopCount; }
            group->onTop = onTop;
            group->setValue(MapModelState::kProbeVisible, !onTop && group->probeVisible);
        }
    }
    void SetProbeVisible(const IOsgSceneNode* node, bool visible)
    {
        if(auto* group = static_cast<RenderGroup*>(Group(node)))
        {
            group->probeVisible = visible;
            group->setValue(MapModelState::kProbeVisible, visible && !group->onTop);
        }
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

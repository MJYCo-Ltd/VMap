#include "RenderData.h"
#include "RenderNodeRegistry.h"
#include "RenderTopology.h"
#include "RenderMatchIndex.h"
#include "AlwaysOnTopCommands.h"
#include <vsg/state/BindDescriptorSet.h>
#include "PlotChanges.h"
#include <vsg/nodes/Layer.h>
#include "FlashTiming.h"
#include "SceneConstants.h"
#include "EarthLightingTest.h"
#include <Detail/UtcTime.h>
#include <QColor>
#include <Satellite/CoorSys.h>
#include <cmath>
#include <iostream>
#include <new>
#include <stdexcept>
#include <thread>

namespace
{
void Require(bool value, const char* message)
{
    if(!value) throw std::runtime_error(message);
}
void CheckRenderNodes()
{
    IOsgSceneNode first, second;
    const auto identity = first.Id();
    const auto lifetime = first.GetLifetime();
    Require(identity != second.Id(), "private node identities are unique");
    RenderNodeRegistry scene, otherScene;
    const RenderNodeRegistry::Source source{&first, &first, nullptr};
    scene.Synchronize({source, source});
    vsg::ref_ptr<vsg::Group> original(scene.Group(&first));
    Require(original && scene.Group(&first) == original.get(), "DAG consumers reuse one scene node");
    Require(otherScene.Group(&first) != original.get(), "render nodes are isolated by scene");
    // Visibility is deliberately absent from reachability: a hidden or flashed
    // subtree keeps the same instance while its business links remain attached.
    Require(scene.Synchronize({source}).empty() && scene.Find(&first) == original.get(),
            "retained business links preserve render resources");
    struct CountRecords : vsg::Inherit<vsg::Node, CountRecords>
    {
        mutable int records{};
        mutable vsg::dmat4 matrix;
        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override { ++records; matrix = visitor.getState()->modelviewMatrixStack.top(); }
    };
    auto leaf = CountRecords::create();
    original->addChild(leaf);
    auto record = vsg::RecordTraversal::create();
    original->accept(*record);
    Require(leaf->records == 1, "registry groups participate in real VSG RecordTraversal dispatch");
    scene.SetVisible(&first, false);
    original->accept(*record);
    Require(leaf->records == 1 && original->children.size() == 1,
            "hidden local gate suppresses recording while retaining cached children");
    struct Inspect : vsg::ConstVisitor
    {
        int leaves{};
        void apply(const vsg::Node& node) override
        {
            leaves += dynamic_cast<const CountRecords*>(&node) != nullptr;
            node.traverse(*this);
        }
    } inspect;
    original->accept(inspect);
    Require(inspect.leaves == 1, "hidden groups remain visible to compile and inspection traversals");
    scene.SetVisible(&first, true);
    original->accept(*record);
    Require(leaf->records == 2 && scene.Group(&first) == original.get(),
            "show restores recording without replacing its render identity");
    auto sharedParent = vsg::ref_ptr<vsg::Group>(scene.Group(&second));
    sharedParent->addChild(original);
    auto root = vsg::Group::create();
    root->addChild(original);
    root->addChild(sharedParent);
    scene.SetVisible(&second, false);
    root->accept(*record);
    Require(leaf->records == 3, "a hidden parent leaves the other shared path recordable");
    scene.SetVisible(&first, false);
    root->accept(*record);
    Require(leaf->records == 3, "hiding the shared node gates every path");
    scene.SetVisible(&first, true);
    scene.SetVisible(&second, true);
    root->children.erase(root->children.begin());
    root->accept(*record);
    Require(leaf->records == 4, "the remaining shared parent records after another path is detached");
    scene.SetVisible(&second, false);
    root->accept(*record);
    Require(leaf->records == 4, "hiding the last visible path suppresses all recording");
    root = {};
    sharedParent = {};
    Require(scene.Synchronize({}).contains(&first) && !scene.Find(&first),
            "removed nodes release their scene registry and invalidate cache keys");
    Require(original->referenceCount() == 1, "removed group is no longer retained by registry");
    scene.Synchronize({source});
    Require(scene.Group(&first) != original.get(), "reattached nodes rebuild render resources");
    Require(first.Id() == identity && !lifetime.expired(), "detaching preserves business identity and lifetime");
    first.PrepareForRemoval();
    Require(lifetime.expired() && first.Id() == identity, "lifetime expires independently of retained identity");
    Require(!scene.Group(&first) && !otherScene.Find(&first), "retired business nodes cannot recreate render resources");
    Require(scene.Synchronize({source}).contains(&first), "expired nodes invalidate render cache keys");

    alignas(IOsgSceneNode) unsigned char storage[sizeof(IOsgSceneNode)];
    auto* reused = new(storage) IOsgSceneNode;
    const auto oldId = reused->Id();
    const RenderNodeRegistry::Source reusedSource{reused, reused, nullptr};
    scene.Synchronize({reusedSource});
    vsg::ref_ptr<vsg::Group> oldGroup(scene.Group(reused));
    reused->~IOsgSceneNode();
    reused = new(storage) IOsgSceneNode;
    const auto retired = scene.Synchronize({{reused, reused, nullptr}});
    Require(reused->Id() != oldId && retired.contains(reused), "reused addresses invalidate the previous identity");
    Require(scene.Group(reused) != oldGroup.get(), "reused addresses cannot inherit old render resources");
    reused->~IOsgSceneNode();
}
void CheckOnTopInstances()
{
    IOsgSceneNode identity, parentIdentity;
    RenderNodeRegistry registry;
    auto drawable = vsg::ref_ptr<vsg::Group>(registry.Group(&identity));
    auto parent = vsg::ref_ptr<vsg::Group>(registry.Group(&parentIdentity));
    parent->addChild(drawable);
    struct Observe : vsg::Inherit<vsg::Node, Observe>
    {
        struct Draw { vsg::dmat4 matrix; const vsg::StateCommand* descriptor; };
        mutable std::vector<Draw> draws;
        using Inherit::accept;
        void accept(vsg::RecordTraversal& visitor) const override
        {
            auto* state = visitor.getState();
            const auto& descriptors = state->stateStacks[1];
            draws.push_back({state->modelviewMatrixStack.top(), descriptors.empty() ? nullptr : descriptors.top()});
        }
    };
    auto observed = Observe::create();
    drawable->addChild(observed);
    const auto matrixA = vsg::translate(3.0, 4.0, 5.0);
    const auto matrixB = vsg::translate(-7.0, 8.0, 9.0);
    auto firstPath = vsg::MatrixTransform::create(matrixA);
    firstPath->addChild(drawable);
    auto secondPath = vsg::MatrixTransform::create(matrixB);
    secondPath->addChild(parent);
    auto duplicatePath = vsg::MatrixTransform::create(matrixA);
    duplicatePath->addChild(drawable);
    auto overlay = registry.CreateOverlay();
    auto root = vsg::Group::create();
    root->children = {firstPath, secondPath, duplicatePath, overlay};
    auto record = vsg::RecordTraversal::create(vsg::Slots{1, 0});
    auto run = [&]
    {
        observed->draws.clear();
        root->accept(*record);
    };
    int failures = 0;
    auto check = [&](bool value, const char* message)
    {
        if(!value) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
    };
    auto hasTwoMatrices = [&]
    {
        return observed->draws.size() == 2 && observed->draws[0].matrix == matrixA && observed->draws[1].matrix == matrixB;
    };
    registry.SetOnTop(&identity, true);
    run();
    check(hasTwoMatrices(), "on-top retains both transformed instances while identical matrix/state paths record once");
    registry.SetOnTop(&parentIdentity, true);
    run();
    check(hasTwoMatrices(), "nested on-top parents retain distinct child instances and suppress duplicate paths");
    record->traversalMask = MapRendererDetail::kSunShadowMask;
    run();
    check(observed->draws.empty(), "on-top instances are excluded from the actual shadow traversal");
    record->traversalMask = vsg::MASK_ALL;
    registry.SetVisible(&identity, false);
    run();
    check(observed->draws.empty(), "hidden shared on-top node suppresses every instance");
    registry.SetVisible(&identity, true);
    run();
    check(hasTwoMatrices(), "hidden recovery restores both on-top instances");
    registry.SetVisible(&parentIdentity, false);
    run();
    check(observed->draws.size() == 1 && observed->draws.front().matrix == matrixA,
          "a hidden ancestor suppresses only its own transformed instance");
    registry.SetVisible(&parentIdentity, true);

    // The installed VSG default constructor leaves BindDescriptorSet in slot 0.
    // Use its real set-0 constructor, which assigns the descriptor slot 1.
    auto descriptorA = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, nullptr, 0u, static_cast<vsg::DescriptorSet*>(nullptr));
    auto descriptorB = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, nullptr, 0u, static_cast<vsg::DescriptorSet*>(nullptr));
    Require(descriptorA->slot == 1 && descriptorB->slot == 1, "descriptor-state fixture uses the observed slot");
    auto stateA = vsg::StateGroup::create();
    stateA->stateCommands = {descriptorA};
    stateA->addChild(firstPath);
    auto stateB = vsg::StateGroup::create();
    stateB->stateCommands = {descriptorB};
    stateB->addChild(duplicatePath);
    root->children = {stateA, stateB, stateA, overlay};
    run();
    check(observed->draws.size() == 2 && observed->draws[0].matrix == matrixA && observed->draws[1].matrix == matrixA &&
          observed->draws[0].descriptor == descriptorA.get() && observed->draws[1].descriptor == descriptorB.get(),
          "equal transforms with different inherited descriptor state remain distinct on-top draws");

    auto firstLayer = vsg::Layer::create(0, 0.0, firstPath);
    auto secondLayer = vsg::Layer::create(0, 0.0, secondPath);
    record->bins = {vsg::Bin::create(0, vsg::Bin::NO_SORT)};
    root->children = {duplicatePath, firstLayer, secondLayer, overlay};
    run();
    check(hasTwoMatrices(), "Layer-delayed on-top instances retain both matrices and deduplicate the ordinary duplicate path");
    run();
    check(hasTwoMatrices(), "Layer queues preserve both instances without previous-frame draws or transform accumulation");
    record->bins.clear();
    registry.SetOnTop(&identity, false);
    registry.SetOnTop(&parentIdentity, false);
    root->children = {firstPath, secondPath, duplicatePath, overlay};
    run();
    check(observed->draws.size() == 3 && observed->draws[0].matrix == matrixA &&
          observed->draws[1].matrix == matrixB && observed->draws[2].matrix == matrixA,
          "closing on-top restores the original ordinary DAG instance paths and drawing order");
    Require(failures == 0, "on-top instance regression failed");
}

void CheckAbilityRemovalDuringRebuild()
{
    struct Node : ISceneNode, IOsgSceneNode
    {
        Node(): ISceneNode(nullptr) {}
        void VisibleChanged() override {}
    } root, owner, unrelated;
    auto removed = std::make_unique<Node>();
    auto* removedKey = static_cast<ISceneNode*>(removed.get());
    std::unordered_map<ISceneNode*, std::vector<ISceneNode*>> edges;
    edges[&root] = {&owner, removedKey};
    SceneTree::RenderTopology topology;
    SceneTree::RenderMatchIndex index;
    using Kind = SceneTree::MatchKind;
    std::unordered_set<ISceneNode*> flashing{&owner, removedKey};
    auto children = [&](ISceneNode* node) { return edges[node]; };
    auto classify = [&](ISceneNode* node)
    {
        Require(topology.Entries().contains(node), "classification never dereferences a retired identity");
        return flashing.contains(node) ? SceneTree::RenderMatchIndex::Bit(Kind::Ability) : 0u;
    };
    auto key = [](ISceneNode* node) -> const void* { return node; };
    topology.Refresh(1, &root, children);
    index.Update(topology, {}, classify, key);
    SceneTree::RenderMatchIndex::Scope scope(index);
    Require(SceneTree::RenderMatchIndex::Contains(&owner, Kind::Ability), "flash owner initially participates in matching");
    flashing.clear();
    edges[&root] = {&owner, &unrelated};
    removed.reset();
    topology.Refresh(2, &root, children);
    index.Update(topology, {&owner, removedKey}, classify, key);
    const bool restoreSurvivor = SceneTree::RenderMatchIndex::Contains(&owner, Kind::Ability);
    const bool ignoredRetired = !SceneTree::RenderMatchIndex::Contains(removedKey, Kind::Ability);
    index.Update(topology, {}, classify, key);
    Require(ignoredRetired && !SceneTree::RenderMatchIndex::Contains(removedKey, Kind::Ability),
            "same-frame topology removal never keeps an expired flash owner in the recovery plan");
    Require(!SceneTree::RenderMatchIndex::Contains(&owner, Kind::Ability), "restored surviving flash owner exits on the following frame");
    Require(restoreSurvivor, "flash removal plus topology rebuild preserves one recovery pass for the surviving owner");
}

void CheckOnTopCommandRestoration()
{
    auto originalPipeline = vsg::GraphicsPipeline::create();
    auto originalBind = vsg::BindGraphicsPipeline::create(originalPipeline);
    std::unordered_map<const vsg::GraphicsPipeline*, vsg::ref_ptr<vsg::GraphicsPipeline>> variants;
    auto clone = [](const vsg::GraphicsPipeline*) { return vsg::GraphicsPipeline::create(); };
    int failures = 0;
    for(bool multipleSets : {false, true})
        for(bool tintFirst : {false, true})
        {
            vsg::ref_ptr<vsg::StateCommand> originalMaterial, tintedMaterial;
            if(multipleSets)
            {
                originalMaterial = vsg::BindDescriptorSets::create();
                tintedMaterial = vsg::BindDescriptorSets::create();
            }
            else
            {
                originalMaterial = vsg::BindDescriptorSet::create();
                tintedMaterial = vsg::BindDescriptorSet::create();
            }
            auto group = vsg::StateGroup::create();
            group->stateCommands = {originalBind, tintFirst ? tintedMaterial : originalMaterial};
            Require(MapRendererDetail::ApplyAlwaysOnTopCommands(*group, true, variants, clone), "enabling on-top replaces the real pipeline binding");
            Require(group->stateCommands[0] != originalBind, "enabled on-top owns a separate pipeline binding");
            // The material subsystem changes only its descriptor command while
            // the on-top pipeline remains active. Test both tint and restoration.
            const auto latestMaterial = tintFirst ? originalMaterial : tintedMaterial;
            group->stateCommands[1] = latestMaterial;
            Require(MapRendererDetail::ApplyAlwaysOnTopCommands(*group, false, variants, clone), "disabling on-top restores its pipeline binding");
            Require(group->stateCommands[0] == originalBind, "closing on-top recovers the original graphics pipeline");
            if(group->stateCommands[1] != latestMaterial)
            {
                ++failures;
                std::cerr << "FAIL: closing on-top overwrote " << (multipleSets ? "BindDescriptorSets" : "BindDescriptorSet")
                          << " after " << (tintFirst ? "tint restoration" : "tint application") << '\n';
            }
        }
    Require(failures == 0, "on-top command restoration regression failed");
}
void CheckRenderTopology()
{
    struct Node : ISceneNode, IOsgSceneNode
    {
        Node(): ISceneNode(nullptr) {}
        void VisibleChanged() override {}
    } root, branch, foreignRoot;
    std::vector<std::unique_ptr<Node>> instances;
    std::unordered_map<ISceneNode*, std::vector<ISceneNode*>> edges;
    edges[&root].push_back(&branch);
    for(unsigned i = 0; i < 700; ++i)
    {
        instances.push_back(std::make_unique<Node>());
        edges[&root].push_back(instances.back().get());
    }
    auto* shared = instances.back().get();
    edges[&branch].push_back(shared);
    std::size_t reads = 0;
    auto children = [&](ISceneNode* node) { ++reads; return edges[node]; };
    SceneTree::RenderTopology topology, foreign;
    RenderNodeRegistry registry;
    auto synchronize = [&]
    {
        std::vector<RenderNodeRegistry::Source> sources;
        for(const auto& [node, entry] : topology.Entries())
            sources.push_back({entry.internal, node, nullptr});
        return registry.Synchronize(sources);
    };
    std::uint64_t revision = 1;
    Require(topology.Refresh(revision, &root, children), "initial topology builds");
    Require(reads == 702 && topology.Entries().size() == 702, "700 instances and DAG share one visit per identity");
    synchronize();
    vsg::ref_ptr<vsg::Group> original(registry.Group(shared));
    {
        auto attachment = vsg::Group::create();
        auto prefix = vsg::Group::create();
        std::vector<ISceneNode*> ordered{instances[0].get(), instances[1].get()};
        Require(registry.SyncGroup(attachment, ordered, prefix), "initial group attaches prefix and registered children");
        Require(attachment->children.size() == 3 && attachment->children.front() == prefix,
                "keepFirst remains ahead of business children");
        const auto* attachedStorage = attachment->children.data();
        Require(!registry.SyncGroup(attachment, ordered, prefix) && attachment->children.data() == attachedStorage,
                "unchanged attachment retains its existing child array");
        ordered[1] = instances[2].get();
        Require(registry.SyncGroup(attachment, ordered, prefix) && attachment->children[2].get() == registry.Find(instances[2].get()),
                "same-count replacement attaches the new identity");
        std::swap(ordered[0], ordered[1]);
        Require(registry.SyncGroup(attachment, ordered, prefix)
                && attachment->children[1].get() == registry.Find(instances[2].get())
                && attachment->children[2].get() == registry.Find(instances[0].get()),
                "same-count reorder follows business child order");
        Require(registry.SyncGroup(attachment, ordered) && attachment->children.size() == 2,
                "removing keepFirst preserves the business children");
    }
    const auto initialReads = reads;
    const auto* childStorage = topology.Children(&root).data();
    for(unsigned frame = 0; frame < 10; ++frame)
    {
        shared->SetVisible(frame % 2 == 0);
        Require(topology.CanReuse(revision, &root), "unchanged structure uses lock-free reuse decision");
        Require(!topology.Refresh(revision, &root, children), "dynamic visibility leaves topology reusable");
        SceneTree::RenderReadScope scope(topology);
        Require(SceneTree::ChildrenView(&root).data() == childStorage, "frame traversals borrow the same child storage");
    }
    Require(reads == initialReads && topology.Rebuilds() == 1, "stable frames do not read or register the business tree again");
    {
        SceneTree::RenderMatchIndex index;
        using Kind = SceneTree::MatchKind;
        std::unordered_map<ISceneNode*, unsigned> flags;
        flags[shared] = SceneTree::RenderMatchIndex::Bit(Kind::Labels);
        auto classify = [&](ISceneNode* node) { return flags[node]; };
        auto key = [](ISceneNode* node) -> const void* { return node; };
        index.Update(topology, {}, classify, key);
        SceneTree::RenderMatchIndex::Scope scope(index);
        Require(SceneTree::RenderMatchIndex::Children(&root, Kind::Labels).size() == 2 &&
                !SceneTree::RenderMatchIndex::Contains(instances[2].get(), Kind::Labels),
                "label candidates share both DAG paths and prune 699 unrelated static siblings");
        const auto labelRevision = SceneTree::RenderMatchIndex::Revision(Kind::Labels);
        index.Update(topology, {instances[2].get()}, classify, key);
        Require(SceneTree::RenderMatchIndex::Revision(Kind::Labels) == labelRevision,
                "unrelated business changes do not invalidate cached label candidates");
        index.Update(topology, {&branch}, classify, key);
        Require(SceneTree::RenderMatchIndex::Revision(Kind::Labels) != labelRevision,
                "ancestor visibility changes invalidate the shared label candidate cache");
        flags[shared] |= SceneTree::RenderMatchIndex::Bit(Kind::Flat) | SceneTree::RenderMatchIndex::Bit(Kind::Ability);
        index.Update(topology, {shared}, classify, key);
        Require(SceneTree::RenderMatchIndex::Contains(shared, Kind::Flat) && SceneTree::RenderMatchIndex::Contains(shared, Kind::Ability),
                "capability creation updates classified paths without a topology change");
        flags[shared] = SceneTree::RenderMatchIndex::Bit(Kind::Labels);
        index.Update(topology, {shared}, classify, key);
        Require(!SceneTree::RenderMatchIndex::Contains(shared, Kind::Flat) && SceneTree::RenderMatchIndex::Contains(shared, Kind::Ability),
                "capability removal drops flattening but retains one flash restoration pass");
        index.Update(topology, {}, classify, key);
        Require(!SceneTree::RenderMatchIndex::Contains(shared, Kind::Ability),
                "restored flash owners leave the active index on the following frame");
        flags[&branch] = SceneTree::RenderMatchIndex::Bit(Kind::OnTop);
        index.Update(topology, {&branch}, classify, key);
        Require(SceneTree::RenderMatchIndex::Contains(shared, Kind::OnTop) &&
                !SceneTree::RenderMatchIndex::Contains(instances[2].get(), Kind::OnTop),
                "on-top classification includes inherited descendants without ordinary siblings");
    }
    {
        auto unrelated = std::make_unique<Node>();
        unrelated.reset();
        Require(topology.CanReuse(revision, &root) && !topology.Refresh(revision, &root, children) && reads == initialReads,
                "another scene's lifetime retirement does not rebuild this scene");
    }
    SceneTree::PlotMatchPlan plan;
    plan.Reset(topology);
    auto matchCount = [&]
    {
        std::unordered_set<ISceneNode*> matched;
        auto match = [&](auto&& self, ISceneNode* node) -> void
        {
            if(!plan.Contains(node) || !matched.insert(node).second) return;
            for(auto* child : plan.Children(node)) self(self, child);
        };
        match(match, &root);
        return matched.size();
    };
    plan.Begin(true);
    Require(matchCount() == 702, "structure reconciliation matches every reachable identity");
    for(unsigned frame = 0; frame < 10; ++frame)
    {
        plan.Begin();
        plan.Select(&root); // Root visibility remains a polled gate.
        Require(matchCount() == 1 && plan.Children(&root).empty(),
                "700 unchanged static plots are never entered by the real frame plan");
    }
    plan.Begin();
    plan.Select(shared);
    Require(matchCount() == 3 && plan.Children(&root).size() == 2,
            "one changed shared plot selects both DAG paths and no static siblings");
    plan.Select(instances[3].get());
    plan.Select(instances[1].get());
    const auto ordered = plan.Children(&root);
    Require(ordered.size() == 4 && ordered[0] == &branch && ordered[1] == instances[1].get()
            && ordered[2] == instances[3].get() && ordered[3] == shared,
            "out-of-order changes retain business sibling order and model budget priority");
    plan.Begin();
    plan.Select(&branch); // Stand-in for a camera/time-dependent branch.
    Require(matchCount() == 2 && !plan.Contains(shared), "polled group preserves static child pruning");
    plan.Full();
    Require(matchCount() == 702, "inherited visibility or flash transition reconciles every DAG path");
    foreign.Refresh(revision, &foreignRoot, children);
    {
        SceneTree::RenderReadScope scope(topology);
        {
            SceneTree::RenderReadScope other(foreign);
            Require(SceneTree::ChildrenView(&root).empty(), "another scene cannot read this scene's child table");
        }
        Require(SceneTree::ChildrenView(&root).data() == childStorage, "nested scene scope restores its caller");
    }
    edges[&root].pop_back();
    topology.Refresh(++revision, &root, children);
    plan.Reset(topology);
    plan.Begin();
    plan.Select(shared);
    Require(matchCount() == 3 && plan.Children(&root).size() == 1,
            "removing one DAG edge refreshes the selected path without losing the shared child");
    Require(synchronize().empty() && registry.Find(shared) == original.get(), "one DAG parent removal retains shared resources");
    edges[&branch].clear();
    topology.Refresh(++revision, &root, children);
    Require(topology.ChangedParents().contains(&branch), "changed parent invalidates its child attachment");
    Require(synchronize().contains(static_cast<ISceneNode*>(shared)) && !registry.Find(shared), "last parent removal retires registry and cache keys");
    plan.Reset(topology);
    plan.Begin();
    plan.Select(shared);
    Require(matchCount() == 0, "stale change notifications cannot select removed identities");
    Require(original->referenceCount() == 1, "retirement releases registry ownership");
    edges[&branch].push_back(shared);
    topology.Refresh(++revision, &root, children);
    synchronize();
    Require(registry.Group(shared) != original.get(), "reattachment creates fresh render state");
    plan.Reset(topology);
    plan.Begin(true);
    Require(matchCount() == 702, "reattachment rebuilds the complete plot plan");
    const auto beforeExpiry = reads;
    const auto* expiredKey = static_cast<ISceneNode*>(shared);
    instances.back().reset();
    Require(!topology.CanReuse(revision, &root), "expired lifetime invalidates reuse without dereferencing business pointer");
    Require(topology.Refresh(revision, &root, children) && reads == beforeExpiry,
            "expired pointers are pruned using only the existing table");
    Require(topology.Children(&branch).empty() && synchronize().contains(expiredKey),
            "expired leaf detaches and retires its registry entry");
    Require(foreign.Rebuilds() == 1, "local topology changes leave the other scene untouched");
}
void CheckPlotChanges()
{
    SceneTree::PlotChanges scene, foreign;
    auto first = scene.Subscribe(), second = scene.Subscribe(), other = foreign.Subscribe();
    int keys[700]{};
    scene.Publish(&keys[0]);
    scene.Publish(&keys[0]);
    Require(first->Take().size() == 1, "repeated property notifications coalesce by identity");
    Require(second->Take().size() == 1 && other->Take().empty(),
            "each renderer gets its own notifications and scenes are isolated");
    scene.Publish(&keys[1]);
    Require(first->Take().contains(&keys[1]), "publication after drain remains pending for the next frame");
    second->Take();
    std::unordered_set<const void*> observed;
    std::thread producer([&]
    {
        for(auto& key : keys) scene.Publish(&key);
    });
    for(unsigned frame = 0; frame < 8; ++frame)
    {
        const auto changes = first->Take();
        observed.insert(changes.begin(), changes.end());
        std::this_thread::yield();
    }
    producer.join();
    const auto remaining = first->Take();
    observed.insert(remaining.begin(), remaining.end());
    Require(observed.size() == 700 && second->Take().size() == 700,
            "concurrent publication and draining lose no changes for either subscriber");
    Require(other->Take().empty(), "concurrent publication cannot cross scene boundaries");
    first.reset();
    scene.Publish(&keys[0]);
    Require(second->Take().contains(&keys[0]), "expired renderer subscription does not affect a live subscriber");
}
void CheckSharedValues()
{
    Require(VMap::Detail::ToMjd(0) == 40587.0, "Unix epoch MJD");
    Require(VMap::Detail::ToMjd(-86400000) == 40586.0, "pre-epoch MJD");
    Require(VMap::Detail::ToMjd(946728000000LL) == 51544.5, "J2000 noon MJD");
    Require(VMap::Detail::ToMjd(1704067200000LL) == 60310.0, "2024 UTC MJD");
    Require(std::abs(180.0 * VMapConstants::DegToRad - VMapConstants::Pi) < 1e-15, "degree conversion");
    Require(std::abs(VMapConstants::RadToDeg * VMapConstants::DegToRad - 1.0) < 1e-15, "inverse conversion");
    Require(std::abs(std::tan(15.0 * VMapConstants::DegToRad) - VMapConstants::TanHalfFov) < 1e-15, "fixed field of view");
    for(double elapsed : {0.0, 1000000000.0})
    {
        Require(FlashTiming::IsOn(elapsed, 2.0), "flash starts on and retains long-run precision");
        Require(FlashTiming::IsOn(elapsed + 0.249, 2.0), "flash before half-cycle");
        Require(!FlashTiming::IsOn(elapsed + 0.25, 2.0), "flash half-cycle boundary");
        Require(!FlashTiming::IsOn(elapsed + 0.499, 2.0), "flash before full-cycle");
        Require(FlashTiming::IsOn(elapsed + 0.5, 2.0), "flash full-cycle boundary");
    }
    Require(EarthLightingTest::rec709(100.0, 100.0, 100.0) == 100.0, "Rec709 neutral channels");
    Require(EarthLightingTest::rec709(1.0, 0.0, 0.0) == 0.2126 &&
            EarthLightingTest::rec709(0.0, 1.0, 0.0) == 0.7152 &&
            EarthLightingTest::rec709(0.0, 0.0, 1.0) == 0.0722, "Rec709 RGB order");
}
void CheckImages()
{
    using MapRendererDetail::ConvertRgbaImage;
    QImage source(2, 2, QImage::Format_ARGB32);
    source.setPixel(0, 0, qRgba(241, 17, 33, 41));
    source.setPixel(1, 0, qRgba(29, 223, 51, 83));
    source.setPixel(0, 1, qRgba(61, 79, 211, 127));
    source.setPixel(1, 1, qRgba(101, 137, 173, 0));
    for(bool flip : {false, true}) for(bool opaque : {false, true})
    for(auto format : {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB})
    {
        const auto data = ConvertRgbaImage(source, format, flip, opaque);
        Require(data && data->width() == 2 && data->height() == 2, "image dimensions");
        Require(data->properties.format == format, "image format");
        Require(data->properties.dataVariance == vsg::STATIC_DATA, "image variance");
        for(int y = 0; y < 2; ++y) for(int x = 0; x < 2; ++x)
        {
            const QRgb pixel = source.pixel(x, flip ? 1 - y : y);
            const auto actual = (*data)(x, y);
            Require(actual == vsg::ubvec4(qRed(pixel), qGreen(pixel), qBlue(pixel),
                                          opaque ? 255 : qAlpha(pixel)), "RGBA/Y/alpha conversion");
        }
    }
    Require(!ConvertRgbaImage(QImage()), "empty image");
    // Odd RGB888 rows contain padding; conversion must use scan lines.
    QImage padded(1, 2, QImage::Format_RGB888);
    padded.setPixelColor(0, 0, QColor(17, 31, 47));
    padded.setPixelColor(0, 1, QColor(71, 89, 107));
    const auto converted = ConvertRgbaImage(padded);
    Require((*converted)(0, 1) == vsg::ubvec4(71, 89, 107, 255), "padded RGB input");
}
void CheckRotations()
{
    const vsg::dvec3 input(1.37e11, -2.91e10, 4.23e10);
    const Math::CVector vector(input.x, input.y, input.z);
    for(double mjd : {51544.5, 60310.125, 61888.875})
    {
        Math::CVector expected;
        Require(Aerospace::CCoorSys::J20002ECF(mjd, vector, expected), "VersionMath conversion");
        const auto matrix = MapRendererDetail::SkyRotationMatrix(mjd, Math::CMatrix());
        const auto actual = MapRendererDetail::TransformJ2000(input, matrix);
        const vsg::dvec3 reference(expected.GetX(), expected.GetY(), expected.GetZ());
        Require(vsg::length(actual - reference) < 1e-3, "J2000 direction agrees with vector API");
        Require(std::abs(vsg::length(actual) - vsg::length(input)) < 1e-3, "planet distance retained");
        const auto transposed = vector * matrix;
        Require(vsg::length(actual - vsg::dvec3(transposed.GetX(), transposed.GetY(), transposed.GetZ())) > 1e9,
                "asymmetric input detects transposed conversion");
    }
    const double values[3][3] = {{0, -2, 0}, {3, 0, 0}, {0, 0, 4}};
    const Math::CMatrix custom(values, 3, 3);
    const auto selected = MapRendererDetail::SkyRotationMatrix(60310.125, custom);
    Require(MapRendererDetail::TransformJ2000(vsg::dvec3(2, 5, 7), selected) == vsg::dvec3(-10, 6, 28),
            "custom sky matrix overrides Earth rotation");
    Require(MapRendererDetail::TransformJ2000(vsg::dvec3(2, 5, 7), custom) == vsg::dvec3(-10, 6, 28),
            "custom matrix magnitude and orientation");
}
}
int main()
{
    int failures = 0;
    const auto check = [&](auto test)
    {
        try { test(); }
        catch(const std::exception& error) { std::cerr << error.what() << '\n'; ++failures; }
    };
    check(CheckRenderNodes);
    check(CheckRenderTopology);
    check(CheckPlotChanges);
    check(CheckSharedValues);
    check(CheckImages);
    check(CheckRotations);
    check(CheckOnTopInstances);
    check(CheckAbilityRemovalDuringRebuild);
    check(CheckOnTopCommandRestoration);
    if(failures) { std::cerr << failures << " render data check groups failed\n"; return 1; }
    std::cout << "Render data checks passed\n";
    return 0;
}

#include "MapRendererInternal.h"
#include "SceneRuntime.h"
#include "RenderView.h"
#include "FlashTiming.h"
#include "RenderMetadata.h"
#include "SceneTraversal.h"
#include <unordered_map>

namespace MapRendererDetail
{
class DepthOriginalCommands : public vsg::Inherit<vsg::Object, DepthOriginalCommands>
{
public:
    vsg::StateCommands commands;
};

vsg::ref_ptr<vsg::GraphicsPipeline> CloneDepthReadOnlyPipeline(const vsg::GraphicsPipeline* source, bool alwaysOnTop)
{
    if(!source)
    {
        return {};
    }
    auto states = source->pipelineStates;
    bool found = false;
    for(auto& state : states)
    {
        if(auto* depth = state ? state->cast<vsg::DepthStencilState>() : nullptr)
        {
            auto cloned = vsg::DepthStencilState::create(*depth);
            cloned->depthWriteEnable = VK_FALSE;
            if(alwaysOnTop)
            {
                cloned->depthTestEnable = VK_TRUE;
                cloned->depthCompareOp = VK_COMPARE_OP_ALWAYS;
            }
            state = cloned;
            found = true;
        }
    }
    if(!found)
    {
        auto depth = vsg::DepthStencilState::create();
        depth->depthTestEnable = VK_TRUE;
        depth->depthWriteEnable = VK_FALSE;
        if(alwaysOnTop) depth->depthCompareOp = VK_COMPARE_OP_ALWAYS;
        states.push_back(depth);
    }
    return vsg::GraphicsPipeline::create(source->layout, ModelIbl::ForDepthReadOnly(*source), states, source->subpass);
}

class ApplyAlwaysOnTopVisitor : public vsg::Visitor
{
public:
    // Each registry group owns its local drawables. Nested business groups
    // are visited separately, once their inherited state is known.
    std::unordered_map<vsg::Node*, bool> targets;

    void Apply()
    {
        for(const auto& [root, onTop] : targets)
        {
            m_onTop = onTop;
            root->traverse(*this);
        }
    }

    void apply(vsg::StateGroup& group) override
    {
        auto* original = group.getObject<DepthOriginalCommands>(RenderMetadata::DepthOriginal);
        if(m_onTop)
        {
            if(!original)
            {
                auto stored = DepthOriginalCommands::create();
                stored->commands = group.stateCommands;
                group.setObject(RenderMetadata::DepthOriginal, stored);
                for(auto& command : group.stateCommands)
                {
                    if(auto* bind = command ? command->cast<vsg::BindGraphicsPipeline>() : nullptr)
                    {
                        // Tiles share source pipelines. Keep commands local to each
                        // group, but compile one depth variant per source in this visit.
                        auto [entry, inserted] = m_variants.try_emplace(bind->pipeline.get());
                        if(inserted) entry->second = CloneDepthReadOnlyPipeline(bind->pipeline, true);
                        command = vsg::BindGraphicsPipeline::create(entry->second);
                        changed = true;
                    }
                }
            }
        }
        else if(original)
        {
            group.stateCommands = original->commands;
            group.setObject(RenderMetadata::DepthOriginal, {});
            changed = true;
        }
        group.traverse(*this);
    }

    void apply(vsg::Node& node) override
    {
        if(!targets.contains(&node)) node.traverse(*this);
    }

    bool changed{false};

private:
    bool m_onTop{false};
    std::unordered_map<const vsg::GraphicsPipeline*, vsg::ref_ptr<vsg::GraphicsPipeline>> m_variants;
};

class ApplyDepthWriteOffVisitor : public vsg::Visitor
{
public:
    void apply(vsg::StateGroup& group) override
    {
        if(!group.getObject<DepthOriginalCommands>(RenderMetadata::DepthWriteOff))
        {
            auto stored = DepthOriginalCommands::create();
            stored->commands = group.stateCommands;
            group.setObject(RenderMetadata::DepthWriteOff, stored);
            for(auto& command : group.stateCommands)
            {
                if(auto* bind = command ? command->cast<vsg::BindGraphicsPipeline>() : nullptr)
                {
                    command = vsg::BindGraphicsPipeline::create(CloneDepthReadOnlyPipeline(bind->pipeline, false));
                }
            }
        }
        group.traverse(*this);
    }
    void apply(vsg::Node& node) override { node.traverse(*this); }
};

void ApplyDepthWriteOff(vsg::Node* node)
{
    if(!node)
    {
        return;
    }
    ApplyDepthWriteOffVisitor visitor;
    node->accept(visitor);
}
}

using namespace MapRendererDetail;

void VisibilityRenderer::MatchNodeAbilities(ISceneNode* node)
{
    struct MatchNodeAbilitiesVisit;
    SceneTree::Visit<MatchNodeAbilitiesVisit> visit(node);
    if(!visit) return;
    if(!node)
    {
        return;
    }
    auto restorePlot = [this](ISceneNode* target)
    {
        if(auto* osg = dynamic_cast<IOsgSceneNode*>(target))
            m_compileNeeded |= ModelSupport::Restore(m_nodes.Group(osg));
        if(auto* plot = dynamic_cast<CPlotNodeBase*>(target))
        {
            m_plots.RestorePlot(plot);
        }
        else if(auto* osg = dynamic_cast<IOsgSceneNode*>(target))
        {
            ApplyPbrMaterial(m_nodes.Group(osg), SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.08f, 0.55f, false);
            m_compileNeeded = true;
        }
    };
    if(auto* common = node->AsCommonSceneNode())
    {
        if(auto* store = NodeAbilityStore::Of(common))
        {
            if(auto* flash = store->Flash())
            {
                const bool active = flash->IsFlash();
                const int frequency = flash->GetFlashFreq();
                bool flashOn = false;
                if(active)
                {
                    if(frequency <= 0)
                    {
                        flashOn = true;
                    }
                    else
                    {
                        auto start = m_flashStartTime.find(node);
                        const double now = m_frameMonotonicSeconds;
                        if(start == m_flashStartTime.end())
                        {
                            start = m_flashStartTime.emplace(node, now).first;
                        }
                        flashOn = FlashTiming::IsOn(now - start->second, std::min(60, frequency));
                    }
                }
                const int phase = flashOn ? 1 : 0;
                const auto applied = m_appliedFlashPhase.find(node);
                if(applied == m_appliedFlashPhase.end() || applied->second != phase)
                {
                    if(flashOn)
                    {
                        if(auto* osg = dynamic_cast<IOsgSceneNode*>(node))
                        {
                            ApplyPlotTint(m_nodes.Group(osg), flash->GetFlashColor(), 0.05f, 0.45f, true, m_compileNeeded);
                            m_compileNeeded = true;
                        }
                    }
                    else if(applied != m_appliedFlashPhase.end())
                    {
                        restorePlot(node);
                    }
                    m_appliedFlashPhase[node] = phase;
                }
                else if(flashOn)
                {
                    if(auto* osg = dynamic_cast<IOsgSceneNode*>(node))
                    {
                        ApplyPlotTint(m_nodes.Group(osg), flash->GetFlashColor(), 0.05f, 0.45f, true, m_compileNeeded);
                    }
                }
            }
            else if(m_appliedFlashPhase.erase(node) > 0)
            {
                restorePlot(node);
                m_flashStartTime.erase(node);
            }
        }
    }
    for(auto* child : SceneTree::ChildrenView(node)) MatchNodeAbilities(child);
}

void VisibilityRenderer::MatchVisualGroups(ISceneNode* node)
{
    if(!node)
    {
        return;
    }
    std::unordered_set<ISceneNode*> tinted;
    std::unordered_set<ISceneNode*> visited;
    std::function<void(ISceneNode*)> collect = [&](ISceneNode* current)
    {
        if(!current || !visited.insert(current).second)
        {
            return;
        }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current))
        {
            const auto view = visual->ViewPoint();
            const auto eye = visual->PosIsGeo() ? ToEcef(view.stPos) : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
            const double distance = std::max(1000.0, static_cast<double>(view.fDistance));
            vsg::dvec3 look, up;
            VisualLook(view, visual->PosIsGeo(), eye, distance, look, up);
            m_visualDepth.SetLook(eye, look, up, visual->Fovy(), visual->Aspect(),
                                  std::max(1.0, distance * 1.0e-4),
                                  distance + 2.0 * GeoMath::SemiMajorAxis());
            for(auto* child : SceneTree::ChildrenView(current))
            {
                vsg::dvec3 target;
                bool haveTarget = false;
                if(auto* point = dynamic_cast<CMapPointImpl*>(child); point && point->DrawPoint() && point->DrawPoint()->GetCount() > 0)
                {
                    target = ToEcef(point->DrawPoint()->Position());
                    haveTarget = true;
                }
                else if(auto* drawPoint = dynamic_cast<CPointImpl*>(child); drawPoint && drawPoint->GetCount() > 0)
                {
                    target = ToEcef(drawPoint->Position());
                    haveTarget = true;
                }
                else if(auto* location = dynamic_cast<CMapLocationImpl*>(child))
                {
                    target = ToEcef(location->GeoPos());
                    haveTarget = true;
                }
                else
                {
                    haveTarget = m_camera.TrackCenter(child, target);
                }
                if(!haveTarget)
                {
                    continue;
                }
                const auto delta = target - eye;
                const double range = vsg::length(delta);
                bool visible = range > 1.0;
                if(visible)
                {
                    const auto found = m_visualDepthMaps.find(visual);
                    if(found != m_visualDepthMaps.end() && found->second.size() == VisualDepthPass::kSize * VisualDepthPass::kSize)
                    {
                        float depth = 0.0f;
                        float u = 0.0f;
                        float v = 0.0f;
                        if(!m_visualDepth.Sample(target, depth, u, v))
                        {
                            visible = false;
                        }
                        else
                        {
                            const int px = std::clamp(static_cast<int>(u * VisualDepthPass::kSize), 0, static_cast<int>(VisualDepthPass::kSize) - 1);
                            const int py = std::clamp(static_cast<int>(v * VisualDepthPass::kSize), 0, static_cast<int>(VisualDepthPass::kSize) - 1);
                            const float sceneDepth = found->second[static_cast<std::size_t>(py) * VisualDepthPass::kSize + static_cast<std::size_t>(px)];
                            visible = depth + std::max(1.0e-7f, sceneDepth * 0.02f) >= sceneDepth;
                        }
                    }
                    else
                    {
                        auto hit = GeoMath::IntersectEllipsoid(eye, vsg::normalize(delta));
                        visible = !hit || range <= vsg::length(*hit - eye) + 25.0;
                    }
                }
                const SceneColor color = visible ? SceneColor(0.1f, 0.95f, 0.2f, 1.0f) : SceneColor(0.95f, 0.15f, 0.1f, 1.0f);
                if(auto* osg = dynamic_cast<IOsgSceneNode*>(child))
                {
                    ApplyPlotTint(m_nodes.Group(osg), color, 0.05f, 0.45f, true, m_compileNeeded);
                    tinted.insert(child);
                }
                if(auto* point = dynamic_cast<CMapPointImpl*>(child); point && point->DrawPoint())
                {
                    if(auto* osg = dynamic_cast<IOsgSceneNode*>(point->DrawPoint()))
                    {
                        ApplyPlotTint(m_nodes.Group(osg), color, 0.05f, 0.45f, true, m_compileNeeded);
                        tinted.insert(point->DrawPoint());
                    }
                }
                m_appliedVisualTint[child] = visible ? 1 : 0;
            }
        }
        for(auto* child : SceneTree::ChildrenView(current)) collect(child);
    };
    collect(node);
    for(auto it = m_appliedVisualTint.begin(); it != m_appliedVisualTint.end();)
    {
        if(tinted.find(it->first) == tinted.end())
        {
            if(auto* osg = dynamic_cast<IOsgSceneNode*>(it->first))
                m_compileNeeded |= ModelSupport::Restore(m_nodes.Group(osg));
            if(auto* point = dynamic_cast<CMapPointImpl*>(it->first); point && point->DrawPoint())
            {
                auto* plot = point->DrawPoint();
                m_plots.RestorePlot(plot);
            }
            else if(auto* plot = dynamic_cast<CPlotNodeBase*>(it->first))
            {
                m_plots.RestorePlot(plot);
            }
            it = m_appliedVisualTint.erase(it);
        }
        else
        {
            ++it;
        }
    }
}


void VisibilityRenderer::MatchAlwaysOnTop(ISceneNode* node, bool inherited)
{
    ApplyAlwaysOnTopVisitor visitor;
    // Reset the projection for all retained groups, including currently hidden
    // paths. Only a visible on-top path may promote a shared descendant.
    for(const auto& [current, visible] : m_plots.LocalVisibility())
        if(auto* group = m_nodes.Group(dynamic_cast<IOsgSceneNode*>(current))) visitor.targets[group] = false;
    const auto collect = [&](const auto& self, ISceneNode* current, bool onTop) -> void
    {
        if(!current || !m_plots.LocalVisible(current)) return;
        if(auto* common = current->AsCommonSceneNode()) onTop = onTop || common->IsAlwasOnTop();
        struct MatchAlwaysOnTopVisit;
        SceneTree::Visit<MatchAlwaysOnTopVisit> visit(current, onTop);
        if(!visit) return;
        // A shared child may still be promoted by another path. Recompute
        // every frame so detaching the last on-top parent restores its commands.
        if(auto* group = m_nodes.Group(dynamic_cast<IOsgSceneNode*>(current)))
            visitor.targets[group] = onTop;
        for(auto* child : SceneTree::ChildrenView(current)) self(self, child, onTop);
    };
    collect(collect, node, inherited);
    visitor.Apply();
    m_compileNeeded |= visitor.changed;
}

void VisibilityRenderer::CollectAlwaysOnTop(ISceneNode* node, bool inherited)
{
    if(!node || !m_onTopRoot || !m_plots.LocalVisible(node))
    {
        return;
    }
    bool onTop = inherited;
    if(auto* common = node->AsCommonSceneNode())
    {
        onTop = onTop || common->IsAlwasOnTop();
    }
    struct CollectAlwaysOnTopVisit;
    SceneTree::Visit<CollectAlwaysOnTopVisit> visit(node, onTop);
    if(!visit) return;
    if(onTop && !inherited)
    {
        if(auto* osg = dynamic_cast<IOsgSceneNode*>(node))
        {
            if(auto* real = m_nodes.Group(osg))
            {
                m_onTopRoot->addChild(vsg::ref_ptr<vsg::Node>(real));
            }
        }
        return;
    }
    for(auto* child : SceneTree::ChildrenView(node)) CollectAlwaysOnTop(child, onTop);
}

void VisibilityRenderer::SyncAlwaysOnTopOverlay(ISceneNode* root, vsg::Group& sceneRoot)
{
    if(!m_onTopRoot)
    {
        return;
    }
    vsg::Group::Children previous = m_onTopRoot->children;
    m_onTopRoot->children.clear();
    CollectAlwaysOnTop(root, false);
    auto& roots = sceneRoot.children;
    if(roots.empty() || roots.back() != m_onTopRoot)
    {
        roots.erase(std::remove(roots.begin(), roots.end(), m_onTopRoot), roots.end());
        roots.push_back(m_onTopRoot);
        m_compileNeeded = true;
    }
    if(previous != m_onTopRoot->children)
    {
        m_compileNeeded = true;
    }
}

bool VisibilityRenderer::EnsureVisualDepth(vsg::Window* window, vsg::Viewer* viewer, vsg::Node* scene)
{
    if(m_visualDepthInitialization != VisualDepthInitialization::Pending)
    {
        return m_visualDepthInitialization == VisualDepthInitialization::Prepared;
    }
    // This pass owns its geometry, attachments, transfers and readback fence.
    // Prepared means resources and pipelines exist; Ready() additionally needs
    // depth samples, so it cannot be used to decide whether Setup is necessary.
    m_visualDepthInitialization = VisualDepthInitialization::Failed;
    try
    {
        // RecordAndSubmitTask construction temporarily sets Device::transferTask.
        std::unique_lock gate(SceneRuntime::DeviceGate());
        if(window && viewer && scene && m_visualDepth.Setup(vsg::ref_ptr<vsg::Window>(window), vsg::ref_ptr<vsg::Node>(scene)) && m_visualDepth.Compile(viewer))
        {
            m_visualDepthInitialization = VisualDepthInitialization::Prepared;
            qInfo() << "Visual depth initialized on demand:" << VisualDepthPass::kSize << "x" << VisualDepthPass::kSize;
            return true;
        }
    }
    catch(const std::exception& error)
    {
        qWarning() << "Visual depth initialization failed:" << error.what();
    }
    // Do not allocate/compile again every frame after the same failure. A new
    // renderer owns a new initialization attempt; visibility falls back to Earth.
    qWarning() << "Visual depth unavailable; using ellipsoid visibility";
    return false;
}

void VisibilityRenderer::CaptureVisualDepths(ISceneNode* root, vsg::Window* window, vsg::Viewer* viewer, vsg::Node* depthScene)
{
    if(!root)
    {
        return;
    }
    std::unordered_set<ISceneNode*> visited;
    std::function<void(ISceneNode*)> collect = [&](ISceneNode* current)
    {
        if(!current || !visited.insert(current).second)
        {
            return;
        }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current))
        {
            // Only this group's children consume its depth map. Added children are
            // picked up on the next traversal without disabling capture permanently.
            if(SceneTree::ChildrenView(visual).empty())
            {
                m_visualDepthMaps.erase(visual);
                return;
            }
            if(!EnsureVisualDepth(window, viewer, depthScene))
            {
                m_visualDepthMaps.erase(visual);
                return;
            }
            const auto view = visual->ViewPoint();
            const auto eye = visual->PosIsGeo()
                ? GeoMath::GeodeticToEcef(view.stPos.dX, view.stPos.dY, view.stPos.dZ)
                : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
            const double distance = std::max(1000.0, static_cast<double>(view.fDistance));
            vsg::dvec3 look, up;
            VisualLook(view, visual->PosIsGeo(), eye, distance, look, up);
            m_visualDepth.SetLook(eye, look, up, visual->Fovy(), visual->Aspect(),
                                  std::max(1.0, distance * 1.0e-4),
                                  distance + 2.0 * GeoMath::SemiMajorAxis());
            if(m_visualDepth.Capture())
            {
                m_visualDepthMaps[visual] = m_visualDepth.Depth();
            }
            else
            {
                m_visualDepthMaps.erase(visual);
            }
        }
        for(auto* child : SceneTree::ChildrenView(current)) collect(child);
    };
    collect(root);
}

void VisibilityRenderer::Setup(vsg::Group& sceneRoot, vsg::Switch& colorOnly)
{
    m_flatRoot = vsg::Group::create();
    sceneRoot.addChild(m_flatRoot);
    m_onTopRoot = vsg::Group::create();
    colorOnly.addChild(kColorOnlyMask, m_onTopRoot);
}

void VisibilityRenderer::MatchAbilities(ISceneNode* root, double frameSeconds)
{
    m_frameMonotonicSeconds = frameSeconds;
    MatchNodeAbilities(root);
    MatchVisualGroups(root);
}

void VisibilityRenderer::Retire(const std::unordered_set<const void*>& retired)
{
    std::erase_if(m_appliedFlashPhase, [&](const auto& item) { return retired.contains(item.first); });
    std::erase_if(m_flashStartTime, [&](const auto& item) { return retired.contains(item.first); });
    std::erase_if(m_appliedVisualTint, [&](const auto& item) { return retired.contains(item.first); });
    std::erase_if(m_visualDepthMaps, [&](const auto& item) { return retired.contains(item.first); });
}

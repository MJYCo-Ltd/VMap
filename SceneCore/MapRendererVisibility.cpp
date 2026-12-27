#include "MapRendererInternal.h"
#include "SceneRuntime.h"
#include "RenderView.h"
#include "FlashTiming.h"
#include "RenderMetadata.h"
#include "AlwaysOnTopCommands.h"
#include "SceneTraversal.h"
#include <unordered_map>

namespace MapRendererDetail
{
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
        changed |= ApplyAlwaysOnTopCommands(group, m_onTop, m_variants,
            [](const vsg::GraphicsPipeline* source) { return CloneDepthReadOnlyPipeline(source, true); });
        group.traverse(*this);
    }

    void apply(vsg::Node& node) override
    {
        if(!RenderNodeRegistry::IsBusinessGroup(&node)) node.traverse(*this);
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
    if(!SceneTree::RenderMatchIndex::Contains(node, SceneTree::MatchKind::Ability)) return;
    SceneTree::Visit<MatchNodeAbilitiesVisit> visit(node);
    if(!visit) return;
    if(!node)
    {
        return;
    }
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
                        m_plots.RestorePlot(dynamic_cast<IOsgSceneNode*>(node));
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
                m_plots.RestorePlot(dynamic_cast<IOsgSceneNode*>(node));
                m_flashStartTime.erase(node);
            }
        }
    }
    for(auto* child : SceneTree::RenderMatchIndex::Children(node, SceneTree::MatchKind::Ability)) MatchNodeAbilities(child);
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
        if(!current || !SceneTree::RenderMatchIndex::Contains(current, SceneTree::MatchKind::Visual) || !visited.insert(current).second)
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
        for(auto* child : SceneTree::RenderMatchIndex::Children(current, SceneTree::MatchKind::Visual)) collect(child);
    };
    collect(node);
    for(auto it = m_appliedVisualTint.begin(); it != m_appliedVisualTint.end();)
    {
        if(tinted.find(it->first) == tinted.end())
        {
            // The registry group includes proxy DrawPoint nodes and nested
            // business groups; one restoration call covers the actual subtree.
            m_plots.RestorePlot(dynamic_cast<IOsgSceneNode*>(it->first));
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
    const auto revision = SceneTree::RenderMatchIndex::Revision(SceneTree::MatchKind::OnTop);
    if(m_onTopReady && revision == m_onTopRevision && !m_compileNeeded) return;
    m_onTopReady = true;
    m_onTopRevision = revision;
    ApplyAlwaysOnTopVisitor visitor;
    for(auto* previous : m_onTopNodes)
        if(auto* group = m_nodes.Group(dynamic_cast<IOsgSceneNode*>(previous))) visitor.targets[group] = false;
    std::unordered_set<ISceneNode*> promoted;
    const auto collect = [&](const auto& self, ISceneNode* current, bool onTop) -> void
    {
        if(!current || !SceneTree::RenderMatchIndex::Contains(current, SceneTree::MatchKind::OnTop) ||
           !m_plots.LocalVisible(current)) return;
        if(auto* common = current->AsCommonSceneNode()) onTop = onTop || common->IsAlwasOnTop();
        struct MatchAlwaysOnTopVisit;
        SceneTree::Visit<MatchAlwaysOnTopVisit> visit(current, onTop);
        if(!visit) return;
        if(onTop)
        {
            promoted.insert(current);
            if(auto* group = m_nodes.Group(dynamic_cast<IOsgSceneNode*>(current))) visitor.targets[group] = true;
        }
        for(auto* child : SceneTree::RenderMatchIndex::Children(current, SceneTree::MatchKind::OnTop)) self(self, child, onTop);
    };
    collect(collect, node, inherited);
    for(auto* previous : m_onTopNodes)
        if(!promoted.contains(previous)) m_nodes.SetOnTop(dynamic_cast<IOsgSceneNode*>(previous), false);
    for(auto* current : promoted) m_nodes.SetOnTop(dynamic_cast<IOsgSceneNode*>(current), true);
    m_onTopNodes = std::move(promoted);
    visitor.Apply();
    m_compileNeeded |= visitor.changed;
}

void VisibilityRenderer::SyncAlwaysOnTopOverlay(ISceneNode*, vsg::Group& sceneRoot)
{
    if(!m_onTopRoot) return;
    auto& roots = sceneRoot.children;
    if(roots.empty() || roots.back() != m_onTopRoot)
    {
        std::erase(roots, m_onTopRoot);
        roots.push_back(m_onTopRoot);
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
        if(!current || !SceneTree::RenderMatchIndex::Contains(current, SceneTree::MatchKind::Visual) || !visited.insert(current).second)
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
        for(auto* child : SceneTree::RenderMatchIndex::Children(current, SceneTree::MatchKind::Visual)) collect(child);
    };
    collect(root);
}

void VisibilityRenderer::Setup(vsg::Group& sceneRoot, vsg::Switch&)
{
    m_flatRoot = vsg::Group::create();
    sceneRoot.addChild(m_flatRoot);
    m_onTopRoot = m_nodes.CreateOverlay();
}

void VisibilityRenderer::MatchAbilities(ISceneNode* root, double frameSeconds)
{
    m_frameMonotonicSeconds = frameSeconds;
    MatchNodeAbilities(root);
    MatchVisualGroups(root);
}

void VisibilityRenderer::Retire(const std::unordered_set<const void*>& retired)
{
    std::erase_if(m_onTopNodes, [&](auto* node) { return retired.contains(node); });
    std::erase_if(m_appliedFlashPhase, [&](const auto& item) { return retired.contains(item.first); });
    std::erase_if(m_flashStartTime, [&](const auto& item) { return retired.contains(item.first); });
    std::erase_if(m_appliedVisualTint, [&](const auto& item) { return retired.contains(item.first); });
    std::erase_if(m_visualDepthMaps, [&](const auto& item) { return retired.contains(item.first); });
}

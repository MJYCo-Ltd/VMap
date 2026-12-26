#include "MapRendererInternal.h"
#include "RenderView.h"
#include "FlashTiming.h"
#include "RenderMetadata.h"
#include "SceneTraversal.h"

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
    explicit ApplyAlwaysOnTopVisitor(bool onTop):
        m_onTop(onTop)
    {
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
                        command = vsg::BindGraphicsPipeline::create(CloneDepthReadOnlyPipeline(bind->pipeline, true));
                        changed = true;
                        ++pipelines;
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
        node.traverse(*this);
    }

    bool changed{false};
    int pipelines{0};

private:
    bool m_onTop{false};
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

void MapRenderer::ApplyAlwaysOnTop(vsg::Node* node, bool onTop)
{
    if(!node)
    {
        return;
    }
    ApplyAlwaysOnTopVisitor visitor(onTop);
    node->accept(visitor);
    if(visitor.changed)
    {
        m_compileNeeded = true;
    }
}

void MapRenderer::MatchNodeAbilities(ISceneNode* node)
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
            m_compileNeeded |= ModelSupport::Restore(osg->GetRealNode());
        if(auto* plot = dynamic_cast<CPlotNodeBase*>(target))
        {
            m_appliedPlotRevision.erase(plot);
            RebuildPlot(plot);
            m_appliedPlotRevision[plot] = plot->Revision();
            m_compileNeeded = true;
        }
        else if(auto* osg = dynamic_cast<IOsgSceneNode*>(target))
        {
            ApplyPbrMaterial(osg->GetRealNode(), SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.08f, 0.55f, false);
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
                            ApplyPlotTint(osg->GetRealNode(), flash->GetFlashColor(), 0.05f, 0.45f, true, m_compileNeeded);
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
                        ApplyPlotTint(osg->GetRealNode(), flash->GetFlashColor(), 0.05f, 0.45f, true, m_compileNeeded);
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
    for(auto* child : SceneTree::Children(node)) MatchNodeAbilities(child);
}

void MapRenderer::MatchVisualGroups(ISceneNode* node)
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
            for(auto* child : SceneTree::Children(current))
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
                    haveTarget = TrackCenter(child, target);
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
                    ApplyPlotTint(osg->GetRealNode(), color, 0.05f, 0.45f, true, m_compileNeeded);
                    tinted.insert(child);
                }
                if(auto* point = dynamic_cast<CMapPointImpl*>(child); point && point->DrawPoint())
                {
                    if(auto* osg = dynamic_cast<IOsgSceneNode*>(point->DrawPoint()))
                    {
                        ApplyPlotTint(osg->GetRealNode(), color, 0.05f, 0.45f, true, m_compileNeeded);
                        tinted.insert(point->DrawPoint());
                    }
                }
                m_appliedVisualTint[child] = visible ? 1 : 0;
            }
        }
        for(auto* child : SceneTree::Children(current)) collect(child);
    };
    collect(node);
    for(auto it = m_appliedVisualTint.begin(); it != m_appliedVisualTint.end();)
    {
        if(tinted.find(it->first) == tinted.end())
        {
            if(auto* osg = dynamic_cast<IOsgSceneNode*>(it->first))
                m_compileNeeded |= ModelSupport::Restore(osg->GetRealNode());
            if(auto* point = dynamic_cast<CMapPointImpl*>(it->first); point && point->DrawPoint())
            {
                auto* plot = point->DrawPoint();
                m_appliedPlotRevision.erase(plot);
                RebuildPlot(plot);
                m_appliedPlotRevision[plot] = plot->Revision();
                m_compileNeeded = true;
            }
            else if(auto* plot = dynamic_cast<CPlotNodeBase*>(it->first))
            {
                m_appliedPlotRevision.erase(plot);
                RebuildPlot(plot);
                m_appliedPlotRevision[plot] = plot->Revision();
                m_compileNeeded = true;
            }
            it = m_appliedVisualTint.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void MapRenderer::MatchCameraClip(ISceneNode* node, double& nearest, double& farthest)
{
    struct MatchCameraClipVisit;
    SceneTree::Visit<MatchCameraClipVisit> visit(node);
    if(!visit) return;
    if(!node || !m_camera)
    {
        return;
    }
    if(auto* cameraGroup = dynamic_cast<CCameraGroupImpl*>(node))
    {
        cameraGroup->Init();
        if(auto* real = cameraGroup->GetRealNode())
        {
            vsg::ComputeBounds bounds;
            real->accept(bounds);
            if(bounds.bounds.valid())
            {
                if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
                {
                    const auto eye = lookAt->eye;
                    const vsg::dvec3 corners[8] = {
                        {bounds.bounds.min.x, bounds.bounds.min.y, bounds.bounds.min.z},
                        {bounds.bounds.min.x, bounds.bounds.min.y, bounds.bounds.max.z},
                        {bounds.bounds.min.x, bounds.bounds.max.y, bounds.bounds.min.z},
                        {bounds.bounds.min.x, bounds.bounds.max.y, bounds.bounds.max.z},
                        {bounds.bounds.max.x, bounds.bounds.min.y, bounds.bounds.min.z},
                        {bounds.bounds.max.x, bounds.bounds.min.y, bounds.bounds.max.z},
                        {bounds.bounds.max.x, bounds.bounds.max.y, bounds.bounds.min.z},
                        {bounds.bounds.max.x, bounds.bounds.max.y, bounds.bounds.max.z}
                    };
                    for(const auto& corner : corners)
                    {
                        const double distance = vsg::length(corner - eye);
                        nearest = std::min(nearest, distance);
                        farthest = std::max(farthest, distance);
                    }
                }
            }
        }
    }
    for(auto* child : SceneTree::Children(node)) MatchCameraClip(child, nearest, farthest);
}

void MapRenderer::MatchAlwaysOnTop(ISceneNode* node, bool inherited)
{
    if(!node)
    {
        return;
    }
    bool onTop = inherited;
    if(auto* common = node->AsCommonSceneNode())
    {
        onTop = onTop || common->IsAlwasOnTop();
    }
    struct MatchAlwaysOnTopVisit;
    SceneTree::Visit<MatchAlwaysOnTopVisit> visit(node, onTop);
    if(!visit) return;
    if(auto* osg = dynamic_cast<IOsgSceneNode*>(node))
    {
        osg->Init();
        ApplyAlwaysOnTop(osg->GetRealNode(), onTop);
    }
    for(auto* child : SceneTree::Children(node)) MatchAlwaysOnTop(child, onTop);
}

void MapRenderer::CollectAlwaysOnTop(ISceneNode* node, bool inherited)
{
    if(!node || !m_onTopRoot)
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
            osg->Init();
            if(auto* real = osg->GetRealNode())
            {
                m_onTopRoot->addChild(vsg::ref_ptr<vsg::Node>(real));
            }
        }
        return;
    }
    for(auto* child : SceneTree::Children(node)) CollectAlwaysOnTop(child, onTop);
}

void MapRenderer::SyncAlwaysOnTopOverlay()
{
    if(!m_sceneRoot || !m_onTopRoot)
    {
        return;
    }
    vsg::Group::Children previous = m_onTopRoot->children;
    m_onTopRoot->children.clear();
    if(m_scene && m_scene->userRoot())
    {
        CollectAlwaysOnTop(m_scene->userRoot(), false);
    }
    else if(m_scene && m_scene->mapImpl())
    {
        CollectAlwaysOnTop(m_scene->mapImpl(), false);
    }
    auto& roots = m_sceneRoot->children;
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

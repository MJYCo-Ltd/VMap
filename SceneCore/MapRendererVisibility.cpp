#include "MapRendererInternal.h"

namespace MapRendererDetail
{
class DepthOriginalCommands : public vsg::Inherit<vsg::Object, DepthOriginalCommands>
{
public:
    vsg::StateCommands commands;
};

vsg::ref_ptr<vsg::GraphicsPipeline> CloneDepthOffPipeline(const vsg::GraphicsPipeline* source)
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
            cloned->depthTestEnable = VK_TRUE;
            cloned->depthWriteEnable = VK_FALSE;
            cloned->depthCompareOp = VK_COMPARE_OP_ALWAYS;
            state = cloned;
            found = true;
        }
    }
    if(!found)
    {
        auto depth = vsg::DepthStencilState::create();
        depth->depthTestEnable = VK_TRUE;
        depth->depthWriteEnable = VK_FALSE;
        depth->depthCompareOp = VK_COMPARE_OP_ALWAYS;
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
        auto* original = group.getObject<DepthOriginalCommands>("vmapDepthOriginal");
        if(m_onTop)
        {
            if(!original)
            {
                auto stored = DepthOriginalCommands::create();
                stored->commands = group.stateCommands;
                group.setObject("vmapDepthOriginal", stored);
                for(auto& command : group.stateCommands)
                {
                    if(auto* bind = command ? command->cast<vsg::BindGraphicsPipeline>() : nullptr)
                    {
                        command = vsg::BindGraphicsPipeline::create(CloneDepthOffPipeline(bind->pipeline));
                        changed = true;
                        ++pipelines;
                    }
                }
            }
        }
        else if(original)
        {
            group.stateCommands = original->commands;
            group.setObject("vmapDepthOriginal", {});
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

vsg::ref_ptr<vsg::GraphicsPipeline> CloneDepthWriteOffPipeline(const vsg::GraphicsPipeline* source)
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
            state = cloned;
            found = true;
        }
    }
    if(!found)
    {
        auto depth = vsg::DepthStencilState::create();
        depth->depthTestEnable = VK_TRUE;
        depth->depthWriteEnable = VK_FALSE;
        states.push_back(depth);
    }
    return vsg::GraphicsPipeline::create(source->layout, ModelIbl::ForDepthReadOnly(*source), states, source->subpass);
}

class ApplyDepthWriteOffVisitor : public vsg::Visitor
{
public:
    void apply(vsg::StateGroup& group) override
    {
        if(!group.getObject<DepthOriginalCommands>("vmapDepthWriteOff"))
        {
            auto stored = DepthOriginalCommands::create();
            stored->commands = group.stateCommands;
            group.setObject("vmapDepthWriteOff", stored);
            for(auto& command : group.stateCommands)
            {
                if(auto* bind = command ? command->cast<vsg::BindGraphicsPipeline>() : nullptr)
                {
                    command = vsg::BindGraphicsPipeline::create(CloneDepthWriteOffPipeline(bind->pipeline));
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
                        const float now = std::chrono::duration<float>(std::chrono::steady_clock::now().time_since_epoch()).count();
                        if(start == m_flashStartTime.end())
                        {
                            start = m_flashStartTime.emplace(node, now).first;
                        }
                        const float interval = 1.0f / static_cast<float>(std::min(60, frequency));
                        const float duration = 0.5f * interval;
                        flashOn = std::fmod(now - start->second, interval) < duration;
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
    auto matchChildren = [this](const std::vector<ISceneNode*>& children)
    {
        for(auto* child : children)
        {
            MatchNodeAbilities(child);
        }
    };
    if(auto* mapNode = dynamic_cast<CMapImpl*>(node)) { matchChildren(mapNode->Snapshot().children); return; }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node)) { matchChildren(group->Children()); return; }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node)) { matchChildren(flash->Children()); return; }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node)) { matchChildren(scale->Children()); return; }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node)) { matchChildren(lod->Children()); return; }
    if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node)) { matchChildren(camera->Children()); return; }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node)) { matchChildren(attitude->Children()); return; }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node)) { matchChildren(screen->Children()); return; }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node)) { matchChildren(visual->Children()); return; }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node)) { matchChildren(satellite->Children()); return; }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node)) { matchChildren(env->Children()); return; }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node)) { MatchNodeAbilities(location->SceneNode()); }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node)) { MatchNodeAbilities(point->DrawPoint()); }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node)) { MatchNodeAbilities(line->DrawLine()); }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node)) { MatchNodeAbilities(polygon->DrawPolygon()); }
    if(auto* polygon3d = dynamic_cast<CMapPolygon3DImpl*>(node)) { MatchNodeAbilities(polygon3d->DrawPolygon()); }
}

void MapRenderer::MatchVisualGroups(ISceneNode* node)
{
    if(!node)
    {
        return;
    }
    std::unordered_set<ISceneNode*> tinted;
    std::function<void(ISceneNode*)> collect = [&](ISceneNode* current)
    {
        if(!current)
        {
            return;
        }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current))
        {
            const auto view = visual->ViewPoint();
            const auto eye = visual->PosIsGeo() ? ToEcef(view.stPos) : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
            const double distance = std::max(1000.0, static_cast<double>(view.fDistance));
            constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
            vsg::dvec3 look = eye;
            vsg::dvec3 up(0.0, 0.0, 1.0);
            auto polar = Math::CVecMat::VecPolar((90.0 - view.fAzimuth) * kDeg2Rad, view.fElev * kDeg2Rad, distance);
            if(!polar)
            {
                polar = Math::CVector(0.0, 0.0, distance);
            }
            if(visual->PosIsGeo())
            {
                const auto local = GeoMath::LocalToWorldMatrix(view.stPos.dX, view.stPos.dY, eye);
                const vsg::dvec3 offset(
                    local[0][0] * polar.GetX() + local[1][0] * polar.GetY() + local[2][0] * polar.GetZ(),
                    local[0][1] * polar.GetX() + local[1][1] * polar.GetY() + local[2][1] * polar.GetZ(),
                    local[0][2] * polar.GetX() + local[1][2] * polar.GetY() + local[2][2] * polar.GetZ());
                look = eye + offset;
                up = vsg::dvec3(local[2][0], local[2][1], local[2][2]);
            }
            else
            {
                look = eye + vsg::dvec3(polar.GetX(), polar.GetY(), polar.GetZ());
            }
            m_visualDepth.SetLook(eye, look, up, visual->Fovy(), visual->Aspect(),
                                  std::max(1.0, distance * 1.0e-4),
                                  distance + 2.0 * GeoMath::SemiMajorAxis());
            for(auto* child : visual->Children())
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
        if(auto* mapNode = dynamic_cast<CMapImpl*>(current)) { for(auto* child : mapNode->Snapshot().children) collect(child); }
        if(auto* group = dynamic_cast<CSceneGroupImpl*>(current)) { for(auto* child : group->Children()) collect(child); }
        if(auto* flash = dynamic_cast<CFlashGroupImpl*>(current)) { for(auto* child : flash->Children()) collect(child); }
        if(auto* scale = dynamic_cast<CScaleGroupImpl*>(current)) { for(auto* child : scale->Children()) collect(child); }
        if(auto* lod = dynamic_cast<CLodGroupImpl*>(current)) { for(auto* child : lod->Children()) collect(child); }
        if(auto* camera = dynamic_cast<CCameraGroupImpl*>(current)) { for(auto* child : camera->Children()) collect(child); }
        if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(current)) { for(auto* child : attitude->Children()) collect(child); }
        if(auto* screen = dynamic_cast<CScreenGroupImpl*>(current)) { for(auto* child : screen->Children()) collect(child); }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current)) { for(auto* child : visual->Children()) collect(child); }
        if(auto* satellite = dynamic_cast<CSatelliteImpl*>(current)) { for(auto* child : satellite->Children()) collect(child); }
        if(auto* env = dynamic_cast<CSpaceEnvImpl*>(current)) { for(auto* child : env->Children()) collect(child); }
        if(auto* location = dynamic_cast<CMapLocationImpl*>(current)) { collect(location->SceneNode()); }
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
        for(auto* child : cameraGroup->Children())
        {
            MatchCameraClip(child, nearest, farthest);
        }
        return;
    }
    if(auto* mapNode = dynamic_cast<CMapImpl*>(node)) { for(auto* child : mapNode->Snapshot().children) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node)) { for(auto* child : group->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node)) { for(auto* child : flash->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node)) { for(auto* child : scale->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node)) { for(auto* child : lod->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node)) { for(auto* child : attitude->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node)) { for(auto* child : screen->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node)) { for(auto* child : visual->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node)) { for(auto* child : satellite->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node)) { for(auto* child : env->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node)) { MatchCameraClip(location->SceneNode(), nearest, farthest); }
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
    if(auto* osg = dynamic_cast<IOsgSceneNode*>(node))
    {
        osg->Init();
        ApplyAlwaysOnTop(osg->GetRealNode(), onTop);
    }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        for(auto* child : group->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        for(auto* child : flash->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        for(auto* child : scale->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        for(auto* child : lod->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        for(auto* child : camera->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        for(auto* child : attitude->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        for(auto* child : screen->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        for(auto* child : visual->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        for(auto* child : satellite->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        for(auto* child : env->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        MatchAlwaysOnTop(location->SceneNode(), onTop);
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        MatchAlwaysOnTop(point->DrawPoint(), onTop);
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        MatchAlwaysOnTop(line->DrawLine(), onTop);
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        MatchAlwaysOnTop(polygon->DrawPolygon(), onTop);
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        MatchAlwaysOnTop(mapPolygon3d->DrawPolygon(), onTop);
    }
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
    auto collectChildren = [this, onTop](const std::vector<ISceneNode*>& children)
    {
        for(auto* child : children)
        {
            CollectAlwaysOnTop(child, onTop);
        }
    };
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        collectChildren(group->Children());
        return;
    }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        collectChildren(flash->Children());
        return;
    }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        collectChildren(scale->Children());
        return;
    }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        collectChildren(lod->Children());
        return;
    }
    if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        collectChildren(camera->Children());
        return;
    }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        collectChildren(attitude->Children());
        return;
    }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        collectChildren(screen->Children());
        return;
    }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        collectChildren(visual->Children());
        return;
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        collectChildren(satellite->Children());
        return;
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        collectChildren(env->Children());
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        CollectAlwaysOnTop(location->SceneNode(), onTop);
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        CollectAlwaysOnTop(point->DrawPoint(), onTop);
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        CollectAlwaysOnTop(line->DrawLine(), onTop);
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        CollectAlwaysOnTop(polygon->DrawPolygon(), onTop);
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        CollectAlwaysOnTop(mapPolygon3d->DrawPolygon(), onTop);
    }
}

void MapRenderer::SyncAlwaysOnTopOverlay()
{
    if(!m_sceneRoot || !m_onTopRoot)
    {
        return;
    }
    vsg::Group::Children previous = m_onTopRoot->children;
    m_onTopRoot->children.clear();
    if(m_scene && m_scene->mapImpl())
    {
        for(auto* child : m_scene->mapImpl()->Snapshot().children)
        {
            CollectAlwaysOnTop(child, false);
        }
    }
    if(m_scene && m_scene->userRoot())
    {
        CollectAlwaysOnTop(m_scene->userRoot(), false);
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

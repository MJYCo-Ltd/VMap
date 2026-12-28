#include "MapRendererInternal.h"
#include "SceneConstants.h"
#include "FlashTiming.h"
#include "RenderView.h"
#include "SceneTraversal.h"
#include <cstdio>

using namespace MapRendererDetail;

namespace
{
class DistanceLod : public vsg::Inherit<vsg::Group, DistanceLod>
{
public:
    vsg::dvec3 center;
    std::vector<float> levels;
    bool screenPixel{false};
    double boundRadius{1.0};
    double viewportHeight{720.0};
    double fovY{30.0};

    void traverse(vsg::RecordTraversal& visitor) const override
    {
        if(children.empty())
        {
            return;
        }
        const vsg::dmat4& modelview = visitor.getState()->modelviewMatrixStack.top();
        const double distance = std::max(1.0, vsg::length(modelview * center));
        size_t index = 0;
        if(screenPixel)
        {
            const double halfFov = std::max(1.0e-4, fovY * 0.5 * VMapConstants::DegToRad);
            const double pixels = boundRadius / distance * viewportHeight / std::tan(halfFov);
            for(size_t i = 0; i < levels.size() && i + 1 < children.size(); ++i)
            {
                if(pixels < levels[i])
                {
                    index = i + 1;
                }
            }
        }
        else
        {
            for(size_t i = 0; i < levels.size() && i + 1 < children.size(); ++i)
            {
                if(distance > levels[i])
                {
                    index = i + 1;
                }
            }
        }
        children[std::min(index, children.size() - 1)]->accept(visitor);
    }
    using vsg::Group::traverse;
};
}

void PlotRenderer::Match(ISceneNode* root, double frameSeconds, const SceneTree::RenderTopology& topology,
                         std::unordered_set<const void*> changes)
{
    m_frameMonotonicSeconds = frameSeconds;
    ++m_frames;
    if(m_appliedProjectTerrain != m_view.projectTerrain)
    {
        // Cover data may be unchanged while its authoritative surface changes.
        // Invalidate only draped consumers, including a transition back to Earth.
        for(const auto& [node, entry] : topology.Entries())
            if(auto* cover = dynamic_cast<CMapCoverImageImpl*>(node)) Invalidate(cover);
        m_appliedProjectTerrain = m_view.projectTerrain;
    }
    const auto localVisible = [this](ISceneNode* node)
    {
        bool visible = node->IsVisible();
        if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
            visible = visible && (!flash->IsFlash() || FlashTiming::IsOn(m_frameMonotonicSeconds, std::max(0.1f, flash->GetFlashFreq())));
        return visible;
    };
    m_structureChanged = m_topologyRebuild != topology.Rebuilds();
    if(m_structureChanged)
    {
        m_topologyRebuild = topology.Rebuilds();
        m_matchPlan.Reset(topology);
        m_plotNodes.clear();
        m_polled.clear();
        m_localVisibility.clear();
        m_modelFlags.clear();
        m_modelFlagCounts.fill(0);
        for(const auto& [node, entry] : topology.Entries())
        {
            // The initial full match discovers resource consumers from the
            // authoritative path resolution in ModelChanged.
            if(auto* plot = dynamic_cast<CPlotNodeBase*>(node)) m_plotNodes.emplace(plot, node);
            m_plotNodes.emplace(node, node);
            if(dynamic_cast<CFlashGroupImpl*>(node) || dynamic_cast<CScaleGroupImpl*>(node) ||
               dynamic_cast<CLodGroupImpl*>(node) || dynamic_cast<CScreenGroupImpl*>(node)) m_polled.insert(node);
            if(dynamic_cast<CSatelliteImpl*>(node)) m_polled.insert(node);
            const bool visible = localVisible(node);
            m_localVisibility.emplace(node, visible);
            m_nodes.SetVisible(entry.internal, visible);
        }
    }
    changes.merge(m_invalidated);
    auto resources = m_models.TakeChanges();
    changes.merge(resources);
    m_invalidated.clear();
    m_matchPlan.Begin(m_structureChanged);
    auto select = [&](ISceneNode* node)
    {
        const bool visible = localVisible(node);
        auto& previous = m_localVisibility.at(node);
        if(previous != visible)
        {
            // Select affected descendants and every shared ancestor path. An
            // unchanged visible path still dominates, without matching unrelated
            // sibling branches merely because one local gate changed.
            std::vector<ISceneNode*> pending{node};
            std::unordered_set<ISceneNode*> visited;
            while(!pending.empty())
            {
                auto* affected = pending.back(); pending.pop_back();
                if(!visited.insert(affected).second) continue;
                m_matchPlan.Select(affected);
                const auto children = SceneTree::ChildrenView(affected);
                pending.insert(pending.end(), children.begin(), children.end());
            }
            previous = visible;
            m_nodes.SetVisible(dynamic_cast<IOsgSceneNode*>(node), visible);
        }
        m_matchPlan.Select(node);
    };
    for(auto* node : m_polled) select(node);
    for(const auto* key : changes)
        if(const auto found = m_plotNodes.find(key); found != m_plotNodes.end()) select(found->second);
    m_prunedNodes += topology.Entries().size() - m_matchPlan.Count();
    MatchPlotNode(root);
    uint32_t flags = 0;
    for(unsigned bit = 0; bit < m_modelFlagCounts.size(); ++bit)
        if(m_modelFlagCounts[bit]) flags |= uint32_t{1} << bit;
    m_models.IncludeFlags(flags);
}

void PlotRenderer::Report() const
{
    if(qEnvironmentVariableIsSet("VMAP_TEST_TOPOLOGY"))
        std::fprintf(stderr, "Scene plots: frames %llu matched %llu revisions %llu resource-polls %llu pruned %llu\n",
            static_cast<unsigned long long>(m_frames), static_cast<unsigned long long>(m_matchedNodes),
            static_cast<unsigned long long>(m_revisionReads), static_cast<unsigned long long>(m_modelPolls),
            static_cast<unsigned long long>(m_prunedNodes));
}

void PlotRenderer::MatchChildren(ISceneNode* node, bool visible)
{
    for(auto* child : m_matchPlan.Children(node)) MatchPlotNode(child, visible);
}

void PlotRenderer::RestorePlot(IOsgSceneNode* node)
{
    m_compileNeeded |= RestorePlotTint(m_nodes.Group(node));
}

void PlotRenderer::Retire(const std::unordered_set<const void*>& retired)
{
    m_models.Retire(retired);
    for(const auto* node : retired) SetModelFlags(node, 0);
    std::erase_if(m_appliedPlotRevision, [&](const auto& item) { return retired.contains(item.first); });
    std::erase_if(m_screenSized, [&](const auto& item) { return retired.contains(item.first); });
    std::erase_if(m_appliedGroupState, [&](const auto& item) { return retired.contains(item.first); });
}

void PlotRenderer::SetModelFlags(const void* node, uint32_t flags)
{
    const auto found = m_modelFlags.find(node);
    const auto previous = found == m_modelFlags.end() ? 0 : found->second;
    if(previous == flags) return;
    for(unsigned bit = 0; bit < m_modelFlagCounts.size(); ++bit)
    {
        const auto mask = uint32_t{1} << bit;
        if(previous & mask) --m_modelFlagCounts[bit];
        if(flags & mask) ++m_modelFlagCounts[bit];
    }
    if(flags) m_modelFlags[node] = flags;
    else m_modelFlags.erase(node);
}

void PlotRenderer::MatchPlotNode(ISceneNode* node, bool ancestorsVisible)
{
    if(!node || !m_matchPlan.Contains(node))
    {
        return;
    }
    const bool visible = ancestorsVisible && node->IsVisible();
    struct PlotVisit;
    SceneTree::Visit<PlotVisit> visit(node, visible);
    if(!visit) return;
    ++m_matchedNodes;
    const auto children = SceneTree::ChildrenView(node);
    auto matchGroup = [this, visible](ISceneNode* groupNode, std::span<ISceneNode* const> children)
    {
        if(auto* osg = dynamic_cast<IOsgSceneNode*>(groupNode))
        {
            if(m_structureChanged) SyncGroup(m_nodes, m_compileNeeded, m_nodes.Group(osg), children, nullptr);
        }
        MatchChildren(groupNode, visible);
    };
    if(dynamic_cast<CMapImpl*>(node))
    {
        // MatchMap owns the world child; do not resynchronize its VSG group.
        MatchChildren(node, visible);
    }
    else if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        matchGroup(group, children);
    }
    else if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        const double hz = std::max(0.1f, flash->GetFlashFreq());
        const bool on = !flash->IsFlash() || FlashTiming::IsOn(m_frameMonotonicSeconds, hz);
        SyncGroup(m_nodes, m_compileNeeded, m_nodes.Group(flash), on ? children : std::span<ISceneNode* const>{}, nullptr);
        MatchChildren(node, visible && on);
        const int state = on ? 1 : 0;
        if(m_appliedGroupState[flash] != state)
        {
            m_appliedGroupState[flash] = state;
            m_compileNeeded = true;
        }
    }
    else if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        double factor = std::max(0.01, scale->Scal());
        if(scale->AutoScal() && m_view.camera)
        {
            if(auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>())
            {
                factor *= std::max(1.0, vsg::length(lookAt->eye) / 20000000.0);
            }
        }
        if(scale->MinScal() > 0.0)
        {
            factor = std::max(factor, scale->MinScal());
        }
        if(scale->MaxScal() > 0.0 && scale->MaxScal() < 1.0e12)
        {
            factor = std::min(factor, scale->MaxScal());
        }
        if(auto* group = m_nodes.Group(scale))
        {
            vsg::MatrixTransform* transform = nullptr;
            if(!group->children.empty())
            {
                transform = group->children.front()->cast<vsg::MatrixTransform>();
            }
            if(!transform)
            {
                auto created = vsg::MatrixTransform::create();
                group->children.clear();
                group->addChild(created);
                transform = created.get();
                m_compileNeeded = true;
            }
            transform->matrix = vsg::scale(factor, factor, factor);
            SyncGroup(m_nodes, m_compileNeeded, transform, children, nullptr);
        }
        MatchChildren(node, visible);
    }
    else if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        if(auto* group = m_nodes.Group(lod))
        {
            DistanceLod* switcher = nullptr;
            if(!group->children.empty())
            {
                switcher = group->children.front()->cast<DistanceLod>();
            }
            if(!switcher)
            {
                auto created = DistanceLod::create();
                group->children.clear();
                group->addChild(created);
                switcher = created.get();
                m_compileNeeded = true;
            }
            switcher->levels = lod->LevelsInfo();
            switcher->screenPixel = lod->NodeChangeType() == ISceneLodGroup::NODE_SCREEN_PIXEL;
            switcher->viewportHeight = static_cast<double>(std::max(1, m_view.height));
            switcher->fovY = 30.0;
            const bool compileBefore = m_compileNeeded;
            m_compileNeeded = false;
            SyncGroup(m_nodes, m_compileNeeded, switcher, children, nullptr);
            MatchChildren(node, visible);
            vsg::dvec3 sum;
            int count = 0;
            std::vector<vsg::dvec3> centers;
            for(auto* child : children)
            {
                vsg::dvec3 center;
                if(m_camera.TrackCenter(child, center))
                {
                    centers.push_back(center);
                    sum += center;
                    ++count;
                }
            }
            if(count > 0)
            {
                switcher->center = sum / static_cast<double>(count);
                double radius = 1000.0;
                for(const auto& center : centers)
                {
                    radius = std::max(radius, vsg::length(center - switcher->center));
                }
                switcher->boundRadius = radius;
            }
            else
            {
                vsg::ComputeBounds bounds;
                switcher->accept(bounds);
                switcher->center = bounds.bounds.valid() ? (bounds.bounds.min + bounds.bounds.max) * 0.5 : vsg::dvec3();
                if(bounds.bounds.valid())
                {
                    switcher->boundRadius = std::max(1.0, vsg::length(bounds.bounds.max - bounds.bounds.min) * 0.5);
                }
            }
            m_compileNeeded = m_compileNeeded || compileBefore;
        }
    }
    else if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        if(auto* group = m_nodes.Group(camera))
        {
            vsg::Layer* layer = nullptr;
            vsg::Group* content = nullptr;
            if(!group->children.empty())
            {
                layer = group->children.front()->cast<vsg::Layer>();
                if(layer)
                {
                    content = layer->child ? layer->child->cast<vsg::Group>() : nullptr;
                }
            }
            if(!layer || !content || layer->binNumber != camera->RenderIndex())
            {
                auto contentRef = vsg::Group::create();
                content = contentRef.get();
                auto created = vsg::Layer::create(camera->RenderIndex(), 0.0, contentRef);
                group->children.clear();
                group->addChild(created);
                layer = created.get();
                m_compileNeeded = true;
            }
            SyncGroup(m_nodes, m_compileNeeded, content, children, nullptr);
        }
        MatchChildren(node, visible);
        m_appliedGroupState[camera] = camera->RenderIndex();
    }
    else if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        if(auto* group = m_nodes.Group(attitude))
        {
            vsg::MatrixTransform* transform = nullptr;
            if(!group->children.empty())
            {
                transform = group->children.front()->cast<vsg::MatrixTransform>();
            }
            if(!transform)
            {
                auto created = vsg::MatrixTransform::create();
                group->children.clear();
                group->addChild(created);
                transform = created.get();
                m_compileNeeded = true;
            }
            const auto pos = attitude->GetPos();
            vsg::dmat4 local(1.0);
            if(!(pos.dX == 0.0 && pos.dY == 0.0 && pos.dZ == 0.0))
            {
                const auto ecef = ToEcef(pos);
                local = GeoMath::LocalToWorldMatrix(pos.dX, pos.dY, ecef);
            }
            const auto pivotPos = attitude->PivotPos();
            const vsg::dvec3 pivot(pivotPos.dX, pivotPos.dY, pivotPos.dZ);
            transform->matrix = local * vsg::translate(pivot) * ToVsgMatrix(attitude->Attitude()) * vsg::translate(-pivot);
            SyncGroup(m_nodes, m_compileNeeded, transform, children, nullptr);
        }
        MatchChildren(node, visible);
    }
    else if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        if(auto* group = m_nodes.Group(screen))
        {
            vsg::MatrixTransform* transform = nullptr;
            if(!group->children.empty())
            {
                transform = group->children.front()->cast<vsg::MatrixTransform>();
            }
            if(!transform)
            {
                auto created = vsg::MatrixTransform::create();
                group->children.clear();
                group->addChild(created);
                transform = created.get();
                m_compileNeeded = true;
            }
            if(m_view.camera)
            {
                if(auto lookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>())
                {
                    const auto eye = lookAt->eye;
                    auto zAxis = vsg::normalize(eye);
                    auto xAxis = vsg::normalize(vsg::cross(lookAt->up, zAxis));
                    if(vsg::length(xAxis) < 1.0e-6)
                    {
                        xAxis = vsg::dvec3(1.0, 0.0, 0.0);
                    }
                    const auto yAxis = vsg::normalize(vsg::cross(zAxis, xAxis));
                    transform->matrix = vsg::dmat4(
                        xAxis.x, xAxis.y, xAxis.z, 0.0,
                        yAxis.x, yAxis.y, yAxis.z, 0.0,
                        zAxis.x, zAxis.y, zAxis.z, 0.0,
                        0.0, 0.0, 0.0, 1.0);
                }
            }
            SyncGroup(m_nodes, m_compileNeeded, transform, children, nullptr);
        }
        MatchChildren(node, visible);
    }
    else if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        if(auto* group = m_nodes.Group(visual))
        {
            const auto view = visual->ViewPoint();
            const int signature = static_cast<int>(view.stPos.dX * 1000.0) ^
                                  static_cast<int>(view.stPos.dY * 1000.0) ^
                                  static_cast<int>(view.fDistance) ^
                                  static_cast<int>(visual->Fovy() * 10.0) ^
                                  (visual->PosIsGeo() ? 1 : 0);
            vsg::Node* keep = nullptr;
            if(!group->children.empty() && m_appliedGroupState[visual] == signature)
            {
                keep = group->children.front().get();
            }
            else
            {
                group->children.clear();
                const bool geo = visual->PosIsGeo();
                const auto eye = geo ? ToEcef(view.stPos) : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
                const double distance = std::max(1000.0, static_cast<double>(view.fDistance));
                vsg::dvec3 look, up;
                VisualLook(view, visual->PosIsGeo(), eye, distance, look, up);
                auto forward = look - eye;
                if(vsg::length(forward) < 1.0)
                {
                    forward = vsg::dvec3(0.0, 0.0, 1.0);
                }
                forward = vsg::normalize(forward);
                auto right = vsg::cross(forward, up);
                if(vsg::length(right) < 1.0e-6)
                {
                    right = vsg::dvec3(1.0, 0.0, 0.0);
                }
                right = vsg::normalize(right);
                up = vsg::normalize(vsg::cross(right, forward));
                const double halfH = distance * std::tan(std::max(1.0, visual->Fovy()) * 0.5 * VMapConstants::DegToRad);
                const double halfW = halfH * std::max(0.1, visual->Aspect());
                const vsg::dvec3 c0 = look - right * halfW + up * halfH;
                const vsg::dvec3 c1 = look + right * halfW + up * halfH;
                const vsg::dvec3 c2 = look + right * halfW - up * halfH;
                const vsg::dvec3 c3 = look - right * halfW - up * halfH;
                const SceneColor frustumColor(1.0f, 0.85f, 0.1f, 0.9f);
                auto frustum = vsg::Group::create();
                const float width = static_cast<float>(std::max(2000.0, distance * 0.01));
                if(auto edge = CreateEcefRibbon({eye, c0}, width, frustumColor)) frustum->addChild(edge);
                if(auto edge = CreateEcefRibbon({eye, c1}, width, frustumColor)) frustum->addChild(edge);
                if(auto edge = CreateEcefRibbon({eye, c2}, width, frustumColor)) frustum->addChild(edge);
                if(auto edge = CreateEcefRibbon({eye, c3}, width, frustumColor)) frustum->addChild(edge);
                if(auto edge = CreateEcefRibbon({c0, c1, c2, c3, c0}, width, frustumColor)) frustum->addChild(edge);
                group->addChild(frustum);
                keep = frustum.get();
                m_appliedGroupState[visual] = signature;
                m_compileNeeded = true;
            }
            SyncGroup(m_nodes, m_compileNeeded, group, children, keep);
        }
        MatchChildren(node, visible);
    }
    if(auto* plot = dynamic_cast<CPlotNodeBase*>(node))
    {
        const auto* satelliteState = dynamic_cast<CSatelliteImpl*>(node);
        const auto revision = satelliteState ? m_view.SatelliteState(satelliteState).revision : plot->Revision();
        ++m_revisionReads;
        auto applied = m_appliedPlotRevision.find(plot);
        bool resourcePolling;
        const bool modelChanged = m_models.ModelChanged(plot, resourcePolling);
        if(resourcePolling) ++m_modelPolls;
        // Static resources are selected by publications, due checks and budget
        // continuation. Satellites retain their dynamic frame matching.
        if(dynamic_cast<CSatelliteImpl*>(node)) m_polled.insert(node);
        else m_polled.erase(node);
        if(applied == m_appliedPlotRevision.end() || applied->second != revision || modelChanged)
        {
            RebuildPlot(plot);
            m_appliedPlotRevision[plot] = revision;
            m_compileNeeded = true;
        }
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        // RebuildPlot clears its group, so attach environment children after it.
        SyncGroup(m_nodes, m_compileNeeded, m_nodes.Group(env), children, nullptr);
        MatchChildren(node, visible);
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        if(auto* group = m_nodes.Group(satellite))
        {
            vsg::Group* attach = nullptr;
            if(!group->children.empty())
            {
                if(auto* transform = group->children.back()->cast<vsg::MatrixTransform>())
                {
                    if(!transform->children.empty())
                    {
                        attach = transform->children.back()->cast<vsg::Group>();
                    }
                }
            }
            if(attach)
            {
                SyncGroup(m_nodes, m_compileNeeded, attach, children, nullptr);
            }
        }
        MatchChildren(node, visible);
    }
    if(dynamic_cast<CMapLocationImpl*>(node) || dynamic_cast<CMapPointImpl*>(node) ||
       dynamic_cast<CMapLineImpl*>(node) || dynamic_cast<CMapPolygonImpl*>(node) ||
       dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        MatchChildren(node, visible);
    }
    if(auto* actual = m_nodes.Group(dynamic_cast<IOsgSceneNode*>(node)))
    {
        m_nodes.SetProbeVisible(dynamic_cast<IOsgSceneNode*>(node), visible);
        if(dynamic_cast<CSceneModelImpl*>(node) || dynamic_cast<CSatelliteImpl*>(node))
            SetModelFlags(node, visible ? SceneModelFlags(*actual) : 0);
    }
}

void PlotRenderer::UpdateViewDependent(double distance)
{
    if(!m_view.camera) return;
    const auto billboardLookAt = m_view.camera->viewMatrix.cast<vsg::LookAt>();
    const auto view = m_view.camera->viewMatrix ? m_view.camera->viewMatrix->transform() : vsg::dmat4{};
    const auto projection = m_view.camera->projectionMatrix ? m_view.camera->projectionMatrix->transform() : vsg::dmat4{};
    const bool lookAt = bool(billboardLookAt);
    const auto eye = lookAt ? billboardLookAt->eye : vsg::dvec3{};
    const auto up = lookAt ? billboardLookAt->up : vsg::dvec3{};
    const bool orthographic = bool(m_view.camera->projectionMatrix.cast<vsg::Orthographic>());
    if(!m_screenViewValid || m_screenView != view || m_screenProjection != projection ||
       m_screenEye != eye || m_screenUp != up ||
       m_screenLookAt != lookAt || m_screenOrthographic != orthographic ||
       m_screenWidth != m_view.width || m_screenHeight != m_view.height)
    {
        m_screenView = view;
        m_screenEye = eye;
        m_screenUp = up;
        m_screenProjection = projection;
        m_screenLookAt = lookAt;
        m_screenOrthographic = orthographic;
        m_screenWidth = m_view.width;
        m_screenHeight = m_view.height;
        m_screenViewValid = true;
        for(auto& [node, sized] : m_screenSized)
            m_view.UpdateBillboard(sized, billboardLookAt.get());
    }

    constexpr double kTanHalfFov = VMapConstants::TanHalfFov;
    const double centerMeters = distance * 2.0 * kTanHalfFov / std::max(1, m_view.height);
    const int bucket = static_cast<int>(std::floor(std::log2(centerMeters) * 2.0));
    if(bucket != m_lineBucket)
    {
        m_lineBucket = bucket;
        m_linePixelMeters = std::pow(2.0, bucket * 0.5);
        for(auto it = m_appliedPlotRevision.begin(); it != m_appliedPlotRevision.end();)
        {
            if(dynamic_cast<CLineImpl*>(it->first) || dynamic_cast<CPolygonImpl*>(it->first)
               || dynamic_cast<CSatelliteImpl*>(it->first) || dynamic_cast<COribitImpl*>(it->first))
            {
                m_invalidated.insert(it->first);
                it = m_appliedPlotRevision.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
}

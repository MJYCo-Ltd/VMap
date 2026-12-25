#include "MapRendererInternal.h"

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
            const double halfFov = std::max(1.0e-4, fovY * 0.5 * 3.14159265358979323846 / 180.0);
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

void MapRenderer::MatchPlots()
{
    if(!m_scene)
    {
        return;
    }
    if(m_scene->mapImpl())
    {
        const bool visible = m_scene->mapImpl()->IsVisible() && (!m_scene->userRoot() || m_scene->userRoot()->IsVisible());
        if(visible && m_worldGroup && !m_worldGroup->children.empty())
        {
            uint32_t flags = 0;
            // Only successful non-tileset user-model loads carry this marker.
            m_worldGroup->children.front()->getValue(kModelFlags, flags);
            m_sceneModelFlags |= flags;
        }
        for(auto* child : m_scene->mapImpl()->Snapshot().children)
        {
            MatchPlotNode(child, visible);
        }
    }
    if(m_scene->userRoot())
    {
        MatchPlotNode(m_scene->userRoot());
    }
}

void MapRenderer::MatchPlotNode(ISceneNode* node, bool ancestorsVisible)
{
    if(!node)
    {
        return;
    }
    const bool visible = ancestorsVisible && node->IsVisible();
    auto matchGroup = [this, visible](ISceneNode* groupNode, const std::vector<ISceneNode*>& children)
    {
        if(auto* osg = dynamic_cast<IOsgSceneNode*>(groupNode))
        {
            osg->Init();
            SyncGroup(dynamic_cast<vsg::Group*>(osg->GetRealNode()), children, nullptr);
        }
        for(auto* child : children)
        {
            MatchPlotNode(child, visible);
        }
    };
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        matchGroup(group, group->Children());
    }
    else if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        const double hz = std::max(0.1f, flash->GetFlashFreq());
        const auto tick = static_cast<long long>(QDateTime::currentMSecsSinceEpoch() * hz / 500.0);
        const bool on = !flash->IsFlash() || (tick % 2 == 0);
        matchGroup(flash, on ? flash->Children() : std::vector<ISceneNode*>{});
        const int state = on ? 1 : 0;
        if(m_appliedGroupState[flash] != state)
        {
            m_appliedGroupState[flash] = state;
            m_compileNeeded = true;
        }
    }
    else if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        scale->Init();
        double factor = std::max(0.01, scale->Scal());
        if(scale->AutoScal() && m_camera)
        {
            if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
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
        if(auto* group = dynamic_cast<vsg::Group*>(scale->GetRealNode()))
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
            const auto children = scale->Children();
            if(transform->children.size() != children.size())
            {
                transform->children.clear();
                for(auto* child : children)
                {
                    AttachChild(transform, child);
                }
                m_compileNeeded = true;
            }
        }
        for(auto* child : scale->Children())
        {
            MatchPlotNode(child, visible);
        }
    }
    else if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        lod->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(lod->GetRealNode()))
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
            switcher->viewportHeight = static_cast<double>(std::max(1, m_appliedHeight));
            switcher->fovY = 30.0;
            const bool compileBefore = m_compileNeeded;
            m_compileNeeded = false;
            SyncGroup(switcher, lod->Children(), nullptr);
            for(auto* child : lod->Children())
            {
                MatchPlotNode(child, visible);
            }
            vsg::dvec3 sum;
            int count = 0;
            std::vector<vsg::dvec3> centers;
            for(auto* child : lod->Children())
            {
                vsg::dvec3 center;
                if(TrackCenter(child, center))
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
        camera->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(camera->GetRealNode()))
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
            SyncGroup(content, camera->Children(), nullptr);
        }
        for(auto* child : camera->Children())
        {
            MatchPlotNode(child, visible);
        }
        m_appliedGroupState[camera] = camera->RenderIndex();
    }
    else if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        attitude->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(attitude->GetRealNode()))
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
            const auto children = attitude->Children();
            if(transform->children.size() != children.size())
            {
                transform->children.clear();
                for(auto* child : children)
                {
                    AttachChild(transform, child);
                }
                m_compileNeeded = true;
            }
        }
        for(auto* child : attitude->Children())
        {
            MatchPlotNode(child, visible);
        }
    }
    else if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        screen->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(screen->GetRealNode()))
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
            if(m_camera)
            {
                if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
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
            const auto children = screen->Children();
            if(transform->children.size() != children.size())
            {
                transform->children.clear();
                for(auto* child : children)
                {
                    AttachChild(transform, child);
                }
                m_compileNeeded = true;
            }
        }
        for(auto* child : screen->Children())
        {
            MatchPlotNode(child, visible);
        }
    }
    else if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        visual->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(visual->GetRealNode()))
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
                constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
                vsg::dvec3 look = eye;
                vsg::dvec3 up(0.0, 0.0, 1.0);
                auto polar = Math::CVecMat::VecPolar((90.0 - view.fAzimuth) * kDeg2Rad, view.fElev * kDeg2Rad, distance);
                if(!polar)
                {
                    polar = Math::CVector(0.0, 0.0, distance);
                }
                if(geo)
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
                const double halfH = distance * std::tan(std::max(1.0, visual->Fovy()) * 0.5 * kDeg2Rad);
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
            SyncGroup(group, visual->Children(), keep);
        }
        for(auto* child : visual->Children())
        {
            MatchPlotNode(child, visible);
        }
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        env->EnsureBackground();
        env->Init();
        SyncGroup(dynamic_cast<vsg::Group*>(env->GetRealNode()), env->Children(), nullptr);
        for(auto* child : env->Children())
        {
            MatchPlotNode(child, visible);
        }
    }
    if(auto* plot = dynamic_cast<CPlotNodeBase*>(node))
    {
        plot->Init();
        const auto revision = plot->Revision();
        auto applied = m_appliedPlotRevision.find(plot);
        if(applied == m_appliedPlotRevision.end() || applied->second != revision)
        {
            RebuildPlot(plot);
            m_appliedPlotRevision[plot] = revision;
            m_compileNeeded = true;
        }
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        satellite->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(satellite->GetRealNode()))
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
                SyncGroup(attach, satellite->Children(), nullptr);
            }
        }
        for(auto* child : satellite->Children())
        {
            MatchPlotNode(child, visible);
        }
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        MatchPlotNode(location->SceneNode(), visible);
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        MatchPlotNode(point->DrawPoint(), visible);
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        MatchPlotNode(line->DrawLine(), visible);
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        MatchPlotNode(polygon->DrawPolygon(), visible);
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        MatchPlotNode(mapPolygon3d->DrawPolygon(), visible);
    }
    if(auto* actual = dynamic_cast<IOsgSceneNode*>(node); actual && actual->GetRealNode())
        actual->GetRealNode()->setValue(MapModelState::kProbeVisible,visible);
    if(visible && (dynamic_cast<CSceneModelImpl*>(node) || dynamic_cast<CSatelliteImpl*>(node)))
    {
        auto* actual = dynamic_cast<IOsgSceneNode*>(node)->GetRealNode();
        if(actual) m_sceneModelFlags |= SceneModelFlags(*actual);
    }
}

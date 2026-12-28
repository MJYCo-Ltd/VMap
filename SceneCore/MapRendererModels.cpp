#include "MapRendererInternal.h"
#include "SceneConstants.h"
#include "ModelLoader.h"
#include "SceneRuntime.h"
#include "MatchMetrics.h"

namespace MapRendererDetail
{
vsg::dmat4 SatelliteLocalToWorld(const vsg::dvec3& ecef)
{
    auto nadir = -vsg::normalize(ecef);
    if(vsg::length(nadir) < 1.0e-6)
    {
        nadir = vsg::dvec3(0.0, 0.0, -1.0);
    }
    auto xAxis = vsg::cross(vsg::dvec3(0.0, 0.0, 1.0), nadir);
    if(vsg::length(xAxis) < 1.0e-6)
    {
        xAxis = vsg::dvec3(1.0, 0.0, 0.0);
    }
    else
    {
        xAxis = vsg::normalize(xAxis);
    }
    const auto yAxis = vsg::normalize(vsg::cross(nadir, xAxis));
    const vsg::dmat4 rotation(
        xAxis.x, xAxis.y, xAxis.z, 0.0,
        yAxis.x, yAxis.y, yAxis.z, 0.0,
        nadir.x, nadir.y, nadir.z, 0.0,
        0.0, 0.0, 0.0, 1.0);
    return vsg::translate(ecef) * rotation;
}

}

using namespace MapRendererDetail;

namespace
{
constexpr const char* kModelBinding = "vmapModelLoadingBinding";
class ModelBinding : public vsg::Inherit<vsg::Object, ModelBinding>
{
public:
    ModelLoader::Bound resource;
    QString path;
    ModelLoader::Source source{ModelLoader::Source::Direct};
    bool image{};
    ModelLoader::Ticket ticket;
    ModelLoader::Status status{ModelLoader::Status::Queued};
    vsg::ref_ptr<vsg::Node> instance;
    bool instanceAttempted{false};
};
}

ModelLoader& ModelRenderer::Resources()
{
    if(!m_modelLoader)
    {
        auto* runtime = &SceneRuntime::Current();
        const auto paths = runtime->Environment()->options->paths;
        const auto directory = QString::fromStdString(GetExePath());
        m_modelLoader = std::make_unique<ModelLoader>(
            [runtime, paths, directory, options = vsg::ref_ptr<vsg::Options>{}]
            (const QString& source, const std::atomic_bool& cancel) mutable {
                SceneRuntime::Scope scope(*runtime);
                if(!options)
                {
                    options = vsg::Options::create();
                    options->paths = paths;
                    options->shaderSets["pbr"] = vsg::createPhysicsBasedRenderingShaderSet();
                    options->shaderSets["flat"] = vsg::createFlatShadedShaderSet();
                    options->add(ModelSupport::SgiReader::create());
                    options->add(vsgXchange::all::create());
                }
                return ModelLoader::Read(source, options, directory, cancel);
            }, QString::fromStdString(GetDataPath()), paths);
    }
    return *m_modelLoader;
}

bool ModelRenderer::ModelChanged(CPlotNodeBase* node, bool& resourcePolling)
{
    resourcePolling = false;
    QString path;
    auto source = ModelLoader::Source::Data;
    bool image = false;
    if(auto* model = dynamic_cast<CSceneModelImpl*>(node))
    {
        path = QString::fromStdString(model->Path());
        source = ModelLoader::Source::ExistingThenData;
    }
    else if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        const auto& state = m_view.SatelliteState(satellite);
        if(state.hasPosition) path = QString::fromStdString(state.modelPath);
    }
    else
    {
        image = true;
        if(auto* point = dynamic_cast<CPointImpl*>(node)) path = QString::fromStdString(point->Image());
        else if(auto* picture = dynamic_cast<CImageImpl*>(node))
        {
            if(picture->Image().isNull()) path = QString::fromStdString(picture->Path());
        }
        else if(auto* cover = dynamic_cast<CMapCoverImageImpl*>(node)) path = QString::fromStdString(cover->BoundImage());
        else if(auto* ellipsoid = dynamic_cast<CEllipsoidSensorImpl*>(node)) path = QString::fromStdString(ellipsoid->Image());
        else return false;
    }
    auto* group = m_nodes.Group(node);
    if(!group) return false;
    auto* binding = group->getObject<ModelBinding>(kModelBinding);
    if(!binding)
    {
        auto created = ModelBinding::create();
        group->setObject(kModelBinding, created);
        binding = created;
    }
    m_bindings[node] = binding;
    if(binding->path != path || binding->source != source || binding->image != image || (!path.isEmpty() && !binding->resource))
    {
        binding->resource.reset();
        m_instancePending.erase(node);
        binding->path = path;
        binding->source = source;
        binding->image = image;
        binding->resource = Resources().Bind(path, source, image, [this, node] { m_resourceChanges.insert(node); });
        resourcePolling = true;
    }
    const auto ticket = binding->resource ? binding->resource->Get() : ModelLoader::Ticket{};
    const auto status = binding->resource ? binding->resource->State() : ModelLoader::Status::Queued;
    const bool changed = ticket != binding->ticket || status != binding->status;
    if(ticket != binding->ticket)
    {
        m_instancePending.erase(node);
        binding->instance = {};
        binding->instanceAttempted = false;
    }
    binding->ticket = ticket;
    binding->status = status;
    return changed || (!image && status == ModelLoader::Status::Ready && !binding->instanceAttempted && m_modelBudget > 0);
}

vsg::ref_ptr<vsg::Node> ModelRenderer::ModelInstance(CPlotNodeBase* node)
{
    auto* group = m_nodes.Group(node);
    auto* binding = group ? group->getObject<ModelBinding>(kModelBinding) : nullptr;
    if(!binding || !binding->ticket || binding->ticket->status.load(std::memory_order_acquire) != ModelLoader::Status::Ready)
        return {};
    if(!binding->instanceAttempted && m_modelBudget > 0)
    {
        --m_modelBudget;
        binding->instanceAttempted = true;
        binding->instance = ModelSupport::Instantiate(binding->ticket->model);
        if(binding->instance) m_lighting.BindModelEnvironment(*binding->instance);
    }
    if(!binding->instanceAttempted) m_instancePending.insert(node);
    else m_instancePending.erase(node);
    return binding->instance;
}

std::unordered_set<const void*> ModelRenderer::TakeChanges()
{
    auto changes = std::move(m_resourceChanges);
    m_resourceChanges.clear();
    changes.insert(m_instancePending.begin(), m_instancePending.end());
    return changes;
}

void ModelRenderer::Retire(const std::unordered_set<const void*>& retired)
{
    for(const auto* node : retired)
    {
        if(auto found = m_bindings.find(node); found != m_bindings.end())
        {
            auto* binding = found->second->cast<ModelBinding>();
            binding->resource.reset();
            binding->ticket = {};
            binding->instance = {};
            m_bindings.erase(found);
        }
        m_resourceChanges.erase(node);
        m_instancePending.erase(node);
    }
}

void PlotRenderer::RebuildPlot(CPlotNodeBase* node)
{
    auto* group = node ? m_nodes.Group(node) : nullptr;
    if(!group)
    {
        return;
    }
    group->children.clear();
    m_screenSized.erase(node);
    const auto billboardLookAt = m_view.camera ? m_view.camera->viewMatrix.cast<vsg::LookAt>() : vsg::ref_ptr<vsg::LookAt>{};
    auto picture = [&]() { return m_models.Image(node); };

    if(auto* point = dynamic_cast<CPointImpl*>(node))
    {
        if(point->GetCount() > 0)
        {
            vsg::ref_ptr<vsg::Node> geom;
            if(auto texture = CreateRgbaTexture(picture()))
            {
                geom = CreatePbrTexturedQuad(vsg::dvec3(-1.0, -1.0, 0.0), vsg::dvec3(2.0, 0.0, 0.0), vsg::dvec3(0.0, 2.0, 0.0), texture, point->DrawColor(), true);
                if(geom && MatchMetrics::Enabled()) ++MatchMetrics::counters.textures;
            }
            if(!geom)
            {
                geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), 1.0f, point->DrawColor());
            }
            if(geom)
            {
                ScreenSizedNode sized;
                sized.transform = vsg::MatrixTransform::create();
                sized.ecef = ToEcef(point->Position());
                sized.pixels = std::max(2.0, 0.5 * static_cast<double>(point->DrawSize()));
                m_view.UpdateBillboard(sized, billboardLookAt.get());
                sized.transform->addChild(geom);
                group->addChild(sized.transform);
                m_screenSized[node] = sized;
            }
        }
        return;
    }
    if(auto* line = dynamic_cast<CLineImpl*>(node))
    {
        const float width = static_cast<float>(std::max(1u, line->GetLineWidth()) * m_linePixelMeters);
        if(auto geom = CreateRibbon(line->GetMulPos(), width, line->DrawColor()))
        {
            group->addChild(geom);
        }
        return;
    }
    if(auto* polygon = dynamic_cast<CPolygonImpl*>(node))
    {
        if(polygon->IsFill())
        {
            if(auto geom = CreateFill(polygon->GetMulPos(), polygon->DrawColor()))
            {
                group->addChild(geom);
            }
        }
        if(polygon->IsShowOutLine() || !polygon->IsFill())
        {
            auto outline = polygon->GetMulPos();
            if(outline.size() >= 2)
            {
                outline.push_back(outline.front());
                if(auto geom = CreateRibbon(outline, static_cast<float>(1.5 * m_linePixelMeters), polygon->DrawColor()))
                {
                    group->addChild(geom);
                }
            }
        }
        return;
    }
    if(dynamic_cast<CLabelImpl*>(node))
    {
        return;
    }
    if(auto* image = dynamic_cast<CImageImpl*>(node))
    {
        QImage pixels = image->Image();
        if(pixels.isNull()) pixels = picture();
        if(auto texture = CreateRgbaTexture(pixels))
        {
            const auto size = image->DrawSize();
            const float width = size.unWidth > 0 ? static_cast<float>(size.unWidth) * 2000.0f : 180000.0f;
            const float height = size.unHeight > 0 ? static_cast<float>(size.unHeight) * 2000.0f : 180000.0f;
            if(auto quad = CreatePbrTexturedQuad(vsg::dvec3(-width * 0.5, -height * 0.5, 0.0),
                                                vsg::dvec3(width, 0.0, 0.0),
                                                vsg::dvec3(0.0, height, 0.0),
                                                texture,
                                                image->Color()))
            {
                group->addChild(quad);
            }
        }
        return;
    }
    if(auto* cover = dynamic_cast<CMapCoverImageImpl*>(node))
    {
        ScenePos left = cover->LeftUp();
        ScenePos right = cover->RightDown();
        const auto state = cover->CoverState();
        const auto& info = state.info;
        if(state.water && (!m_view.projectTerrain || state.water->terrain.lock() != m_view.projectTerrain)) return;
        if((left.dX == 0.0 && left.dY == 0.0 && right.dX == 0.0 && right.dY == 0.0) && !info.vPosInfo.empty())
        {
            left.dX = right.dX = info.vPosInfo.front().dX;
            left.dY = right.dY = info.vPosInfo.front().dY;
            for(const auto& sample : info.vPosInfo)
            {
                left.dX = std::min(left.dX, sample.dX);
                left.dY = std::max(left.dY, sample.dY);
                right.dX = std::max(right.dX, sample.dX);
                right.dY = std::min(right.dY, sample.dY);
            }
        }
        if(auto mesh = CreateCoverMesh(info, cover->MinColor(), cover->MaxColor(), m_view.projectTerrain.get(),
            state.water ? &state.water->indices : nullptr))
        {
            group->addChild(mesh);
            return;
        }
        // Engineering NoData (or a non-grid cover) must remain absent rather
        // than silently becoming a flat patch at a different height source.
        if(state.water || m_view.projectTerrain) return;
        ScenePos rightUp = right; rightUp.dX = right.dX; rightUp.dY = left.dY; rightUp.dZ = left.dZ;
        ScenePos leftDown = left; leftDown.dX = left.dX; leftDown.dY = right.dY; leftDown.dZ = right.dZ;
        const auto origin = ToEcef(left);
        const auto dx = ToEcef(rightUp) - origin;
        const auto dy = ToEcef(leftDown) - origin;
        if(auto texture = CreateRgbaTexture(picture()))
        {
            if(auto geom = CreatePbrTexturedQuad(origin, dx, dy, texture, cover->MaxColor()))
            {
                group->addChild(geom);
            }
        }
        else
        {
            std::vector<ScenePos> quad{left, rightUp, right, leftDown};
            if(auto geom = CreateFill(quad, cover->MaxColor()))
            {
                group->addChild(geom);
            }
        }
        return;
    }
    if(auto* polygon3d = dynamic_cast<CPolygon3DImpl*>(node))
    {
        const auto points = polygon3d->GetMulPos();
        if(points.size() >= 3)
        {
            if(auto geom = CreateFill(points, polygon3d->DrawColor()))
            {
                group->addChild(geom);
            }
            std::vector<ScenePos> top = points;
            for(auto& point : top)
            {
                point.dZ += polygon3d->Height();
            }
            if(auto geom = CreateFill(top, polygon3d->DrawColor()))
            {
                group->addChild(geom);
            }
            for(size_t i = 0; i < points.size(); ++i)
            {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % points.size()];
                ScenePos aTop = a; aTop.dZ += polygon3d->Height();
                ScenePos bTop = b; bTop.dZ += polygon3d->Height();
                std::vector<ScenePos> wall{a, b, bTop, aTop};
                if(auto geom = CreateFill(wall, polygon3d->DrawColor()))
                {
                    group->addChild(geom);
                }
            }
        }
        return;
    }
    if(auto* model = dynamic_cast<CSceneModelImpl*>(node))
    {
        if(auto loaded = m_models.ModelInstance(model))
        {
            group->addChild(loaded);
        }
        return;
    }
    if(auto* sensor = dynamic_cast<CSensorImpl*>(node))
    {
        const float distance = static_cast<float>(std::max(1.0, sensor->DrawDistance()));
        const SceneColor color = sensor->DrawColor();
        constexpr double kDeg2Rad = VMapConstants::DegToRad;
        auto* cone = dynamic_cast<CConeSensorImpl*>(node);
        if(cone || dynamic_cast<CBeamSensorImpl*>(node) || dynamic_cast<CRadarSensorImpl*>(node))
        {
            const double angle = std::clamp(cone ? cone->Angle() : 5.0, 0.01, 89.0);
            const float radius = static_cast<float>(distance * std::tan(angle * kDeg2Rad));
            std::vector<vsg::vec3> base;
            for(int i = 0; i < 120; ++i)
            {
                const float a = static_cast<float>(i) * static_cast<float>(VMapConstants::Pi) / 60.0f;
                base.emplace_back(radius * std::cos(a), radius * std::sin(a), distance);
            }
            if(auto geom = CreateSensorFrustum(base, color))
            {
                group->addChild(geom);
            }
        }
        else if(auto* scone = dynamic_cast<CSConeSensorImpl*>(node))
        {
            const float h = static_cast<float>(distance * std::tan(std::clamp(scone->HAngle(), 0.01, 89.0) * kDeg2Rad));
            const float v = static_cast<float>(distance * std::tan(std::clamp(scone->VAngle(), 0.01, 89.0) * kDeg2Rad));
            const std::vector<vsg::vec3> base{{-h, -v, distance}, {h, -v, distance}, {h, v, distance}, {-h, v, distance}};
            if(auto geom = CreateSensorFrustum(base, color))
            {
                group->addChild(geom);
            }
        }
        else if(auto* box = dynamic_cast<CBoxSensorImpl*>(node))
        {
            auto builder = CreatePbrBuilder();
            vsg::StateInfo state;
            InitPbrState(state);
            state.blending = color.fA < 0.999f;
            vsg::GeometryInfo geom;
            geom.dx.set(distance * 2.0f, 0.0f, 0.0f);
            geom.dy.set(0.0f, static_cast<float>(distance * 2.0 * box->YXRadio()), 0.0f);
            geom.dz.set(0.0f, 0.0f, static_cast<float>(distance * 2.0 * box->ZXRadio()));
            geom.color = ToColor(color);
            if(auto shape = builder->createBox(geom, state))
            {
                ApplyPbrMaterial(shape, color, 0.12f, 0.40f, true);
                group->addChild(shape);
            }
        }
        else
        {
            if(auto* ellipsoid = dynamic_cast<CEllipsoidSensorImpl*>(node))
            {
                const double equator = std::max(1.0, ellipsoid->Equator());
                const double polar = std::max(1.0, ellipsoid->Polar() > 0.0 ? ellipsoid->Polar() : equator);
                if(auto geom = CreateTexturedEllipsoid(equator, polar, CreateRgbaTexture(picture()), color))
                {
                    group->addChild(geom);
                }
            }
            else if(auto geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), distance, color))
            {
                group->addChild(geom);
            }
        }
        return;
    }
    if(auto* mapPoint = dynamic_cast<CMapPointImpl*>(node))
    {
        AttachChild(m_nodes, group, mapPoint->DrawPoint());
        return;
    }
    if(auto* mapLine = dynamic_cast<CMapLineImpl*>(node))
    {
        AttachChild(m_nodes, group, mapLine->DrawLine());
        return;
    }
    if(auto* mapPolygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        AttachChild(m_nodes, group, mapPolygon->DrawPolygon());
        return;
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        AttachChild(m_nodes, group, mapPolygon3d->DrawPolygon());
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        const auto geo = location->GeoPos();
        const auto ecef = ToEcef(geo);
        auto transform = vsg::MatrixTransform::create();
        transform->matrix = GeoMath::LocalToWorldMatrix(geo.dX, geo.dY, ecef);
        for(auto* child : SceneTree::ChildrenView(location)) AttachChild(m_nodes, transform, child);
        group->addChild(transform);
        return;
    }
    auto addOrbitAndMarker = [&](const std::vector<SatelliteEcefPoint>& orbit, const SceneColor& color, int width, bool hasPos, const SatelliteEcefPoint& pos, const std::string& name, const std::string& modelPath, double scale)
    {
        std::vector<vsg::dvec3> points;
        points.reserve(orbit.size());
        for(const auto& point : orbit)
        {
            points.emplace_back(point.x, point.y, point.z);
        }
        const float ribbon = static_cast<float>(std::max(1, width) * m_linePixelMeters);
        if(auto geom = CreateEcefRibbon(points, ribbon, color))
        {
            group->addChild(geom);
        }
        if(!hasPos)
        {
            return;
        }
        const vsg::dvec3 ecef(pos.x, pos.y, pos.z);
        auto transform = vsg::MatrixTransform::create();
        transform->matrix = SatelliteLocalToWorld(ecef);
        if(!modelPath.empty())
        {
            if(auto model = m_models.ModelInstance(node))
            {
                const double modelScale = std::max(1.0e-6, scale);
                auto modelTransform = vsg::MatrixTransform::create();
                modelTransform->matrix = vsg::scale(modelScale, modelScale, modelScale);
                modelTransform->addChild(model);
                transform->addChild(modelTransform);
            }
        }
        if(transform->children.empty())
        {
            if(auto geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), 1.0f, color))
            {
                ScreenSizedNode sized;
                sized.transform = vsg::MatrixTransform::create();
                sized.ecef = ecef;
                sized.pixels = 6.0;
                m_view.UpdateBillboard(sized, billboardLookAt.get());
                sized.transform->addChild(geom);
                group->addChild(sized.transform);
                m_screenSized[node] = sized;
            }
        }
        transform->addChild(vsg::Group::create());
        group->addChild(transform);
        (void)name;
    };
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        const auto& state = m_view.SatelliteState(satellite);
        addOrbitAndMarker(*state.orbitPoints, state.orbitColor, state.orbitWidth,
                          state.hasPosition, state.position, state.name,
                          state.modelPath, state.scale);
        return;
    }
    if(auto* orbit = dynamic_cast<COribitImpl*>(node))
    {
        addOrbitAndMarker(orbit->OrbitPoints(), orbit->OrbitColor(), 3, false, {}, {}, {}, 1.0);
    }
}

ModelRenderer::~ModelRenderer() { Stop(); }

void ModelRenderer::Stop()
{
    if(m_modelLoader) m_modelLoader->Stop();
    for(auto& [node, object] : m_bindings)
    {
        auto* binding = object->cast<ModelBinding>();
        binding->resource.reset();
        binding->ticket = {};
        binding->instance = {};
    }
    m_bindings.clear();
    m_resourceChanges.clear();
    m_instancePending.clear();
    // The coordinator calls Stop before destroying GPU pass and scene modules.
    // Release CPU prototypes at the same point as the former loader member.
    m_modelLoader.reset();
}

void ModelRenderer::BeginFrame()
{
    m_modelBudget = 4;
    Resources().BeginFrame();
    m_sceneModelFlags = 0;
}

void ModelRenderer::EndFrame()
{
    if(m_modelLoader) m_modelLoader->EndFrame();
}

QImage ModelRenderer::Image(CPlotNodeBase* node) const
{
    auto* group = m_nodes.Find(node);
    auto* binding = group ? group->getObject<ModelBinding>(kModelBinding) : nullptr;
    return binding && binding->ticket && binding->ticket->status.load(std::memory_order_acquire) == ModelLoader::Status::Ready
        ? binding->ticket->image : QImage{};
}

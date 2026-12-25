#include "MapRendererInternal.h"

using namespace MapRendererDetail;

void MapRenderer::ConfigureLightingView(vsg::ref_ptr<vsg::View> view)
{
    m_lightingView = std::move(view);
    auto device = m_window->getDevice();
    // The installed VSG native shadow backend records on family 0. Do not submit
    // its command graph on an incompatible graphics queue family.
    m_shadowSupported = device && device->getPhysicalDevice()->getQueueFamily(VK_QUEUE_GRAPHICS_BIT) == 0;
    auto& state = m_lightingView->viewDependentState;
    vsg::ResourceRequirements requirements;
    requirements.shadowMapSize = {1024, 1024};
    requirements.numLightsRange = {8, 8};
    requirements.numShadowMapsRange = m_shadowSupported ? vsg::uivec2(1, 1) : vsg::uivec2(0, 0);
    // ResourceHints are merged with a 2048 default using max(). Initialize once
    // with the explicit budget instead of silently allocating larger targets.
    state->init(requirements);
    state->maxShadowDistance = 2000.0;
    state->shadowMapBias->value().constantBias = 0.0001f;
    state->shadowMapBias->value().slopeBias = 0.0005f;
    state->shadowMapBias->value().normalOffset = 0.002f;
    for(auto& shadow : state->shadowMaps)
    {
        auto raster = vsg::RasterizationState::create();
        raster->cullMode = VK_CULL_MODE_NONE;
        raster->depthBiasEnable = VK_TRUE;
        raster->depthBiasConstantFactor = -1.0f;
        raster->depthBiasSlopeFactor = -1.0f;
        // The distinct raster state also prevents VSG's state-only pipeline cache
        // from reusing an HDR color pipeline for a depth-only shadow render pass.
        shadow.view->overridePipelineStates = {raster, vsg::DepthStencilState::create()};
    }
    if(m_shadowSupported)
    {
        qInfo() << "Scene sun shadows: native 1 x 1024, near models only; Earth/sky/HUD excluded as casters";
    }
    else
    {
        qWarning() << "Scene sun shadows disabled: installed VSG requires graphics queue family 0; environment fill remains active";
    }
}

void MapRenderer::PrepareLightingCompile()
{
    struct ShadowStages : vsg::Visitor
    {
        void apply(vsg::Object& object) override { object.traverse(*this); }
        void apply(vsg::BindGraphicsPipeline& binding) override
        {
            for(auto& stage : binding.pipeline->stages)
            {
                if(stage->stage == VK_SHADER_STAGE_FRAGMENT_BIT) stage->mask &= kColorOnlyMask;
            }
        }
    } stages;
    // ShaderSet::getShaderStages in this VSG does not copy stage masks into newly
    // compiled variants. Set masks on actual pipelines, including newly loaded models.
    m_sceneRoot->accept(stages);
}

void MapRenderer::UpdateLightingView(double targetDistance, bool hdrActive)
{
    m_reflectionDistance = targetDistance;
    if(!m_lightingView)
    {
        m_reflectionWeight = 0.0f;
        return;
    }
    const auto inverseView = vsg::inverse(m_camera->viewMatrix->transform());
    const vsg::dvec3 eye(inverseView[3][0], inverseView[3][1], inverseView[3][2]);
    const auto forward = -vsg::normalize(vsg::dvec3(inverseView[2][0], inverseView[2][1], inverseView[2][2]));
    double distance = targetDistance;
    if(distance <= 0.0)
    {
        // MapControl stores center as eye+unit-forward. Its Distance() is supplied
        // by QtRender; native Trackball fallback can recover range from the Earth.
        if(vsg::length(eye) > 1.0e6)
        {
            const auto ground = GeoMath::IntersectEllipsoid(eye, forward);
            distance = ground ? vsg::length(*ground - eye) : 1.0e12;
        }
        else if(const auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            distance = vsg::length(lookAt->eye - lookAt->center);
        }
        else
        {
            distance = 1.0e12;
        }
    }
    m_reflectionDistance = distance;
    const vsg::dvec3 focus = eye + forward * distance;
    const vsg::dvec3 up = vsg::length(focus) > 1.0e6 ? vsg::normalize(focus) : vsg::dvec3(0.0, 0.0, 1.0);
    const bool map2d = m_appliedType == MAP_2D;
    const auto& night = m_lightNightColor;
    const bool modelIbl = m_modelEnvironment && m_modelEnvironment->Active();
    const bool hasModels = (m_sceneModelFlags & kModelLoaded) != 0;
    const auto projection = m_camera->projectionMatrix->transform();
    const bool perspective = !map2d && std::abs(projection[2][3] + 1.0) < 1.0e-6 && std::abs(projection[3][3]) < 1.0e-6;
    const bool wasReflecting = m_reflectionWeight > 0.0f;
    m_reflectionWeight = 0.0f;
    if(hdrActive && perspective && (m_sceneModelFlags & kModelReflections) != 0 && std::isfinite(distance) && distance > 0.0)
    {
        const float range = static_cast<float>(std::clamp((18000.0 - distance) / 6000.0, 0.0, 1.0));
        m_reflectionWeight = range * range * (3.0f - 2.0f * range);
    }
    if(!m_reflectionsLogged || wasReflecting != (m_reflectionWeight > 0.0f))
    {
        qInfo() << (m_reflectionWeight > 0.0f ? "Scene reflections: active" : "Scene reflections: inactive")
                << "distance" << distance << "weight" << m_reflectionWeight;
        m_reflectionsLogged = true;
    }
    const float local = !map2d && hasModels ? static_cast<float>(std::clamp((30000.0 - distance) / 20000.0, 0.0, 1.0)) : 0.0f;
    const float sunHeight = static_cast<float>(vsg::dot(up, -m_appliedSunDir));
    const float t = std::clamp((sunHeight + 0.06f) / 0.30f, 0.0f, 1.0f);
    const float daylight = t * t * (3.0f - 2.0f * t);
    const float nightMean = (night.fR + night.fG + night.fB) / 3.0f;
    const float nightScale = std::max(0.1f, nightMean);
    const vsg::vec3 nightTint(std::clamp(night.fR / nightScale, 0.2f, 2.0f),
        std::clamp(night.fG / nightScale, 0.2f, 2.0f), std::clamp(night.fB / nightScale, 0.2f, 2.0f));
    const auto environment = nightTint * (1.0f - daylight) + vsg::vec3(0.80f, 0.88f, 1.0f) * daylight;
    m_ambient->color = vsg::vec3(1.0f, 1.0f, 1.0f) * (1.0f - local) + environment * local;
    const float baseAmbient = std::clamp(0.036f + 0.10f * nightMean, 0.01f, 0.14f);
    m_ambient->intensity = map2d ? 0.75f : baseAmbient * (1.0f - local * 0.3f * (1.0f - daylight)) + local * 0.075f * daylight;
    // Two weak, unshadowed hemispherical approximations supply cool sky and warm
    // ground bounce. They complement PBR's base-color ambient term for metal backs.
    m_skyFill->direction = -up;
    m_skyFill->color = vsg::vec3(0.52f, 0.68f, 1.0f);
    m_skyFill->intensity = local * (0.015f + 0.25f * daylight);
    m_groundFill->direction = up;
    m_groundFill->color = vsg::vec3(0.65f, 0.53f, 0.40f);
    m_groundFill->intensity = local * (0.008f + 0.07f * daylight);
    // Keep fallback/non-PBR models lit in mixed scenes. UBO state 2 tells the IBL
    // shader that directional slots 1/2 are the private sky/ground fill pair.
    m_fillDraw->setAllChildren(local > 0.0f);
    if(modelIbl)
    {
        m_modelEnvironment->Update(inverseView, up, -m_appliedSunDir, night, map2d, local > 0.0f, m_reflectionWeight);
    }
    m_sunLight->color = vsg::vec3(1.0f, 1.0f, 1.0f) * (1.0f - local * (1.0f - daylight))
        + vsg::vec3(1.0f, 0.72f, 0.45f) * (local * (1.0f - daylight));
    m_sunLight->intensity = map2d ? 0.0f : 3.3f * (1.0f - local + local * daylight);
    const bool enabled = m_shadowSupported && hasModels && m_appliedType != MAP_2D
        && distance < 12000.0 && sunHeight > -0.03f;
    m_sunShadows->shadowMapCount = enabled ? 1 : 0;
    // Bound the native cascade independently of the astronomical main far plane.
    m_lightingView->viewDependentState->maxShadowDistance = std::clamp(distance * 1.5, 300.0, 18000.0);
    if(enabled != m_shadowActive)
    {
        qInfo() << "Scene sun shadows:" << (enabled ? "active" : "inactive")
                << "view distance" << distance << "shadow far" << m_lightingView->viewDependentState->maxShadowDistance;
        m_shadowActive = enabled;
    }
}

void MapRenderer::BindModelEnvironment(vsg::Node& instance)
{
    if(!m_modelEnvironment) m_modelEnvironment = std::make_unique<ModelEnvironment>();
    const bool bound = m_modelEnvironment->Bind(instance, m_window->getDevice());
    instance.setValue(kModelFlags, kModelLoaded | (bound ? kModelReflections : 0u));
}

bool MapRenderer::EnsureVisualDepth()
{
    if(m_visualDepthInitialization != VisualDepthInitialization::Pending)
    {
        return m_visualDepthInitialization == VisualDepthInitialization::Prepared;
    }
    // Capture runs on the render thread after the main frame's deviceWaitIdle.
    // Prepared means resources and pipelines exist; Ready() additionally needs
    // depth samples, so it cannot be used to decide whether Setup is necessary.
    m_visualDepthInitialization = VisualDepthInitialization::Failed;
    auto scene = m_worldGroup ? vsg::ref_ptr<vsg::Node>(m_worldGroup) : vsg::ref_ptr<vsg::Node>(m_sceneRoot);
    try
    {
        if(m_window && m_viewer && scene && m_visualDepth.Setup(m_window, scene) && m_visualDepth.Compile(m_viewer.get()))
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

void MapRenderer::CaptureVisualDepths()
{
    if(!m_scene)
    {
        return;
    }
    std::function<void(ISceneNode*)> collect = [&](ISceneNode* current)
    {
        if(!current)
        {
            return;
        }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current))
        {
            // Only this group's children consume its depth map. Added children are
            // picked up on the next traversal without disabling capture permanently.
            if(visual->Children().empty())
            {
                m_visualDepthMaps.erase(visual);
                return;
            }
            if(!EnsureVisualDepth())
            {
                m_visualDepthMaps.erase(visual);
                return;
            }
            const auto view = visual->ViewPoint();
            const auto eye = visual->PosIsGeo()
                ? GeoMath::GeodeticToEcef(view.stPos.dX, view.stPos.dY, view.stPos.dZ)
                : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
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
            if(m_visualDepth.Capture())
            {
                m_visualDepthMaps[visual] = m_visualDepth.Depth();
            }
            else
            {
                m_visualDepthMaps.erase(visual);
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
    if(m_scene->userRoot())
    {
        // userRoot already owns the map, as well as nodes attached directly to the scene.
        collect(m_scene->userRoot());
    }
    else if(m_scene->mapImpl())
    {
        collect(m_scene->mapImpl());
    }
}

void MapRenderer::MatchLighting(const MapBusinessState& map)
{
    if(!m_sunLight || !m_ambient || !m_scene || !m_scene->mapImpl())
    {
        return;
    }
    auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv());
    if(!env)
    {
        return;
    }
    // Refresh ephemerides before MatchSky/MatchPlanets. All rendered sun state uses this sample.
    m_skySnapshot = env->SnapshotSky();
    const auto& sun = m_skySnapshot.sun;
    vsg::dvec3 sunEcef(sun.GetX(), sun.GetY(), sun.GetZ());
    if(vsg::length(sunEcef) < 1.0)
    {
        sunEcef = vsg::dvec3(-0.4, -0.3, -0.8);
    }
    const auto dir = vsg::normalize(-sunEcef);
    if(vsg::length(dir - m_appliedSunDir) > 1.0e-4)
    {
        m_sunLight->direction = dir;
        m_appliedSunDir = dir;
    }
    m_lightNightColor = map.nightColor;
    const bool mapVisible = map.type != MAP_2D && m_scene->mapImpl()->IsVisible();
    m_atmosphereEnabled = mapVisible && map.atmosphere;
    const auto* background = env->BackgroundImpl();
    m_sunVisible = mapVisible && env->IsVisible() && background && background->IsVisible();
}

float MapRenderer::cloudWindPhase() const
{
    constexpr double twoPi = 6.28318530717958647692;
    const double turns = m_skySnapshot.simulationMjd / 18.0;
    return static_cast<float>((turns - std::floor(turns)) * twoPi);
}

float MapRenderer::waterWavePhase() const
{
    constexpr double twoPi = 6.28318530717958647692;
    const double turns = m_skySnapshot.simulationMjd * (86400.0 / 120.0);
    const float phase = static_cast<float>((turns - std::floor(turns)) * twoPi);
    return phase < twoPi ? phase : 0.0f;
}

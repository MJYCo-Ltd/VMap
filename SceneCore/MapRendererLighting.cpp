#include "MapRendererInternal.h"
#include "RenderPipeline.h"

using namespace MapRendererDetail;

LightingRenderer::LightingRenderer() = default;
LightingRenderer::~LightingRenderer() = default;

void LightingRenderer::Setup(vsg::Group& root, vsg::ref_ptr<vsg::Window> window)
{
    m_window = std::move(window);
    m_ambient = vsg::AmbientLight::create();
    m_ambient->intensity = 0.055f;
    m_sunLight = vsg::DirectionalLight::create();
    // PBR diffuse includes 1/pi; keep energy linear until the HDR output pass.
    m_sunLight->intensity = 3.3f;
    m_sunLight->direction = m_appliedSunDir;
    m_sunShadows = vsg::HardShadows::create(0);
    m_sunLight->shadowSettings = m_sunShadows;
    m_skyFill = vsg::DirectionalLight::create();
    m_groundFill = vsg::DirectionalLight::create();
    m_skyFill->intensity = 0.0f;
    m_groundFill->intensity = 0.0f;
    root.addChild(m_ambient);
    root.addChild(m_sunLight);
    m_fillDraw = vsg::Switch::create();
    m_fillDraw->addChild(false, m_skyFill);
    m_fillDraw->addChild(false, m_groundFill);
    root.addChild(m_fillDraw);
}

vsg::vec3 LightingRenderer::directLight() const
{
    return m_sunLight ? m_sunLight->color * m_sunLight->intensity : vsg::vec3(0.0f, 0.0f, 0.0f);
}

vsg::vec3 LightingRenderer::ambientLight() const
{
    return m_ambient ? m_ambient->color * m_ambient->intensity : vsg::vec3(0.0f, 0.0f, 0.0f);
}

void LightingRenderer::ConfigureLightingView(vsg::ref_ptr<vsg::View> view)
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

void LightingRenderer::PrepareLightingCompile(vsg::Group& root)
{
    ColorOnlyStages stages(kColorOnlyMask);
    // ShaderSet::getShaderStages in this VSG does not copy stage masks into newly
    // compiled variants. Set masks on actual pipelines, including newly loaded models.
    root.accept(stages);
}

void LightingRenderer::UpdateLightingView(const RenderViewport& viewport, uint32_t modelFlags,
                                          double targetDistance, bool hdrActive)
{
    m_reflectionDistance = targetDistance;
    if(!m_lightingView)
    {
        m_reflectionWeight = 0.0f;
        return;
    }
    const auto inverseView = vsg::inverse(viewport.camera->viewMatrix->transform());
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
        else if(const auto lookAt = viewport.camera->viewMatrix.cast<vsg::LookAt>())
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
    const bool map2d = viewport.type == MAP_2D;
    const auto& night = m_lightNightColor;
    const bool modelIbl = m_modelEnvironment && m_modelEnvironment->Active();
    const bool hasModels = (modelFlags & kModelLoaded) != 0;
    const auto projection = viewport.camera->projectionMatrix->transform();
    const bool perspective = !map2d && std::abs(projection[2][3] + 1.0) < 1.0e-6 && std::abs(projection[3][3]) < 1.0e-6;
    const bool wasReflecting = m_reflectionWeight > 0.0f;
    m_reflectionWeight = 0.0f;
    if(hdrActive && perspective && (modelFlags & kModelReflections) != 0 && std::isfinite(distance) && distance > 0.0)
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
    const bool enabled = m_shadowSupported && hasModels && viewport.type != MAP_2D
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

void LightingRenderer::BindModelEnvironment(vsg::Node& instance)
{
    if(!m_modelEnvironment) m_modelEnvironment = std::make_unique<ModelEnvironment>();
    const bool bound = m_modelEnvironment->Bind(instance, m_window->getDevice());
    instance.setValue(kModelFlags, kModelLoaded | (bound ? kModelReflections : 0u));
}

void LightingRenderer::MatchLighting(const SceneColor& night, const CSpaceEnvImpl::SkySnapshot& sky)
{
    const auto& sun = sky.sun;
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
    m_lightNightColor = night;
}

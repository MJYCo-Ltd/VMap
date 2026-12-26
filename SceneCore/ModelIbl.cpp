#include "ModelIbl.h"
#include "RenderMetadata.h"
#include "ModelSupport.h"

#include <vsg/all.h>
#include <QDebug>
#include <algorithm>
#include <map>
#include <string>
#include <utility>

namespace
{
constexpr const char* cacheKey = "vmapModelIblCache";
constexpr const char* originalPipelineKey = "vmapModelIblOriginalPipeline";
constexpr const char* environmentBindingKey = "vmapModelIblEnvironmentBinding";
constexpr const char* ownedModuleKey = "vmapModelIblModule";
constexpr const char* readOnlyModuleKey = "vmapModelIblDepthReadOnlyModule";

// Only the additions live here. All original material parsing, normal mapping,
// direct BRDFs, alpha tests and emission continue to come from the VSG module.
constexpr const char* indirectGlsl = R"glsl(
// VMAP_MODEL_IBL_V1
#pragma import_defines (VMAP_SSR_OPAQUE)
layout(set=2, binding=0) uniform samplerCube vmapDayIrradiance;
layout(set=2, binding=1) uniform samplerCube vmapDayGgx;
layout(set=2, binding=2) uniform samplerCube vmapDuskIrradiance;
layout(set=2, binding=3) uniform samplerCube vmapDuskGgx;
layout(set=2, binding=4) uniform sampler2D vmapBrdfLut;
layout(set=2, binding=5) uniform VmapEnvironment { vec4 p[4]; } vmapEnvironment;

vec3 vmapEnvironmentDirection(vec3 eyeDirection)
{
    return normalize(vec3(dot(vmapEnvironment.p[0].xyz, eyeDirection),
                          dot(vmapEnvironment.p[1].xyz, eyeDirection),
                          dot(vmapEnvironment.p[2].xyz, eyeDirection)));
}

bool vmapPrivateFill(int index, vec4 lightColor, vec3 direction)
{
    float mode = vmapEnvironment.p[3].w;
    if((abs(mode-2.0) > 0.1 && abs(mode-6.0) > 0.1) || (index != 1 && index != 2)) return false;
    vec3 expected = index == 1 ? vec3(0.52,0.68,1.0) : vec3(0.65,0.53,0.40);
    vec3 difference = abs(lightColor.rgb - expected);
    vec3 localDirection = vmapEnvironmentDirection(direction);
    float z = index == 1 ? 1.0 : -1.0;
    return max(difference.x,max(difference.y,difference.z)) < 0.00001 &&
           max(abs(localDirection.x),abs(localDirection.y)) < 0.0002 && abs(localDirection.z-z) < 0.0002;
}

vec3 vmapIndirect(vec3 n, vec3 v, vec3 base, vec3 f0, float metal, float roughness, float ao,
                  out float reflectionStrength)
{
    float nv = clamp(dot(n,v),0.0001,1.0);
    float rough = clamp(roughness,0.04,1.0);
    vec3 normalDirection = vmapEnvironmentDirection(n);
    vec3 reflectionDirection = vmapEnvironmentDirection(reflect(-v,n));
    vec3 dayWeight = vec3(max(vmapEnvironment.p[0].w,0.0)) + max(vmapEnvironment.p[3].rgb,vec3(0.0));
    float duskWeight = max(vmapEnvironment.p[1].w,0.0);
    vec3 irradiance = texture(vmapDayIrradiance,normalDirection).rgb * dayWeight +
                      texture(vmapDuskIrradiance,normalDirection).rgb * duskWeight;
    float lod = rough * max(vmapEnvironment.p[2].w,0.0);
    vec3 prefiltered = textureLod(vmapDayGgx,reflectionDirection,lod).rgb * dayWeight +
                       textureLod(vmapDuskGgx,reflectionDirection,lod).rgb * duskWeight;
    vec2 integratedBrdf = texture(vmapBrdfLut,vec2(nv,rough)).rg;
    vec3 fresnel = f0 + (max(vec3(1.0-rough),f0)-f0) * pow(1.0-nv,5.0);
    vec3 diffuseWeight = (vec3(1.0)-fresnel) * (1.0-clamp(metal,0.0,1.0));
    // Irradiance maps already include 1/pi. AO affects indirect light, never the shadow visibility.
    float visibility = clamp(ao,0.0,1.0);
    float specularAo = clamp(pow(nv+visibility,exp2(-16.0*rough-1.0))-1.0+visibility,0.0,1.0);
    reflectionStrength = clamp(max(fresnel.r,max(fresnel.g,fresnel.b))*specularAo,0.0,1.0);
    return irradiance * max(base,vec3(0.0)) * diffuseWeight * visibility +
           prefiltered * (f0*integratedBrdf.x+integratedBrdf.y) * specularAo;
}

)glsl";

constexpr const char* indirectCallGlsl = R"glsl(
    if(vmapEnvironment.p[3].w > 0.5)
    {
        vec3 iblBase = baseColor.rgb;
        vec3 iblF0 = specularEnvironmentR0;
        float iblMetal = metallic;
        float iblRoughness = perceptualRoughness;
#ifdef VSG_WORKFLOW_SPECGLOSS
        // Spec/gloss uses the original diffuse/specular factors and gloss alpha,
        // not the lossy metallic conversion used by VSG's legacy direct-light path.
        iblBase = diffuse.rgb * pbr.diffuseFactor.rgb * vertexColor.rgb;
        iblF0 = pbr.specularFactor.rgb;
        float gloss = pbr.specularFactor.a;
#ifdef VSG_SPECULAR_MAP
        iblF0 *= specular_texel.rgb;
        gloss *= specular_texel.a;
#endif
        iblMetal = 0.0;
        iblRoughness = 1.0-clamp(gloss,0.0,1.0);
#endif
        color += vmapIndirect(n,v,iblBase,clamp(iblF0,vec3(0.0),vec3(1.0)),
                              iblMetal,iblRoughness,ambientOcclusion,vmapSsrStrength);
        vmapSsrRoughness = iblRoughness;
    }

)glsl";

constexpr const char* reflectionTagGlsl = R"glsl(
#ifdef VMAP_SSR_OPAQUE
    // This variant is only enabled for a known non-blending color pipeline.
    // Preserve every original alpha path unless near HDR explicitly requests it.
    if(vmapEnvironment.p[3].w >= 4.5 && baseColor.a >= 1.0-0.000001)
    {
        float roughIdx = round(clamp(vmapSsrRoughness,0.0,1.0)*31.0);
        float strength = any(greaterThan(emissive,vec3(0.00001))) ? 0.0 : vmapSsrStrength;
        float strengthIdx = round(clamp(strength,0.0,1.0)*31.0);
        outColor.a = -(1.0+(roughIdx*32.0+strengthIdx)/1024.0);
    }
#endif
)glsl";

constexpr const char* pcfGlsl = R"glsl(
// Compare the receiver plane at each texel center. A bilinear shadow lookup
// with a single reference depth also compares its four texels at that depth,
// so merely correcting the nine old tap centers still leaves slope stripes.
// Keep VSG's existing receiver bias and reverse-Z LESS coverage comparison.
float vmapShadowPcf(vec3 coordinate, vec3 receiverDx, vec3 receiverDy, int layer)
{
    ivec3 dimensions = textureSize(sampler2DArrayShadow(shadowMaps,shadowMapShadowSampler),0);
    vec2 texel = 1.0/vec2(dimensions.xy);
    float determinant = receiverDx.x*receiverDy.y-receiverDx.y*receiverDy.x;
    float areaScale = length(receiverDx.xy)*length(receiverDy.xy);
    if(isnan(determinant) || isinf(determinant) ||
       abs(determinant) <= max(1e-20,areaScale*1e-3))
        return texture(sampler2DArrayShadow(shadowMaps,shadowMapShadowSampler),
                       vec4(coordinate.xy,float(layer),coordinate.z));
    vec2 depthPerTexel = vec2(receiverDx.z*receiverDy.y-receiverDy.z*receiverDx.y,
                             receiverDy.z*receiverDx.x-receiverDx.z*receiverDy.x)/determinant*texel;
    if(any(isnan(depthPerTexel)) || any(isinf(depthPerTexel)))
        return texture(sampler2DArrayShadow(shadowMaps,shadowMapShadowSampler),
                       vec4(coordinate.xy,float(layer),coordinate.z));
    // Do not extend an unstable/grazing plane across a large depth interval.
    // Trim its kernel rather than clamping the reference or adding a large
    // bias, which would detach contact shadows. Depth is in shadow [0,1].
    float depthLimit = min(0.002,max(1e-6,4.0*max(abs(receiverDx.z),abs(receiverDy.z))));
    vec2 position = coordinate.xy*vec2(dimensions.xy)-0.5;
    vec2 origin = floor(position+0.5);
    float coverage = 0.0;
    float totalWeight = 0.0;
    for(int y=-2;y<=2;++y)
    {
        for(int x=-2;x<=2;++x)
        {
            vec2 index = origin+vec2(x,y);
            if(any(lessThan(index,vec2(0.0))) || any(greaterThanEqual(index,vec2(dimensions.xy)))) continue;
            vec2 delta = index-position;
            float depthChange = dot(depthPerTexel,delta);
            float reference = coordinate.z+depthChange;
            if(abs(depthChange) >= depthLimit || reference < 0.0 || reference > 1.0) continue;
            // Compact symmetric quartic weights vanish smoothly at 2.5 texels;
            // crossing a texel boundary never snaps the kernel or its slope.
            vec2 weight = max(vec2(0.0),vec2(1.0)-delta*delta/6.25);
            weight *= weight;
            float w = weight.x*weight.y*(1.0-smoothstep(0.75*depthLimit,depthLimit,abs(depthChange)));
            vec2 uv = (index+0.5)*texel;
            coverage += w*texture(sampler2DArrayShadow(shadowMaps,shadowMapShadowSampler),
                                  vec4(uv,float(layer),reference));
            totalWeight += w;
        }
    }
    return totalWeight > 1e-6 ? coverage/totalWeight :
        texture(sampler2DArrayShadow(shadowMaps,shadowMapShadowSampler),
                vec4(coordinate.xy,float(layer),coordinate.z));
}

)glsl";

std::string Normalize(std::string text)
{
    text.erase(std::remove(text.begin(),text.end(),'\r'),text.end());
    return text;
}

bool ReplaceOnce(std::string& text, const std::string& anchor, const std::string& replacement)
{
    const auto position = text.find(anchor);
    if(position == std::string::npos || text.find(anchor,position+anchor.size()) != std::string::npos) return false;
    text.replace(position,anchor.size(),replacement);
    return true;
}

std::string StandardPbrSource()
{
    auto shader = vsg::createPhysicsBasedRenderingShaderSet();
    for(const auto& stage : shader->stages)
        if(stage->stage == VK_SHADER_STAGE_FRAGMENT_BIT && stage->module) return Normalize(stage->module->source);
    return {};
}

std::string MakeShadowFragment(const std::string& canonical, bool directionalOnly)
{
    if(canonical.find("#define VIEW_DESCRIPTOR_SET 0") == std::string::npos ||
       canonical.find("#define MATERIAL_DESCRIPTOR_SET 1") == std::string::npos ||
       canonical.find("uniform PbrMaterial") == std::string::npos ||
       canonical.find("vec3 specularEnvironmentR0 = specularColor.rgb;") == std::string::npos) return {};
    std::string result = canonical;
    const std::string hardStart = "// Start of include code : shadows_hard.glsl\n";
    const std::string hardEnd = "// End of include code : shadows_hard.glsl";
    const auto begin = result.find(hardStart);
    const auto end = result.find(hardEnd);
    if(begin == std::string::npos || end == std::string::npos || end <= begin ||
       result.find(hardStart,begin+hardStart.size()) != std::string::npos) return {};
    std::string hard = result.substr(begin,end-begin);
    const std::string comparison = "texture(sampler2DArrayShadow(shadowMaps, shadowMapShadowSampler), vec4(sm_tc.st, shadowMapIndex, sm_tc.z)).r";
    const auto replacePair = [&](const std::string& anchor,const std::string& replacement) {
        const auto first = hard.find(anchor);
        const auto second = first == std::string::npos ? first : hard.find(anchor,first+anchor.size());
        if(first == std::string::npos || second == std::string::npos ||
           hard.find(anchor,second+anchor.size()) != std::string::npos) return false;
        hard.replace(second,anchor.size(),replacement);
        hard.replace(first,anchor.size(),replacement);
        return true;
    };
    // Derivatives must be evaluated before any cascade-coverage branch/return.
    // Transform the same receiver's derivatives analytically for each cascade,
    // including the perspective divide used by spot-light shadow maps.
    const std::string count = "    int shadowMapCount = int(shadowMapSettings.r);";
    const std::string projection = "        sm_tc = vec4(sm_tc.xyz / sm_tc.w, 1.0);";
    if(!replacePair(comparison,"vmapShadowPcf(sm_tc.xyz,vmapShadowDx,vmapShadowDy,shadowMapIndex)") ||
       !replacePair(count,count+"\n    vec3 vmapReceiverDx = dFdx(shadowEyePos);\n    vec3 vmapReceiverDy = dFdy(shadowEyePos);") ||
       !replacePair(projection,
           "        vec4 vmapProjectedDx = sm_matrix*vec4(vmapReceiverDx,0.0);\n"
           "        vec4 vmapProjectedDy = sm_matrix*vec4(vmapReceiverDy,0.0);\n"
           "        float vmapInvW = 1.0/sm_tc.w;\n"+projection+
           "\n        vec3 vmapShadowDx = (vmapProjectedDx.xyz-sm_tc.xyz*vmapProjectedDx.w)*vmapInvW;\n"
           "        vec3 vmapShadowDy = (vmapProjectedDy.xyz-sm_tc.xyz*vmapProjectedDy.w)*vmapInvW;")) return {};
    if(directionalOnly)
    {
        // Earth only changes its solar receiver; preserve stock spot shadows.
        const std::string spot = "float calculateShadowCoverageForSpotLightHard(";
        const auto originalSpot = result.find(spot,begin);
        const auto patchedSpot = hard.find(spot);
        if(originalSpot == std::string::npos || originalSpot >= end || patchedSpot == std::string::npos) return {};
        hard.replace(patchedSpot,std::string::npos,result.substr(originalSpot,end-originalSpot));
    }
    hard.insert(hardStart.size(),pcfGlsl);
    result.replace(begin,end-begin,hard);
    return result;
}

std::string MakeFragment(const std::string& canonical)
{
    std::string result = MakeShadowFragment(canonical,false);
    if(result.empty()) return {};
    const std::string ambient = "color += (baseColor.rgb * ambient_color.rgb) * (ambient_color.a * ambientOcclusion);";
    if(!ReplaceOnce(result,"void main()",std::string(indirectGlsl)+"void main()") ||
       !ReplaceOnce(result,"void main()\n{","void main()\n{\n    float vmapSsrRoughness = 1.0;\n    float vmapSsrStrength = 0.0;") ||
       !ReplaceOnce(result,ambient,"if(vmapEnvironment.p[3].w < 0.5) "+ambient) ||
       !ReplaceOnce(result,"    // index used to step through the shadowMaps array",std::string(indirectCallGlsl)+
           "    // index used to step through the shadowMaps array") ||
       !ReplaceOnce(result,"    outColor = vec4(color, baseColor.a);",
           "    outColor = vec4(color, baseColor.a);\n"+std::string(reflectionTagGlsl))) return {};
    const auto directional = result.find("    if (numDirectionalLights>0)");
    const auto point = result.find("    if (numPointLights>0)",directional);
    if(directional == std::string::npos || point == std::string::npos) return {};
    std::string direct = result.substr(directional,point-directional);
    const std::string skip = "            // if light is too shadowed to effect the rendering skip it";
    if(!ReplaceOnce(direct,skip,"            if(vmapPrivateFill(i,lightColor,direction)) continue;\n"+skip)) return {};
    result.replace(directional,point-directional,direct);
    return result;
}

class PipelineCache : public vsg::Inherit<vsg::Object, PipelineCache>
{
public:
    explicit PipelineCache(vsg::ref_ptr<vsg::DescriptorSetLayout> layout) : environmentLayout(std::move(layout)),
        canonical(StandardPbrSource()), fragment(MakeFragment(canonical)) {}

    vsg::ref_ptr<vsg::DescriptorSetLayout> environmentLayout;
    std::string canonical, fragment;
    std::map<vsg::ref_ptr<vsg::GraphicsPipeline>,vsg::ref_ptr<vsg::GraphicsPipeline>> pipelines;
    std::map<std::pair<vsg::ref_ptr<vsg::ShaderModule>,bool>,vsg::ref_ptr<vsg::ShaderModule>> modules;
    std::size_t skipped{0};

    vsg::ref_ptr<vsg::GraphicsPipeline> Get(vsg::ref_ptr<vsg::GraphicsPipeline> source)
    {
        if(!source) return {};
        if(auto original = source->getRefObject<vsg::GraphicsPipeline>(originalPipelineKey)) source = original;
        if(auto found = pipelines.find(source); found != pipelines.end()) return found->second;
        const auto fail = [&]() -> vsg::ref_ptr<vsg::GraphicsPipeline> {
            pipelines[source] = {};
            ++skipped;
            return {};
        };
        if(fragment.empty() || !source->layout || source->layout->setLayouts.size() != 2) return fail();
        bool opaque = false;
        for(const auto& state : source->pipelineStates)
        {
            if(auto blend = state.cast<vsg::ColorBlendState>())
            {
                opaque = !blend->logicOpEnable && blend->attachments.size() == 1 &&
                    !blend->attachments.front().blendEnable &&
                    (blend->attachments.front().colorWriteMask & VK_COLOR_COMPONENT_A_BIT);
                break;
            }
        }
        for(const auto& state : source->pipelineStates)
        {
            if(auto samples = state.cast<vsg::MultisampleState>(); samples &&
               (samples->alphaToCoverageEnable || samples->alphaToOneEnable)) opaque = false;
            if(auto depth = state.cast<vsg::DepthStencilState>(); depth && !depth->depthWriteEnable) opaque = false;
        }
        auto stages = source->stages;
        bool patched = false;
        for(auto& stage : stages)
        {
            if(stage->stage != VK_SHADER_STAGE_FRAGMENT_BIT) continue;
            if(patched || !stage->module || Normalize(stage->module->source) != canonical) return fail();
            const auto moduleKey = std::make_pair(stage->module,opaque);
            auto found = modules.find(moduleKey);
            vsg::ref_ptr<vsg::ShaderModule> module;
            if(found != modules.end()) module = found->second;
            else
            {
                auto hints = stage->module->hints ? vsg::ShaderCompileSettings::create(*stage->module->hints) :
                    vsg::ShaderCompileSettings::create();
                if(opaque) hints->defines.insert("VMAP_SSR_OPAQUE");
                else hints->defines.values.erase("VMAP_SSR_OPAQUE");
                // A source-only module is intentional: copying code would silently reuse old SPIR-V.
                module = vsg::ShaderModule::create(fragment,hints);
                module->setValue(ownedModuleKey,true);
                modules.emplace(moduleKey,module);
            }
            auto copy = vsg::ShaderStage::create(*stage);
            copy->module = module; // copy preserves flags, mask, entry point and specialization constants.
            stage = copy;
            patched = true;
        }
        if(!patched) return fail();
        auto sets = source->layout->setLayouts;
        sets.push_back(environmentLayout);
        auto layout = vsg::PipelineLayout::create(sets,source->layout->pushConstantRanges,source->layout->flags);
        auto pipeline = vsg::GraphicsPipeline::create(layout,stages,source->pipelineStates,source->subpass);
        pipeline->setObject(originalPipelineKey,source);
        pipelines.emplace(source,pipeline);
        return pipeline;
    }
};

// Change only the layout operand. Keep each instance's original descriptor sets
// and dynamic offsets; in particular, never cache a view-dependent binding.
bool Retarget(vsg::ref_ptr<vsg::StateCommand>& command, vsg::ref_ptr<vsg::PipelineLayout> layout)
{
    vsg::ref_ptr<vsg::PipelineLayout> old;
    uint32_t endSet = 0;
    if(auto bind = command.cast<vsg::BindDescriptorSet>()) { old=bind->layout; endSet=bind->firstSet+1; }
    else if(auto binds = command.cast<vsg::BindDescriptorSets>()) { old=binds->layout; endSet=binds->firstSet+static_cast<uint32_t>(binds->descriptorSets.size()); }
    else if(auto view = command.cast<vsg::BindViewDescriptorSets>()) { old=view->layout; endSet=view->firstSet+1; }
    else return true;
    if(!old || endSet > 3) return false;
    const auto compatible = old->computeCompatibility(*layout);
    if(!compatible.first || compatible.second < endSet) return false;
    if(old == layout) return true;
    if(auto bind = command.cast<vsg::BindDescriptorSet>())
    {
        auto copy = vsg::BindDescriptorSet::create(bind->pipelineBindPoint,layout,bind->firstSet,bind->descriptorSet);
        copy->dynamicOffsets=bind->dynamicOffsets; copy->slot=bind->slot; command=copy;
    }
    else if(auto binds = command.cast<vsg::BindDescriptorSets>())
    {
        auto copy = vsg::BindDescriptorSets::create(binds->pipelineBindPoint,layout,binds->firstSet,binds->descriptorSets);
        copy->dynamicOffsets=binds->dynamicOffsets; copy->slot=binds->slot; command=copy;
    }
    else if(auto view = command.cast<vsg::BindViewDescriptorSets>())
    {
        auto copy = vsg::BindViewDescriptorSets::create(view->pipelineBindPoint,layout,view->firstSet);
        copy->slot=view->slot; command=copy;
    }
    return true;
}

bool EnvironmentLayoutValid(const vsg::DescriptorSetLayout& layout)
{
    for(uint32_t i=0;i<6;++i)
    {
        auto found = std::find_if(layout.bindings.begin(),layout.bindings.end(),[&](const auto& b) { return b.binding==i; });
        const auto type = i==5 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        if(found==layout.bindings.end() || found->descriptorType!=type || found->descriptorCount!=1 ||
           !(found->stageFlags&VK_SHADER_STAGE_FRAGMENT_BIT)) return false;
    }
    return true;
}
}

vsg::ShaderStages ModelIbl::ForDepthReadOnly(const vsg::GraphicsPipeline& pipeline)
{
    auto stages = pipeline.stages;
    for(auto& stage : stages)
    {
        if(stage->stage != VK_SHADER_STAGE_FRAGMENT_BIT || !stage->module || !stage->module->hints) continue;
        bool owned = false;
        stage->module->getValue(ownedModuleKey,owned);
        if(!owned || !stage->module->hints->defines.count("VMAP_SSR_OPAQUE")) continue;
        // Scope this cache to our source module. The read-only module owns no
        // source/view/pipeline reference, and its compiled SPIR-V is reused by
        // both depth-off consumers and subsequent instances.
        auto module = stage->module->getRefObject<vsg::ShaderModule>(readOnlyModuleKey);
        if(!module)
        {
            auto hints = vsg::ShaderCompileSettings::create(*stage->module->hints);
            hints->defines.values.erase("VMAP_SSR_OPAQUE");
            module = vsg::ShaderModule::create(stage->module->source,hints);
            module->setValue(ownedModuleKey,true);
            stage->module->setObject(readOnlyModuleKey,module);
        }
        auto copy = vsg::ShaderStage::create(*stage);
        copy->module = module; // Preserve mask, entry point and specialization constants.
        stage = copy;
    }
    return stages;
}

vsg::ref_ptr<vsg::ShaderSet> ModelIbl::EarthSurfaceShaderSet()
{
    static auto shader = [] {
        // A fresh ShaderSet owns its stages and variants. Do not patch the
        // shared scene/model shader or inherit vsgCs' four-UV shader override.
        auto result = vsg::createPhysicsBasedRenderingShaderSet();
        for(auto& stage : result->stages)
        {
            if(stage->stage != VK_SHADER_STAGE_FRAGMENT_BIT || !stage->module) continue;
            const auto fragment = MakeShadowFragment(Normalize(stage->module->source),true);
            if(fragment.empty())
            {
                qWarning() << "Earth surface shadows: unsupported native PBR source; keeping original receiver";
                return result;
            }
            auto hints = stage->module->hints ? vsg::ShaderCompileSettings::create(*stage->module->hints) :
                vsg::ref_ptr<vsg::ShaderCompileSettings>();
            auto copy = vsg::ShaderStage::create(*stage);
            copy->module = vsg::ShaderModule::create(fragment,hints);
            stage = copy;
            result->variants.clear();
            qInfo() << "Earth surface shadows: receiver-plane PCF 5x5 support 2.5 texels; native lighting/layout retained";
            return result;
        }
        qWarning() << "Earth surface shadows: native fragment source unavailable; keeping original receiver";
        return result;
    }();
    return shader;
}

bool ModelIbl::Bind(vsg::Node& root, vsg::ref_ptr<vsg::DescriptorSet> environment)
{
    if(!environment || !environment->setLayout || !EnvironmentLayoutValid(*environment->setLayout)) return false;
    auto cache = environment->getRefObject<PipelineCache>(cacheKey);
    if(!cache || cache->environmentLayout != environment->setLayout)
    {
        cache = PipelineCache::create(environment->setLayout);
        environment->setObject(cacheKey,cache);
    }
    struct BindVisitor : vsg::Visitor
    {
        PipelineCache& cache;
        vsg::ref_ptr<vsg::DescriptorSet> environment;
        vsg::ref_ptr<vsg::PipelineLayout> active;
        std::size_t bound{0}, changed{0}, incompatible{0};
        struct Change
        {
            vsg::StateGroup* group;
            vsg::StateCommands commands;
            vsg::ref_ptr<ModelSupport::OriginalCommands> saved;
        };
        std::vector<Change> changes;
        BindVisitor(PipelineCache& c,vsg::ref_ptr<vsg::DescriptorSet> e) : cache(c),environment(std::move(e)) {}
        void apply(vsg::Node& node) override { node.traverse(*this); }
        void apply(vsg::Command&) override {} // Never mutate shared draw or state commands outside StateGroups.
        void apply(vsg::StateGroup& group) override
        {
            const auto previous = active;
            auto commands = group.stateCommands;
            bool localPipeline = false;
            for(auto& command : commands)
            {
                if(auto bind = command.cast<vsg::BindGraphicsPipeline>())
                {
                    auto pipeline = cache.Get(bind->pipeline);
                    active = pipeline ? pipeline->layout : vsg::ref_ptr<vsg::PipelineLayout>();
                    localPipeline = active.valid();
                    if(pipeline && pipeline != bind->pipeline)
                    {
                        auto replacement = vsg::BindGraphicsPipeline::create(pipeline);
                        replacement->slot=bind->slot; command=replacement;
                    }
                }
            }
            if(active)
            {
                bool valid = true;
                vsg::ref_ptr<vsg::StateCommand> existingEnvironment;
                for(auto& command : commands)
                {
                    bool owned = false;
                    command->getValue(environmentBindingKey,owned);
                    if(owned) { existingEnvironment=command; continue; }
                    valid = Retarget(command,active) && valid;
                }
                auto* saved = group.getObject<ModelSupport::OriginalCommands>(RenderMetadata::ModelOriginalMaterial);
                vsg::ref_ptr<ModelSupport::OriginalCommands> savedCopy;
                if(saved)
                {
                    savedCopy=ModelSupport::OriginalCommands::create();
                    savedCopy->commands=saved->commands; savedCopy->tinted=saved->tinted;
                    for(auto& c : savedCopy->commands) valid=Retarget(c,active)&&valid;
                    for(auto& c : savedCopy->tinted) valid=Retarget(c,active)&&valid;
                }
                if(valid)
                {
                    if(localPipeline)
                    {
                        commands.erase(std::remove(commands.begin(),commands.end(),existingEnvironment),commands.end());
                        auto existing = existingEnvironment.cast<vsg::BindDescriptorSet>();
                        if(existing && existing->descriptorSet==environment && existing->layout==active)
                            commands.push_back(existingEnvironment);
                        else
                        {
                            auto binding = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS,active,2,environment);
                            binding->setValue(environmentBindingKey,true);
                            commands.push_back(binding);
                        }
                        ++bound;
                    }
                    if(commands != group.stateCommands)
                    {
                        changes.push_back({&group,std::move(commands),savedCopy});
                        ++changed;
                    }
                }
                else { active={}; ++incompatible; }
            }
            for(auto& child : group.children) child->accept(*this);
            active=previous;
        }
    } visitor(*cache,environment);
    root.accept(visitor);
    // A child can inherit its parent's pipeline. Commit as one operation so an
    // incompatible custom binding cannot leave that child using half an upgrade.
    if(visitor.incompatible)
    {
        qWarning() << "Model IBL kept model unchanged: incompatible descriptor groups=" << visitor.incompatible;
        return false;
    }
    for(auto& change : visitor.changes)
    {
        change.group->stateCommands=std::move(change.commands);
        if(change.saved) change.group->setObject(RenderMetadata::ModelOriginalMaterial,change.saved);
    }
    if(visitor.changed)
        qInfo() << "Model IBL:" << visitor.bound << "PBR groups, scoped pipelines=" << cache->pipelines.size()-cache->skipped
            << "GGX split-sum; receiver-plane PCF 5x5 support 2.5 texels; source SPIR-V rebuilt";
    return visitor.bound != 0;
}

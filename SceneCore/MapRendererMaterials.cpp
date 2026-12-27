#include "MapRendererInternal.h"
#include "SceneRuntime.h"

namespace MapRendererDetail
{
uint32_t SceneModelFlags(vsg::Node& root)
{
    struct FindModels : vsg::Visitor
    {
        uint32_t flags{0};
        void apply(vsg::Node& node) override
        {
            if(flags == (kModelLoaded | kModelReflections)) return;
            uint32_t model = 0;
            if(node.getValue(kModelFlags, model)) flags |= model;
            else node.traverse(*this);
        }
        void apply(vsg::Command&) override {}
        void apply(vsg::StateCommand&) override {}
    } find;
    root.accept(find);
    return find.flags;
}

vsg::ref_ptr<vsg::ShaderSet> ScenePbrShaderSet()
{
    // Builder supplies one UV array. Never inherit the Cesium four-UV MODEL shader.
    return SceneRuntime::Current().pbr;
}

vsg::ref_ptr<vsg::ShaderSet> SkyShaderSet()
{
    return SceneRuntime::Current().sky;
}

vsg::ref_ptr<vsg::Options> SceneOptions(const QString& modelDirectory)
{
    auto options = vsg::Options::create();
    auto env = SceneRuntime::Current().Environment();
    options->paths = env->options->paths;
    options->shaderSets = env->options->shaderSets;
    options->sharedObjects = env->options->sharedObjects;
    options->shaderSets["pbr"] = ScenePbrShaderSet();
    options->shaderSets["flat"] = SkyShaderSet();
    options->add(vsgXchange::all::create());
    if(!modelDirectory.isEmpty()) ModelSupport::ConfigureOptions(*options, modelDirectory);
    return options;
}

vsg::ref_ptr<vsg::StateGroup> CreateSkyStateGroup()
{
    auto config = vsg::GraphicsPipelineConfigurator::create(SkyShaderSet());
    auto material = config->shaderSet->getDescriptorBinding("material").data;
    if(!material) material = vsg::PhongMaterialValue::create();
    config->assignDescriptor("material", material);
    config->enableArray("vsg_Vertex", VK_VERTEX_INPUT_RATE_VERTEX, 12);
    config->enableArray("vsg_Normal", VK_VERTEX_INPUT_RATE_VERTEX, 12);
    config->enableArray("vsg_TexCoord0", VK_VERTEX_INPUT_RATE_VERTEX, 8);
    config->enableArray("vsg_Color", VK_VERTEX_INPUT_RATE_VERTEX, 16);
    for(auto& state : config->pipelineStates)
    {
        if(auto raster = state.cast<vsg::RasterizationState>())
        {
            raster->cullMode = VK_CULL_MODE_NONE;
        }
    }
    auto options = SceneOptions();
    if(options->sharedObjects)
    {
        options->sharedObjects->share(config, [](auto pipeline) { pipeline->init(); });
    }
    else
    {
        config->init();
    }
    auto group = vsg::StateGroup::create();
    config->copyTo(group->stateCommands, options->sharedObjects);
    group->prototypeArrayState = config->getSuitableArrayState();
    return group;
}

vsg::ref_ptr<vsg::Builder> CreatePbrBuilder()
{
    auto builder = vsg::Builder::create();
    builder->options = SceneOptions();
    builder->shaderSet = ScenePbrShaderSet();
    return builder;
}

void InitPbrState(vsg::StateInfo& state)
{
    state.lighting = true;
}

vsg::ref_ptr<vsg::StateGroup> CreatePbrStateGroup(vsg::Builder* builder, vsg::StateInfo state)
{
    if(!builder)
    {
        return {};
    }
    if(auto group = builder->createStateGroup(state))
    {
        return group;
    }
    if(state.blending)
    {
        state.blending = false;
        return builder->createStateGroup(state);
    }
    return {};
}

vsg::ref_ptr<vsg::PbrMaterialValue> MakePbrMaterial(const SceneColor& color, float metallic, float roughness, bool emissive)
{
    auto material = vsg::PbrMaterialValue::create();
    material->value().baseColorFactor = vsg::vec4(1.0f, 1.0f, 1.0f, 1.0f);
    material->value().metallicFactor = metallic;
    material->value().roughnessFactor = roughness;
    material->value().emissiveFactor = emissive
        ? vsg::vec4(color.fR * 0.65f, color.fG * 0.65f, color.fB * 0.65f, 1.0f)
        : vsg::vec4(0.0f, 0.0f, 0.0f, 1.0f);
    material->value().alphaMask = color.fA < 0.999f ? 0.0f : 1.0f;
    material->value().alphaMaskCutoff = 0.5f;
    return material;
}

namespace
{
constexpr const char* kPlotTintOriginal = "vmapPlotTintOriginalData";
constexpr const char* kPlotTintMaterial = "vmapPlotTintMaterial";
class PlotTintData : public vsg::Inherit<vsg::Object, PlotTintData>
{
public:
    vsg::ref_ptr<vsg::Data> original;
    const vsg::Data* applied{};
};

}

void ReplaceDescriptorMaterial(vsg::DescriptorSet* descriptorSet, const vsg::ref_ptr<vsg::PbrMaterialValue>& material)
{
    if(!descriptorSet || !material)
    {
        return;
    }
    for(auto& descriptor : descriptorSet->descriptors)
    {
        auto* buffer = descriptor ? descriptor->cast<vsg::DescriptorBuffer>() : nullptr;
        if(!buffer)
        {
            continue;
        }
        for(auto& info : buffer->bufferInfoList)
        {
            if(info && info->data && (info->data->cast<vsg::PhongMaterialValue>() || info->data->cast<vsg::PbrMaterialValue>()))
            {
                info->data = material;
            }
        }
    }
}

void ReplaceGroupMaterial(vsg::StateGroup& group, const vsg::ref_ptr<vsg::PbrMaterialValue>& material)
{
    for(auto& command : group.stateCommands)
    {
        if(auto* bind = command ? command->cast<vsg::BindDescriptorSet>() : nullptr)
        {
            ReplaceDescriptorMaterial(bind->descriptorSet, material);
        }
        if(auto* binds = command ? command->cast<vsg::BindDescriptorSets>() : nullptr)
        {
            for(auto& descriptorSet : binds->descriptorSets)
            {
                ReplaceDescriptorMaterial(descriptorSet, material);
            }
        }
    }
}

class PbrMaterialVisitor : public vsg::Visitor
{
public:
    explicit PbrMaterialVisitor(vsg::ref_ptr<vsg::PbrMaterialValue> material):
        m_material(std::move(material))
    {
    }

    void apply(vsg::StateGroup& group) override
    {
        ReplaceGroupMaterial(group, m_material);
        group.traverse(*this);
    }

    void apply(vsg::Node& node) override
    {
        if(ModelSupport::IsInstance(node)) return;
        node.traverse(*this);
    }

private:
    vsg::ref_ptr<vsg::PbrMaterialValue> m_material;
};

void ApplyPbrMaterial(vsg::Node* node, const SceneColor& color, float metallic, float roughness, bool emissive)
{
    if(!node)
    {
        return;
    }
    PbrMaterialVisitor visitor(MakePbrMaterial(color, metallic, roughness, emissive));
    node->accept(visitor);
}

bool RecolorBufferInfos(vsg::BufferInfoList& arrays, const vsg::vec4& color)
{
    bool replaced = false;
    for(auto& info : arrays)
    {
        if(!info || !info->data)
        {
            continue;
        }
        auto* colors = info->data->cast<vsg::vec4Array>();
        if(!colors)
        {
            continue;
        }
        auto* saved = info->getObject<PlotTintData>(kPlotTintOriginal);
        if(!saved)
        {
            auto created = PlotTintData::create();
            info->setObject(kPlotTintOriginal, created);
            saved = created;
        }
        if(info->data.get() != saved->applied) saved->original = info->data;
        // Check ownership before taking a temporary ref. The original array is
        // retained on first tint; our isolated dynamic array is reused afterward.
        const bool copy = colors->referenceCount() > 1 || colors->properties.dataVariance < vsg::DYNAMIC_DATA;
        vsg::ref_ptr<vsg::vec4Array> target(colors);
        if(copy)
        {
            target = vsg::vec4Array::create(colors->size());
            target->properties = colors->properties;
            target->properties.dataVariance = vsg::DYNAMIC_DATA;
            info->data = target;
            replaced = true;
        }
        saved->applied = info->data.get();
        bool changed = replaced;
        for(std::size_t i = 0; i < target->size(); ++i)
        {
            if((*target)[i] != color)
            {
                (*target)[i] = color;
                changed = true;
            }
        }
        if(changed)
        {
            target->dirty();
        }
    }
    return replaced;
}

class PlotVertexColorVisitor : public vsg::Visitor
{
public:
    PlotVertexColorVisitor(const vsg::vec4& color, vsg::ref_ptr<vsg::PbrMaterialValue> material,
                          bool emissive, bool& compileNeeded):
        m_color(color),
        m_material(std::move(material)),
        m_emissive(emissive),
        m_compileNeeded(compileNeeded)
    {
    }

    void apply(vsg::StateGroup& group) override
    {
        auto* original = group.getObject<ModelSupport::OriginalCommands>(RenderMetadata::ModelOriginalMaterial);
        if(!original)
        {
            auto saved = ModelSupport::OriginalCommands::create();
            saved->commands = group.stateCommands;
            group.setObject(RenderMetadata::ModelOriginalMaterial, saved);
            original = saved;
        }
        auto* applied = group.getObject<vsg::PbrMaterialValue>(kPlotTintMaterial);
        if(!applied || m_material->compare(*applied) != 0 || group.stateCommands != original->tinted)
        {
            // Reuse the model material isolation and restoration contract. White
            // tint clones only material descriptors; replace those new values
            // with the existing plot material before they are ever compiled.
            for(std::size_t i = 0; i < group.stateCommands.size() && i < original->commands.size(); ++i)
            {
                const auto& source = original->commands[i];
                if(auto* bind = source ? source->cast<vsg::BindDescriptorSet>() : nullptr)
                {
                    auto set = ModelSupport::TintedSet(bind->descriptorSet, vsg::vec4(1.0f, 1.0f, 1.0f, 1.0f), false);
                    if(set != bind->descriptorSet)
                    {
                        ReplaceDescriptorMaterial(set, m_material);
                        auto replacement = vsg::BindDescriptorSet::create(*bind);
                        replacement->descriptorSet = set;
                        group.stateCommands[i] = replacement;
                        m_compileNeeded = true;
                    }
                }
                else if(auto* binds = source ? source->cast<vsg::BindDescriptorSets>() : nullptr)
                {
                    auto sets = binds->descriptorSets;
                    for(auto& set : sets)
                    {
                        auto isolated = ModelSupport::TintedSet(set, vsg::vec4(1.0f, 1.0f, 1.0f, 1.0f), false);
                        if(isolated != set) ReplaceDescriptorMaterial(isolated, m_material);
                        set = isolated;
                    }
                    if(sets != binds->descriptorSets)
                    {
                        auto replacement = vsg::BindDescriptorSets::create(*binds);
                        replacement->descriptorSets = std::move(sets);
                        group.stateCommands[i] = replacement;
                        m_compileNeeded = true;
                    }
                }
            }
            original->tinted = group.stateCommands;
            group.setObject(kPlotTintMaterial, m_material);
        }
        group.traverse(*this);
    }

    void apply(vsg::VertexIndexDraw& draw) override
    {
        if(RecolorBufferInfos(draw.arrays, m_color))
        {
            m_compileNeeded = true;
        }
    }

    void apply(vsg::VertexDraw& draw) override
    {
        if(RecolorBufferInfos(draw.arrays, m_color))
        {
            m_compileNeeded = true;
        }
    }

    void apply(vsg::Geometry& geometry) override
    {
        if(RecolorBufferInfos(geometry.arrays, m_color))
        {
            m_compileNeeded = true;
        }
    }

    void apply(vsg::BindVertexBuffers& bind) override
    {
        if(RecolorBufferInfos(bind.arrays, m_color))
        {
            m_compileNeeded = true;
        }
    }

    void apply(vsg::Node& node) override
    {
        if(ModelSupport::IsInstance(node))
        {
            m_compileNeeded |= ModelSupport::Tint(node, m_color, m_emissive);
            return;
        }
        node.traverse(*this);
    }

private:
    vsg::vec4 m_color;
    vsg::ref_ptr<vsg::PbrMaterialValue> m_material;
    bool m_emissive;
    bool& m_compileNeeded;
};

bool RestorePlotTint(vsg::Node* root)
{
    if(!root) return false;
    struct Restore : vsg::Visitor
    {
        bool changed{};
        void Buffers(vsg::BufferInfoList& buffers)
        {
            for(auto& info : buffers)
                if(info)
                    if(auto* saved = info->getObject<PlotTintData>(kPlotTintOriginal))
                    {
                        // Restore only our override, never a later replacement
                        // made by another owner of the buffer binding.
                        if(info->data.get() == saved->applied && info->data != saved->original)
                        {
                            info->data = saved->original;
                            // Data identities have independent modification counters.
                            // Do not mistake the restored array for the last uploaded tint.
                            info->copiedModifiedCounts.clear();
                            info->data->dirty();
                            changed = true;
                        }
                        info->removeObject(kPlotTintOriginal);
                    }
        }
        void apply(vsg::StateGroup& group) override
        {
            group.removeObject(kPlotTintMaterial);
            group.traverse(*this);
        }
        void apply(vsg::VertexIndexDraw& draw) override { Buffers(draw.arrays); }
        void apply(vsg::VertexDraw& draw) override { Buffers(draw.arrays); }
        void apply(vsg::Geometry& geometry) override { Buffers(geometry.arrays); }
        void apply(vsg::BindVertexBuffers& bind) override { Buffers(bind.arrays); }
        void apply(vsg::Node& node) override
        {
            if(!ModelSupport::IsInstance(node)) node.traverse(*this);
        }
    } restore;
    // Descriptor bindings (including model instances) have one restore owner.
    // The second walk only restores ordinary plot vertex arrays.
    restore.changed = ModelSupport::Restore(root);
    root->accept(restore);
    return restore.changed;
}
void ApplyPlotTint(vsg::Node* node, const SceneColor& color, float metallic, float roughness, bool emissive, bool& compileNeeded)
{
    if(!node)
    {
        return;
    }
    PlotVertexColorVisitor visitor(vsg::vec4(color.fR, color.fG, color.fB, color.fA),
        MakePbrMaterial(color, metallic, roughness, emissive), emissive, compileNeeded);
    node->accept(visitor);
}
}

using namespace MapRendererDetail;

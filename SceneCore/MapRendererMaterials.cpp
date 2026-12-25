#include "MapRendererInternal.h"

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
    static auto shader = vsg::createPhysicsBasedRenderingShaderSet();
    return shader;
}

vsg::ref_ptr<vsg::ShaderSet> SkyShaderSet()
{
    static auto shader = vsg::createFlatShadedShaderSet();
    return shader;
}

vsg::ref_ptr<vsg::Options> SceneOptions(const QString& modelDirectory)
{
    auto options = vsg::Options::create();
    if(auto env = vsgCs::RuntimeEnvironment::get(); env && env->options)
    {
        options->paths = env->options->paths;
        options->shaderSets = env->options->shaderSets;
        options->sharedObjects = env->options->sharedObjects;
    }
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

class PbrMaterialVisitor : public vsg::Visitor
{
public:
    explicit PbrMaterialVisitor(vsg::ref_ptr<vsg::PbrMaterialValue> material):
        m_material(std::move(material))
    {
    }

    void apply(vsg::StateGroup& group) override
    {
        for(auto& command : group.stateCommands)
        {
            if(auto* bind = command ? command->cast<vsg::BindDescriptorSet>() : nullptr)
            {
                ReplaceDescriptorMaterial(bind->descriptorSet, m_material);
            }
            if(auto* binds = command ? command->cast<vsg::BindDescriptorSets>() : nullptr)
            {
                for(auto& descriptorSet : binds->descriptorSets)
                {
                    ReplaceDescriptorMaterial(descriptorSet, m_material);
                }
            }
        }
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
        vsg::ref_ptr<vsg::vec4Array> target(colors);
        if(colors->referenceCount() > 1 || colors->properties.dataVariance < vsg::DYNAMIC_DATA)
        {
            target = vsg::vec4Array::create(colors->size());
            target->properties = colors->properties;
            target->properties.dataVariance = vsg::DYNAMIC_DATA;
            info->data = target;
            replaced = true;
        }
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
        for(auto& command : group.stateCommands)
        {
            if(auto bind = command.cast<vsg::BindDescriptorSet>()) ReplaceDescriptorMaterial(bind->descriptorSet, m_material);
            else if(auto binds = command.cast<vsg::BindDescriptorSets>())
                for(auto& set : binds->descriptorSets) ReplaceDescriptorMaterial(set, m_material);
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

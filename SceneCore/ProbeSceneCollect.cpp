#include "ProbeSceneInternal.h"
#include "MapRenderer.h"
#include <algorithm>
#include <cmath>
#include <typeinfo>
#include <unordered_set>

namespace VMapProbeScene
{
namespace
{
struct Collect : vsg::Intersector
{
    using vsg::Intersector::apply;
    std::vector<Draw> draws;
    std::unordered_set<const vsg::Node*> excluded;
    std::unordered_map<uint64_t,size_t> occurrences;
    VertexCache& generatedVertices;
    uint64_t scanEpoch;
    const vsg::Node* instance{};
    Material material;
    vsg::ref_ptr<vsg::VertexInputState> inputs;
    int32_t vertexOffset{};

    Collect(VertexCache& vertices,uint64_t epoch) : generatedVertices(vertices),scanEpoch(epoch) {}

    template<class F> void Visit(const vsg::Node& node,F body)
    {
        if(excluded.count(&node)) return;
        bool visible = true;
        node.getValue(MapModelState::kProbeVisible,visible);
        if(!visible) return;
        const auto* previous = instance;
        uint32_t flags=0;
        if(node.getValue(MapModelState::kModelFlags,flags) && (flags&MapModelState::kModelLoaded)) instance=&node;
        body();
        instance=previous;
    }
    void apply(const vsg::Node& node) override { Visit(node,[&]{ vsg::Intersector::apply(node); }); }
    void apply(const vsg::Transform& node) override { Visit(node,[&]{ vsg::Intersector::apply(node); }); }
    void apply(const vsg::CullNode& node) override { Visit(node,[&]{ vsg::Intersector::apply(node); }); }
    void apply(const vsg::CullGroup& node) override { Visit(node,[&]{ vsg::Intersector::apply(node); }); }
    void apply(const vsg::LOD& node) override { Visit(node,[&]{ vsg::Intersector::apply(node); }); }
    void apply(const vsg::PagedLOD& node) override { Visit(node,[&]{ vsg::Intersector::apply(node); }); }
    void apply(const vsg::DepthSorted&) override {} // Transparent sorting subtree.
    void ReadSet(const vsg::DescriptorSet& set)
    {
        material.images={};
        for(const auto& descriptor : set.descriptors)
        {
            if(auto buffer=descriptor.cast<vsg::DescriptorBuffer>()) for(const auto& info : buffer->bufferInfoList)
            {
                if(!info || !info->data) continue;
                if(auto pbr=info->data.cast<vsg::PbrMaterialValue>()) { material.pbr=pbr->value(); material.known=true; }
                else if(auto phong=info->data.cast<vsg::PhongMaterialValue>())
                {
                    material.pbr=vsg::PbrMaterial{};
                    material.pbr.baseColorFactor=phong->value().diffuse;
                    material.pbr.emissiveFactor=phong->value().emissive;
                    material.pbr.metallicFactor=0.0f;
                    material.pbr.roughnessFactor=std::sqrt(2.0f/(phong->value().shininess+2.0f));
                    material.known=true;
                }
            }
            else if(auto image=descriptor.cast<vsg::DescriptorImage>(); image && image->dstBinding<7 && !image->imageInfoList.empty())
                material.images[image->dstBinding]=image->imageInfoList.front();
        }
    }
    void apply(const vsg::StateGroup& node) override
    {
        Visit(node,[&]{
            const auto previous=material;
            const auto previousInputs=inputs;
            for(const auto& command : node.stateCommands)
            {
                if(auto bind=command.cast<vsg::BindGraphicsPipeline>(); bind && bind->pipeline)
                {
                    material.opaque=false;
                    material.specGloss=false;
                    bool depth=true;
                    for(const auto& state : bind->pipeline->pipelineStates)
                    {
                        if(auto blend=state.cast<vsg::ColorBlendState>())
                            material.opaque=!blend->logicOpEnable && !blend->attachments.empty() &&
                                std::all_of(blend->attachments.begin(),blend->attachments.end(),[](const auto& a){return !a.blendEnable;});
                        if(auto d=state.cast<vsg::DepthStencilState>()) depth=d->depthWriteEnable && d->depthTestEnable;
                        if(auto attributes=state.cast<vsg::VertexInputState>()) inputs=attributes;
                    }
                    material.opaque=material.opaque && depth;
                    for(const auto& stage : bind->pipeline->stages)
                        if(stage->stage==VK_SHADER_STAGE_FRAGMENT_BIT && stage->module && stage->module->hints)
                            material.specGloss=stage->module->hints->defines.count("VSG_WORKFLOW_SPECGLOSS")!=0;
                }
                else if(auto bind=command.cast<vsg::BindDescriptorSet>(); bind && bind->firstSet==1 && bind->descriptorSet) ReadSet(*bind->descriptorSet);
                else if(auto bind=command.cast<vsg::BindDescriptorSets>(); bind && bind->firstSet<=1 && 1-bind->firstSet<bind->descriptorSets.size())
                    ReadSet(*bind->descriptorSets[1-bind->firstSet]);
            }
            vsg::Intersector::apply(node);
            material=previous;
            inputs=previousInputs;
        });
    }
    void apply(const vsg::Geometry& draw) override { if(instance) vsg::Intersector::apply(draw); }
    void apply(const vsg::VertexDraw& draw) override { if(instance) vsg::Intersector::apply(draw); }
    void apply(const vsg::VertexIndexDraw& draw) override
    {
        if(!instance) return;
        const auto previous=vertexOffset;
        vertexOffset=static_cast<int32_t>(draw.vertexOffset);
        vsg::Intersector::apply(draw);
        vertexOffset=previous;
    }
    void apply(const vsg::DrawIndexed& draw) override
    {
        const auto previous=vertexOffset;
        vertexOffset=static_cast<int32_t>(draw.vertexOffset);
        vsg::Intersector::apply(draw);
        vertexOffset=previous;
    }
    void apply(const vsg::TextTechnique&) override {}
    bool intersects(const vsg::dsphere&) override { return true; } // Probe sees beyond the main camera.
    void pushTransform(const vsg::Transform& transform) override
    {
        auto& stack=localToWorldStack();
        const auto matrix=transform.transform(stack.empty()?vsg::dmat4{}:stack.back());
        stack.push_back(matrix);
        worldToLocalStack().push_back(vsg::inverse(matrix));
    }
    void popTransform() override { localToWorldStack().pop_back(); worldToLocalStack().pop_back(); }
    bool Add(uint32_t first,uint32_t count,uint32_t firstInstance,uint32_t instanceCount,bool indexed)
    {
        if(!instance || !material.opaque || !material.known || count<3 || !instanceCount) return false;
        const float alpha=material.specGloss?material.pbr.diffuseFactor.a:material.pbr.baseColorFactor.a;
        if(alpha<1.0f-1e-6f) return false;
        auto& state=*arrayStateStack.back();
        if(state.topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && state.topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP &&
           state.topology!=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) return false;
        uint64_t arraysRevision=1469598103934665603ull;
        for(const auto& array : state.arrays) HashData(arraysRevision,array);
        Hash(arraysRevision,state.vertexAttribute.binding);
        Hash(arraysRevision,state.vertexAttribute.format);
        Hash(arraysRevision,state.vertexAttribute.stride);
        Hash(arraysRevision,state.vertexAttribute.offset);
        const auto* arrayType=&typeid(state);
        Hash(arraysRevision,arrayType);
        for(uint32_t i=0;i<instanceCount;++i)
        {
            Draw draw;
            draw.instance=instance;
            draw.identity=1469598103934665603ull;
            for(const auto* node : _nodePath) Hash(draw.identity,node);
            Hash(draw.identity,firstInstance+i);
            Hash(draw.identity,first); Hash(draw.identity,count); Hash(draw.identity,state.topology);
            Hash(draw.identity,indexed?vertexOffset:0);
            const auto occurrence=occurrences[draw.identity]++;
            Hash(draw.identity,occurrence);
            draw.arraysRevision=arraysRevision;
            GeneratedVertices* generatedEntry=nullptr;
            // GPU instances can have distinct ArrayState-generated positions.
            if(instanceCount>1 || firstInstance) Hash(draw.arraysRevision,firstInstance+i);
            if(dynamic_cast<const vsg::TranslationArrayState*>(&state) || dynamic_cast<const vsg::TranslationRotationScaleArrayState*>(&state))
            {
                auto& generated=generatedVertices[draw.arraysRevision];
                generatedEntry=&generated;
                generated.epoch=scanEpoch;
                if(!generated.vertices) generated.vertices=state.vertexArray(firstInstance+i);
                draw.vertices=generated.vertices;
            }
            else draw.vertices=state.vertexArray(firstInstance+i);
            if(!draw.vertices) continue;
            if(state.vertexAttribute.binding<state.arrays.size()) draw.positionSource=state.arrays[state.vertexAttribute.binding];
            // ArrayState reassigns its proxy view at the next draw. Snapshot the
            // view metadata, sharing storage rather than copying large vertices.
            if(draw.positionSource && draw.vertices.get()==state.proxy_vertices.get())
                draw.vertices=vsg::vec3Array::create(draw.positionSource,state.vertexAttribute.offset,
                    state.vertexAttribute.stride,static_cast<uint32_t>(draw.vertices->size()),draw.vertices->properties);
            if(generatedEntry) generatedEntry->vertices=draw.vertices;
            if(indexed)
            {
                if(uint_indices) draw.indices=uint_indices;
                else if(ushort_indices) draw.indices=ushort_indices;
                else if(ubyte_indices) draw.indices=ubyte_indices;
                if(!draw.indices) continue;
            }
            const auto attribute=[&](uint32_t location) {
                Attribute a;
                a.instance=firstInstance+i;
                if(inputs && state.getAttributeDetails(*inputs,location,a.details) && a.details.binding<state.arrays.size())
                    a.data=state.arrays[a.details.binding];
                return a;
            };
            draw.uv=attribute(2);
            draw.colors=attribute(3);
            draw.material=material;
            draw.matrix=state.localToWorldStack.empty()?vsg::dmat4{}:state.localToWorldStack.back();
            draw.first=first; draw.count=count; draw.vertexOffset=indexed?vertexOffset:0; draw.topology=state.topology;
            draws.push_back(std::move(draw));
        }
        return false;
    }
    bool intersectDraw(uint32_t first,uint32_t count,uint32_t firstInstance,uint32_t instances) override
    { return Add(first,count,firstInstance,instances,false); }
    bool intersectDrawIndexed(uint32_t first,uint32_t count,uint32_t firstInstance,uint32_t instances) override
    { return Add(first,count,firstInstance,instances,true); }
};

}
std::vector<Draw> CollectDraws(VertexCache& vertices, uint64_t epoch,
                               const std::vector<const vsg::Node*>& excluded, const vsg::Node* root)
{
    Collect collect(vertices, epoch);
    for(const auto* node : excluded)
        if(node) collect.excluded.insert(node);
    if(root) root->accept(collect);
    return std::move(collect.draws);
}
}

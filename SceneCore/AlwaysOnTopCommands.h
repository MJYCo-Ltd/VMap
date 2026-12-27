#pragma once
#include "RenderMetadata.h"
#include <vsg/nodes/StateGroup.h>
#include <vsg/state/GraphicsPipeline.h>
#include <unordered_map>

namespace MapRendererDetail
{
class DepthOriginalCommands : public vsg::Inherit<vsg::Object, DepthOriginalCommands>
{
public:
    vsg::StateCommands commands;
};

class OnTopOriginalPipelines : public vsg::Inherit<vsg::Object, OnTopOriginalPipelines>
{
public:
    struct Binding
    {
        vsg::ref_ptr<vsg::StateCommand> source, applied;
    };
    std::vector<Binding> bindings;
};

// Shared by the production visitor and command-level tests. Pipeline creation
// remains with the renderer, including its shader and per-visit variant cache.
template<class ClonePipeline>
bool ApplyAlwaysOnTopCommands(vsg::StateGroup& group, bool onTop,
    std::unordered_map<const vsg::GraphicsPipeline*, vsg::ref_ptr<vsg::GraphicsPipeline>>& variants,
    ClonePipeline clonePipeline)
{
    bool changed = false;
    auto* original = group.getObject<OnTopOriginalPipelines>(RenderMetadata::DepthOriginal);
    if(onTop)
    {
        if(!original)
        {
            auto stored = OnTopOriginalPipelines::create();
            group.setObject(RenderMetadata::DepthOriginal, stored);
            for(auto& command : group.stateCommands)
            {
                if(auto* bind = command ? command->cast<vsg::BindGraphicsPipeline>() : nullptr)
                {
                    auto [entry, inserted] = variants.try_emplace(bind->pipeline.get());
                    if(inserted) entry->second = clonePipeline(bind->pipeline.get());
                    auto replacement = vsg::BindGraphicsPipeline::create(entry->second);
                    stored->bindings.push_back({command, replacement});
                    command = replacement;
                    changed = true;
                }
            }
        }
    }
    else if(original)
    {
        // Restore only bindings still owned by this on-top application. Material
        // updates and independently replaced/reordered commands remain current.
        for(auto& command : group.stateCommands)
            for(const auto& binding : original->bindings)
                if(command == binding.applied) { command = binding.source; break; }
        group.setObject(RenderMetadata::DepthOriginal, {});
        changed = true;
    }
    return changed;
}
}

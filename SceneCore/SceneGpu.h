#pragma once

#include <vsg/commands/CopyAndReleaseImage.h>
#include <vsg/vk/Context.h>
#include <vsg/vk/MemoryBufferPools.h>
#include <utility>

namespace SceneGpu
{
// A pool's allocation mutex does not cover map/copy/unmap. CompilableImage
// uploads synchronously even when Context has a TransferTask, so independently
// compiling contexts must never map different ranges of the same staging memory.
class StagingPool final : public vsg::Inherit<vsg::MemoryBufferPools, StagingPool>
{
public:
    StagingPool(vsg::Context& context, vsg::ref_ptr<vsg::MemoryBufferPools> sharedDefaults)
        : Inherit("Scene_StagingMemoryBufferPool", context.device, context.resourceRequirements),
          owner(&context), defaults(std::move(sharedDefaults)) {}

    const vsg::Context* owner;
    // Keep the device's default weak pool alive while contexts use private pools.
    // No uploads are allocated here, and no scene/task is published on Device.
    vsg::ref_ptr<vsg::MemoryBufferPools> defaults;
};

inline void IsolateStaging(vsg::Context& context)
{
    auto pool = context.stagingMemoryBufferPools.cast<StagingPool>();
    // Context's copy constructor shares its pools. A cloned context needs its
    // own allocation owner too; repeated uploads in the original reuse capacity.
    if(!pool || pool->owner != &context)
        context.stagingMemoryBufferPools = StagingPool::create(
            context, pool ? pool->defaults : context.stagingMemoryBufferPools);
    if(context.copyImageCmd)
        context.copyImageCmd->stagingMemoryBufferPools = context.stagingMemoryBufferPools;
}
}

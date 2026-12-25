#ifndef VMAP_MODEL_IBL_H
#define VMAP_MODEL_IBL_H

#include <vsg/core/ref_ptr.h>
#include <vsg/state/ShaderStage.h>

namespace vsg { class Node; class DescriptorSet; class ShaderSet; class GraphicsPipeline; }

namespace ModelIbl
{
// Render-thread operation on an instance, never a cached prototype. Returns true
// if at least one supported VSG PBR pipeline uses this renderer's environment.
bool Bind(vsg::Node& root, vsg::ref_ptr<vsg::DescriptorSet> environment);

// Separate native-PBR receiver for the two default-earth builders. Original
// material/view layouts and lighting are retained; no model environment set.
vsg::ref_ptr<vsg::ShaderSet> EarthSurfaceShaderSet();

// Preserve every stage except our opaque SSR variant when depth is not written.
vsg::ShaderStages ForDepthReadOnly(const vsg::GraphicsPipeline& pipeline);
}

#endif

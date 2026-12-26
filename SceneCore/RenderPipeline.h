#ifndef VMAP_RENDER_PIPELINE_H
#define VMAP_RENDER_PIPELINE_H
#include <vsg/all.h>
namespace MapRendererDetail
{
class ColorOnlyStages : public vsg::Visitor
{
public:
    explicit ColorOnlyStages(vsg::Mask mask): m_mask(mask) {}
    void apply(vsg::Object& object) override { object.traverse(*this); }
    void apply(vsg::BindGraphicsPipeline& binding) override
    {
        for(auto& stage : binding.pipeline->stages)
            if(stage->stage == VK_SHADER_STAGE_FRAGMENT_BIT) stage->mask &= m_mask;
    }
private:
    vsg::Mask m_mask;
};
}
#endif

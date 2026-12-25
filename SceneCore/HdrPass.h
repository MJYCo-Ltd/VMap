#ifndef VMAP_HDRPASS_H
#define VMAP_HDRPASS_H

#include <vsg/all.h>
#include "ReflectionProbe.h"

class MapRenderer;

// Private render-thread owner of the linear scene target and its presentation pass.
class HdrPass
{
public:
    bool Setup(vsg::ref_ptr<vsg::Window> window, vsg::ref_ptr<vsg::RenderGraph> sceneGraph,
               vsg::ref_ptr<vsg::CommandGraph> commandGraph);
    // Returns true when the graph changed and needs compiling before recording.
    bool Resize(uint32_t width, uint32_t height);
    bool Active() const { return m_compositeGraph && m_width > 0 && m_height > 0; }
    // Returns true after the probe first supplies an atlas descriptor to compile.
    bool Update(const MapRenderer& renderer);

private:
    void CreateLightingTextures();
    bool BuildTargets(uint32_t width, uint32_t height);
    void RestoreDirectRendering();

    vsg::ref_ptr<vsg::Window> m_window;
    vsg::ref_ptr<vsg::RenderGraph> m_sceneGraph;
    vsg::ref_ptr<vsg::CommandGraph> m_commandGraph;
    vsg::ref_ptr<vsg::RenderGraph> m_compositeGraph;
    vsg::ref_ptr<vsg::RenderPass> m_scenePass;
    vsg::ref_ptr<vsg::View> m_compositeView;
    vsg::ref_ptr<vsg::DescriptorSet> m_compositeSet;
    vsg::ref_ptr<vsg::StateGroup> m_compositeState;
    vsg::ref_ptr<vsg::BindDescriptorSet> m_compositeBinding;
    vsg::ref_ptr<vsg::vec4Array> m_parameters;
    vsg::ref_ptr<vsg::DescriptorImage> m_nightTexture;
    vsg::ref_ptr<vsg::DescriptorImage> m_cloudNoise;
    vsg::ref_ptr<vsg::DescriptorImage> m_waterMask;
    std::unique_ptr<ReflectionProbe> m_reflectionProbe;
    bool m_nightTextureValid{false};
    bool m_waterMaskValid{false};
    uint32_t m_width{0};
    uint32_t m_height{0};
};

#endif

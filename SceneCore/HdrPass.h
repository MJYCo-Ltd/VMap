#ifndef VMAP_HDRPASS_H
#define VMAP_HDRPASS_H

#include <vsg/all.h>
#include "ReflectionProbe.h"
#include <chrono>
#include <memory>

class CloudWeather;

class MapRenderer;

// Private render-thread owner of the linear scene target and its presentation pass.
class HdrPass
{
public:
    ~HdrPass();
    bool Setup(vsg::ref_ptr<vsg::Window> window, vsg::ref_ptr<vsg::RenderGraph> sceneGraph,
               vsg::ref_ptr<vsg::CommandGraph> commandGraph);
    // Returns true when the graph changed and needs compiling before recording.
    bool Resize(uint32_t width, uint32_t height);
    bool Active() const { return m_compositeGraph && m_width > 0 && m_height > 0; }
    // Returns true after the probe first supplies an atlas descriptor to compile.
    bool Update(const MapRenderer& renderer, GpuFrames* frames = nullptr);
    void OnPresented() { m_framePresented = true; }

private:
    void SetWeatherConsumer(bool active);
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
    vsg::ref_ptr<vsg::DescriptorImage> m_weatherTexture;
    vsg::ref_ptr<vsg::ubvec4Array2D> m_weatherPixels;
    vsg::ref_ptr<vsg::DescriptorImage> m_gfsTextures[3];
    vsg::ref_ptr<vsg::ubvec4Array2D> m_gfsPixels[3];
    vsg::ref_ptr<vsg::DescriptorImage> m_gfsEnvelopeTexture;
    vsg::ref_ptr<vsg::DescriptorImage> m_gfsProfileTexture;
    vsg::ref_ptr<vsg::ubvec4Array2D> m_gfsEnvelopePixels;
    vsg::ref_ptr<vsg::ubyteArray3D> m_gfsProfilePixels;
    std::shared_ptr<CloudWeather> m_weather;
    std::chrono::steady_clock::time_point m_weatherBlendStart;
    long long m_weatherUtc{0};
    long long m_gfsCycleUtc{0};
    long long m_gfsValidUtc{0};
    long long m_gfsProfileCycleUtc{0};
    long long m_gfsProfileValidUtc{0};
    bool m_gfsProfileEnabled{false};
    bool m_gfsEnabled{false};
    bool m_weatherEnabled{false};
    bool m_weatherConsumer{false};
    bool m_weatherBlending{false};
    bool m_framePresented{false};
    std::unique_ptr<ReflectionProbe> m_reflectionProbe;
    bool m_nightTextureValid{false};
    bool m_waterMaskValid{false};
    uint32_t m_width{0};
    uint32_t m_height{0};
};

#endif

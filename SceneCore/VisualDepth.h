#ifndef VMAP_VISUALDEPTH_H
#define VMAP_VISUALDEPTH_H

#include <vsg/app/Camera.h>
#include <vsg/app/CommandGraph.h>
#include <vsg/app/RecordAndSubmitTask.h>
#include <vsg/app/Viewer.h>
#include <vsg/app/Window.h>
#include <vsg/nodes/Group.h>
#include <vsg/state/Buffer.h>
#include <vsg/state/Image.h>
#include <vsg/vk/Device.h>
#include <vsg/vk/Framebuffer.h>
#include <cstdint>
#include <vector>

class VisualDepthPass
{
public:
    static constexpr uint32_t kSize = 1024;

    bool Setup(vsg::ref_ptr<vsg::Window> window, vsg::ref_ptr<vsg::Node> scene);
    void SetScene(vsg::ref_ptr<vsg::Node> scene);
    bool Compile(vsg::Viewer* viewer);
    void SetLook(const vsg::dvec3& eye, const vsg::dvec3& center, const vsg::dvec3& up,
                 double fovy, double aspect, double nearDistance, double farDistance);
    bool Capture();
    bool Sample(const vsg::dvec3& world, float& depth, float& u, float& v) const;
    bool Ready() const { return m_ready && !m_depth.empty(); }
    const std::vector<float>& Depth() const { return m_depth; }

private:
    bool ReadDepth();

    vsg::ref_ptr<vsg::Device> m_device;
    vsg::ref_ptr<vsg::Camera> m_camera;
    vsg::ref_ptr<vsg::Framebuffer> m_framebuffer;
    vsg::ref_ptr<vsg::Image> m_depthImage;
    vsg::ref_ptr<vsg::Buffer> m_depthBuffer;
    vsg::ref_ptr<vsg::CommandGraph> m_commandGraph;
    vsg::ref_ptr<vsg::RecordAndSubmitTask> m_task;
    vsg::ref_ptr<vsg::View> m_view;
    vsg::ref_ptr<vsg::Node> m_scene;
    std::vector<float> m_depth;
    bool m_ready{false};
    bool m_compiled{false};
};

#endif

#include "VisualDepth.h"
#include "GeoMath.h"
#include "SceneRuntime.h"

#include <vsg/all.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
vsg::ref_ptr<vsg::RenderPass> CreateOffscreenRenderPass(vsg::Device* device, VkFormat colorFormat, VkFormat depthFormat)
{
    vsg::AttachmentDescription colorAttachment{};
    colorAttachment.format = colorFormat;
    colorAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    colorAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    colorAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    colorAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorAttachment.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

    vsg::AttachmentDescription depthAttachment{};
    depthAttachment.format = depthFormat;
    depthAttachment.samples = VK_SAMPLE_COUNT_1_BIT;
    depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    depthAttachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depthAttachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depthAttachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    vsg::AttachmentReference colorReference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    vsg::AttachmentReference depthReference{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    vsg::SubpassDescription subpass;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachments.emplace_back(colorReference);
    subpass.depthStencilAttachments.emplace_back(depthReference);

    vsg::SubpassDependency colorDependency{};
    colorDependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    colorDependency.dstSubpass = 0;
    colorDependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    colorDependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    colorDependency.srcAccessMask = 0;
    colorDependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    vsg::SubpassDependency depthDependency{};
    depthDependency.srcSubpass = VK_SUBPASS_EXTERNAL;
    depthDependency.dstSubpass = 0;
    depthDependency.srcStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    depthDependency.dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    depthDependency.srcAccessMask = 0;
    depthDependency.dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

    vsg::SubpassDependency depthToTransfer{};
    depthToTransfer.srcSubpass = 0;
    depthToTransfer.dstSubpass = VK_SUBPASS_EXTERNAL;
    depthToTransfer.srcStageMask = depthDependency.srcStageMask;
    depthToTransfer.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    depthToTransfer.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    depthToTransfer.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;

    return vsg::RenderPass::create(
        device,
        vsg::RenderPass::Attachments{colorAttachment, depthAttachment},
        vsg::RenderPass::Subpasses{subpass},
        vsg::RenderPass::Dependencies{colorDependency, depthDependency, depthToTransfer});
}

vsg::ref_ptr<vsg::Node> CreateDepthEarth()
{
    auto builder = vsg::Builder::create();
    vsg::StateInfo state;
    state.lighting = false;
    vsg::GeometryInfo geom;
    geom.dx.set(static_cast<float>(GeoMath::SemiMajorAxis() * 2.0), 0.0f, 0.0f);
    geom.dy.set(0.0f, static_cast<float>(GeoMath::SemiMajorAxis() * 2.0), 0.0f);
    geom.dz.set(0.0f, 0.0f, static_cast<float>(GeoMath::SemiMinorAxis() * 2.0));
    geom.color = vsg::vec4(0.2f, 0.3f, 0.4f, 1.0f);
    return builder->createSphere(geom, state);
}

vsg::ref_ptr<vsg::Queue> FindGraphicsQueue(vsg::Device* device)
{
    if(!device)
    {
        return {};
    }
    for(const auto& queue : device->getQueues())
    {
        if(queue && (queue->queueFlags() & VK_QUEUE_GRAPHICS_BIT) != 0)
        {
            return queue;
        }
    }
    return device->getQueues().empty() ? vsg::ref_ptr<vsg::Queue>{} : device->getQueues().front();
}

vsg::ref_ptr<vsg::Queue> FindTransferQueue(vsg::Device* device, vsg::Queue* graphicsQueue)
{
    if(!device)
    {
        return {};
    }
    const VkQueueFlags needed = VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT;
    vsg::ref_ptr<vsg::Queue> fallback(graphicsQueue);
    for(const auto& queue : device->getQueues())
    {
        if(!queue || (queue->queueFlags() & needed) != needed)
        {
            continue;
        }
        if(!graphicsQueue || queue.get() != graphicsQueue)
        {
            return queue;
        }
        fallback = queue;
    }
    return fallback;
}
}

bool VisualDepthPass::Setup(vsg::ref_ptr<vsg::Window> window, vsg::ref_ptr<vsg::Node> scene)
{
    if(!window || !scene || !window->getDevice())
    {
        return false;
    }
    m_device = window->getDevice();
    const VkFormat colorFormat = window->surfaceFormat().format;
    const VkFormat depthFormat = VK_FORMAT_D32_SFLOAT;
    auto renderPass = CreateOffscreenRenderPass(m_device, colorFormat, depthFormat);
    if(!renderPass)
    {
        return false;
    }

    auto colorImage = vsg::Image::create();
    colorImage->imageType = VK_IMAGE_TYPE_2D;
    colorImage->format = colorFormat;
    colorImage->extent = {kSize, kSize, 1};
    colorImage->mipLevels = 1;
    colorImage->arrayLayers = 1;
    colorImage->samples = VK_SAMPLE_COUNT_1_BIT;
    colorImage->tiling = VK_IMAGE_TILING_OPTIMAL;
    colorImage->usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    colorImage->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colorImage->sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    m_depthImage = vsg::Image::create();
    m_depthImage->imageType = VK_IMAGE_TYPE_2D;
    m_depthImage->format = depthFormat;
    m_depthImage->extent = {kSize, kSize, 1};
    m_depthImage->mipLevels = 1;
    m_depthImage->arrayLayers = 1;
    m_depthImage->samples = VK_SAMPLE_COUNT_1_BIT;
    m_depthImage->tiling = VK_IMAGE_TILING_OPTIMAL;
    m_depthImage->usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    m_depthImage->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    m_depthImage->sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    auto context = vsg::Context::create(m_device);
    auto colorView = vsg::createImageView(m_device, colorImage, VK_IMAGE_ASPECT_COLOR_BIT);
    auto depthView = vsg::createImageView(m_device, m_depthImage, VK_IMAGE_ASPECT_DEPTH_BIT);
    if(!colorView || !depthView)
    {
        return false;
    }
    (void)context;

    m_framebuffer = vsg::Framebuffer::create(renderPass, vsg::ImageViews{colorView, depthView}, kSize, kSize, 1);
    m_depthBuffer = vsg::createBufferAndMemory(
        m_device,
        static_cast<VkDeviceSize>(kSize) * kSize * sizeof(float),
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_SHARING_MODE_EXCLUSIVE,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);

    auto lookAt = vsg::LookAt::create(vsg::dvec3(0.0, -2.0e7, 0.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 0.0, 1.0));
    auto perspective = vsg::Perspective::create(45.0, 1.0, 10.0, 2.0e7);
    m_camera = vsg::Camera::create(perspective, lookAt, vsg::ViewportState::create(VkExtent2D{kSize, kSize}));
    (void)scene;
    m_scene = CreateDepthEarth();
    m_view = vsg::View::create(m_camera, m_scene, static_cast<vsg::ViewFeatures>(0));

    auto renderGraph = vsg::RenderGraph::create();
    renderGraph->framebuffer = m_framebuffer;
    renderGraph->renderPass = renderPass;
    renderGraph->renderArea.offset = {0, 0};
    renderGraph->renderArea.extent = {kSize, kSize};
    renderGraph->setClearValues({{0.0f, 0.0f, 0.0f, 1.0f}}, {0.0f, 0});
    renderGraph->windowResizeHandler = {};
    renderGraph->addChild(m_view);

    auto barrierToTransfer = vsg::PipelineBarrier::create(
        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0,
        vsg::ImageMemoryBarrier::create(
            VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED,
            m_depthImage,
            VkImageSubresourceRange{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}));

    auto copy = vsg::CopyImageToBuffer::create();
    copy->srcImage = m_depthImage;
    copy->srcImageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    copy->dstBuffer = m_depthBuffer;
    VkBufferImageCopy region{};
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    region.imageSubresource.mipLevel = 0;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;
    region.imageExtent = {kSize, kSize, 1};
    copy->regions.push_back(region);

    auto barrierToHost = vsg::PipelineBarrier::create(
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT,
        0,
        vsg::BufferMemoryBarrier::create(
            VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_ACCESS_HOST_READ_BIT,
            VK_QUEUE_FAMILY_IGNORED,
            VK_QUEUE_FAMILY_IGNORED,
            m_depthBuffer,
            0,
            VK_WHOLE_SIZE));

    auto graphicsQueue = FindGraphicsQueue(m_device);
    auto transferQueue = FindTransferQueue(m_device, graphicsQueue.get());
    const int queueFamily = graphicsQueue ? static_cast<int>(graphicsQueue->queueFamilyIndex()) : 0;
    m_commandGraph = vsg::CommandGraph::create(m_device, queueFamily);
    m_commandGraph->addChild(renderGraph);
    m_commandGraph->addChild(barrierToTransfer);
    m_commandGraph->addChild(copy);
    m_commandGraph->addChild(barrierToHost);
    m_commandGraph->maxSlots.state = 32;
    m_commandGraph->maxSlots.view = 32;

    auto existingTransfer = m_device->transferTask;
    m_task = vsg::RecordAndSubmitTask::create(m_device, 1);
    m_device->transferTask = existingTransfer;
    m_task->commandGraphs = {m_commandGraph};
    m_task->queue = graphicsQueue;
    if(m_task->transferTask)
    {
        m_task->transferTask->transferQueue = transferQueue;
    }
    m_ready = m_camera && m_framebuffer && m_depthBuffer && m_commandGraph && m_task && m_task->queue
        && m_task->transferTask && m_task->transferTask->transferQueue;
    return m_ready;
}

bool VisualDepthPass::Compile(vsg::Viewer* viewer)
{
    if(!m_ready || !m_device || !m_framebuffer || !m_view || !m_commandGraph || !m_task)
    {
        return false;
    }
    if(m_compiled)
    {
        (void)viewer;
        return true;
    }
    try
    {
        vsg::CollectResourceRequirements collect;
        m_commandGraph->accept(collect);
        m_commandGraph->maxSlots.update(collect.requirements.maxSlots);
        m_commandGraph->maxSlots.state = std::max(m_commandGraph->maxSlots.state, 32u);
        m_commandGraph->maxSlots.view = std::max(m_commandGraph->maxSlots.view, 32u);

        auto compileTraversal = vsg::CompileTraversal::create();
        compileTraversal->queueFamilyIndex = m_task->queue ? static_cast<int>(m_task->queue->queueFamilyIndex()) : 0;
        if(viewer && !viewer->recordAndSubmitTasks.empty())
        {
            auto mainTask = viewer->recordAndSubmitTasks.front();
            if(mainTask)
            {
                if(m_task->transferTask && mainTask->transferTask && mainTask->transferTask->transferQueue)
                {
                    m_task->transferTask->transferQueue = mainTask->transferTask->transferQueue;
                }
            }
        }
        if(!m_task->transferTask || !m_task->transferTask->transferQueue)
        {
            return false;
        }
        // Lazy compilation occurs after the main frame has already submitted.
        // The depth task must upload its own geometry before its first Capture,
        // rather than waiting for the main viewer's next transfer submission.
        compileTraversal->add(*m_framebuffer, m_task->transferTask, m_view);
        for(auto& context : compileTraversal->contexts)
        {
            context->renderPass = m_framebuffer->getRenderPass();
            context->reserve(collect.requirements);
        }
        m_commandGraph->accept(*compileTraversal);
        if(compileTraversal->record())
        {
            compileTraversal->waitForCompletion();
        }
        m_compiled = true;
    }
    catch(...)
    {
        m_compiled = false;
    }
    (void)viewer;
    return m_compiled;
}

void VisualDepthPass::SetLook(const vsg::dvec3& eye, const vsg::dvec3& center, const vsg::dvec3& up,
                              double fovy, double aspect, double nearDistance, double farDistance)
{
    if(!m_camera)
    {
        return;
    }
    if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
    {
        lookAt->eye = eye;
        lookAt->center = center;
        lookAt->up = up;
    }
    if(auto perspective = m_camera->projectionMatrix.cast<vsg::Perspective>())
    {
        perspective->fieldOfViewY = std::max(1.0, fovy);
        perspective->aspectRatio = std::max(0.1, aspect);
        perspective->nearDistance = std::max(1.0, nearDistance);
        perspective->farDistance = std::max(perspective->nearDistance + 1.0, farDistance);
    }
}

bool VisualDepthPass::Capture()
{
    if(!m_ready || !m_compiled || !m_task || !m_task->queue
        || !m_task->transferTask || !m_task->transferTask->transferQueue)
    {
        return false;
    }
    std::shared_lock gate(SceneRuntime::DeviceGate());
    m_task->advance();
    const auto result = m_task->submit(vsg::FrameStamp::create());
    if(result != VK_SUCCESS)
    {
        // VSG may have attached dependencies before a failed queue submit.
        // Never reuse that unsignalled fence. Keep resources until shutdown.
        m_ready = false;
        if(result == VK_ERROR_DEVICE_LOST) throw vsg::Exception{"Visual depth device lost", result};
        return false;
    }
    const auto fence = m_task->fence();
    if(!fence->hasDependencies()) return false;
    const auto completed = fence->wait(UINT64_MAX);
    if(completed != VK_SUCCESS) throw vsg::Exception{"Visual depth readback fence failed", completed};
    fence->resetFenceAndDependencies();
    gate.unlock();
    return ReadDepth();
}

bool VisualDepthPass::ReadDepth()
{
    if(!m_depthBuffer || !m_device)
    {
        return false;
    }
    auto* memory = m_depthBuffer->getDeviceMemory(m_device->deviceID);
    if(!memory)
    {
        return false;
    }
    void* mapped = nullptr;
    const VkDeviceSize offset = m_depthBuffer->getMemoryOffset(m_device->deviceID);
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(kSize) * kSize * sizeof(float);
    if(memory->map(offset, bytes, 0, &mapped) != VK_SUCCESS || !mapped)
    {
        return false;
    }
    m_depth.resize(static_cast<std::size_t>(kSize) * kSize);
    std::memcpy(m_depth.data(), mapped, static_cast<std::size_t>(bytes));
    memory->unmap();
    return true;
}

bool VisualDepthPass::Sample(const vsg::dvec3& world, float& depth, float& u, float& v) const
{
    if(!Ready() || !m_camera || !m_camera->projectionMatrix || !m_camera->viewMatrix)
    {
        return false;
    }
    const auto clip = m_camera->projectionMatrix->transform() * m_camera->viewMatrix->transform() * vsg::dvec4(world.x, world.y, world.z, 1.0);
    if(std::abs(clip.w) < 1.0e-12)
    {
        return false;
    }
    const double ndcX = clip.x / clip.w;
    const double ndcY = clip.y / clip.w;
    const double ndcZ = clip.z / clip.w;
    if(ndcX < -1.0 || ndcX > 1.0 || ndcY < -1.0 || ndcY > 1.0)
    {
        return false;
    }
    u = static_cast<float>(ndcX * 0.5 + 0.5);
    v = static_cast<float>(ndcY * 0.5 + 0.5);
    depth = static_cast<float>(ndcZ);
    return true;
}

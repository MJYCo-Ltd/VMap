#include "HdrPass.h"
#include "CloudWeather.h"
#include "NoaaGfs.h"
#include <cstdio>
#include "GeoMath.h"
#include "MapRenderer.h"
#include "TerrainHeight.h"
#include "EarthCompositeVert.h"
#include "EarthCompositeFrag.h"

#include <QDebug>
#include <QDateTime>
#include <QImage>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>

namespace
{
constexpr VkFormat kColorFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT;
}

HdrPass::~HdrPass()
{
    SetWeatherConsumer(false);
}

void HdrPass::SetWeatherConsumer(bool active)
{
    if(active == m_weatherConsumer) return;
    if(active)
    {
        if(!m_weather) m_weather = CloudWeather::Acquire();
        m_weather->AddConsumer();
    }
    else
        m_weather->RemoveConsumer();
    m_weatherConsumer = active;
}

bool HdrPass::Setup(vsg::ref_ptr<vsg::Window> window, vsg::ref_ptr<vsg::RenderGraph> sceneGraph,
                    vsg::ref_ptr<vsg::CommandGraph> commandGraph)
{
    if(!window || !sceneGraph || !commandGraph || !window->getDevice())
    {
        return false;
    }
    m_window = window;
    m_sceneGraph = sceneGraph;
    m_commandGraph = commandGraph;

    vsg::AttachmentDescription color{};
    color.format = kColorFormat;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    auto depth = color;
    depth.format = kDepthFormat;
    depth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

    vsg::SubpassDescription subpass;
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachments.push_back({0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL});
    subpass.depthStencilAttachments.push_back({1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL});

    // A single graphics queue owns these images. Order the previous composite's
    // samples before reuse, and this frame's writes before its composite.
    vsg::SubpassDependency incoming{};
    incoming.srcSubpass = VK_SUBPASS_EXTERNAL;
    incoming.dstSubpass = 0;
    incoming.srcStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    incoming.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
        | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
    incoming.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    incoming.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    vsg::SubpassDependency outgoing{};
    outgoing.srcSubpass = 0;
    outgoing.dstSubpass = VK_SUBPASS_EXTERNAL;
    outgoing.srcStageMask = incoming.dstStageMask;
    outgoing.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    outgoing.srcAccessMask = incoming.dstAccessMask;
    outgoing.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

    // Check capability before creating a render pass that uses the float format.
    auto physicalDevice = window->getDevice()->getPhysicalDevice();
    for(const auto format : {kColorFormat, kDepthFormat})
    {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(*physicalDevice, format, &properties);
        const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
            | (format == kColorFormat ? VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT : VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
        if((properties.optimalTilingFeatures & required) != required)
        {
            qWarning() << "HDR unavailable: sampled attachment format" << format << "unsupported; using direct rendering";
            return false;
        }
    }
    m_scenePass = vsg::RenderPass::create(window->getDevice(),
        vsg::RenderPass::Attachments{color, depth}, vsg::RenderPass::Subpasses{subpass},
        vsg::RenderPass::Dependencies{incoming, outgoing});
    m_parameters = vsg::vec4Array::create(30, vsg::vec4{});
    m_parameters->properties.dataVariance = vsg::DYNAMIC_DATA;
    CreateLightingTextures();
    m_reflectionProbe = std::make_unique<ReflectionProbe>();
    m_reflectionProbe->Setup(window->getDevice());

    m_compositeGraph = vsg::RenderGraph::create(window);
    m_compositeGraph->windowResizeHandler = {};
    m_compositeGraph->setClearValues({{0.0002f, 0.0003f, 0.0006f, 1.0f}}, {0.0f, 0});
    auto presentationCamera = vsg::Camera::create(
        vsg::Orthographic::create(-1.0, 1.0, -1.0, 1.0, 0.0, 1.0),
        vsg::LookAt::create(vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 0.0, -1.0), vsg::dvec3(0.0, 1.0, 0.0)),
        m_compositeGraph->viewportState);
    m_compositeView = vsg::View::create(presentationCamera, vsg::ref_ptr<vsg::Node>{}, static_cast<vsg::ViewFeatures>(0));
    // vsgCs enumerates direct RenderGraph -> View children as map views. This
    // presentation view remains hidden from that enumeration. VSG's compile
    // traversal requires a camera even though the fullscreen shader ignores it.
    auto presentation = vsg::Group::create();
    presentation->addChild(m_compositeView);
    m_compositeGraph->addChild(presentation);
    const auto extent = window->extent2D();
    if(!BuildTargets(extent.width, extent.height))
    {
        return false;
    }
    commandGraph->addChild(m_compositeGraph);
    qInfo() << "HDR scene target: R16G16B16A16_SFLOAT linear + sampled D32_SFLOAT reverse depth;"
            << extent.width << "x" << extent.height;
    return true;
}

void HdrPass::CreateLightingTextures()
{
    // RG retains the preceding observation; BA receives the arriving frame.
    m_weatherPixels = vsg::ubvec4Array2D::create(CloudWeather::Width, CloudWeather::Height, vsg::ubvec4{});
    m_weatherPixels->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
    m_weatherPixels->properties.dataVariance = vsg::DYNAMIC_DATA;
    m_weatherPixels->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
    m_weatherPixels->properties.mipLevels = 1;
    auto weatherSampler = vsg::Sampler::create();
    weatherSampler->minFilter = weatherSampler->magFilter = VK_FILTER_LINEAR;
    weatherSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    weatherSampler->addressModeV = weatherSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    weatherSampler->maxLod = 0.0f;
    m_weatherTexture = vsg::DescriptorImage::create(weatherSampler, m_weatherPixels, 11);
    // A one-texel fallback avoids uploading 12 MiB of empty forecast before the
    // first presentation. Full-sized plates are created only when data arrives.
    for(unsigned plate = 0; plate < 3; ++plate)
    {
        m_gfsPixels[plate] = vsg::ubvec4Array2D::create(1, 1, vsg::ubvec4{});
        m_gfsPixels[plate]->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
        m_gfsPixels[plate]->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
        m_gfsPixels[plate]->properties.mipLevels = 1;
        m_gfsTextures[plate] = vsg::DescriptorImage::create(weatherSampler, m_gfsPixels[plate], 12 + plate);
    }
    m_gfsEnvelopePixels = vsg::ubvec4Array2D::create(1, 1, vsg::ubvec4{});
    m_gfsEnvelopePixels->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
    m_gfsEnvelopePixels->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
    m_gfsEnvelopePixels->properties.mipLevels = 1;
    m_gfsEnvelopeTexture = vsg::DescriptorImage::create(weatherSampler, m_gfsEnvelopePixels, 15);
    m_gfsProfilePixels = vsg::ubyteArray3D::create(1, 1, 1, uint8_t(0));
    m_gfsProfilePixels->properties.format = VK_FORMAT_R8_UNORM;
    m_gfsProfilePixels->properties.imageViewType = VK_IMAGE_VIEW_TYPE_3D;
    m_gfsProfilePixels->properties.mipLevels = 1;
    m_gfsProfileTexture = vsg::DescriptorImage::create(weatherSampler, m_gfsProfilePixels, 16);
    const QString nightPath = QStringLiteral(":/vmap/BlackMarble_2016_01deg_gray.jpg");
    QImage nightImage(nightPath);
    m_nightTextureValid = !nightImage.isNull();
    if(m_nightTextureValid)
    {
        nightImage = nightImage.convertToFormat(QImage::Format_Grayscale8);
    }
    else
    {
        qWarning().noquote() << "Earth night-light texture unavailable:" << nightPath << "; using 1x1 black texture";
        nightImage = QImage(1, 1, QImage::Format_Grayscale8);
        nightImage.fill(0);
    }
    auto nightData = vsg::ubyteArray2D::create(static_cast<uint32_t>(nightImage.width()),
        static_cast<uint32_t>(nightImage.height()));
    nightData->properties.format = VK_FORMAT_R8_UNORM;
    nightData->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
    nightData->properties.mipLevels = 1;
    // Preserve source rows: v=0 is the north pole, u=0.5 is longitude zero.
    for(int y = 0; y < nightImage.height(); ++y)
    {
        std::memcpy(nightData->dataPointer(static_cast<size_t>(y) * nightImage.width()),
            nightImage.constScanLine(y), static_cast<size_t>(nightImage.width()));
    }
    auto nightSampler = vsg::Sampler::create();
    nightSampler->minFilter = nightSampler->magFilter = VK_FILTER_LINEAR;
    nightSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    nightSampler->addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    nightSampler->addressModeV = nightSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    nightSampler->maxLod = 0.0f;
    m_nightTexture = vsg::DescriptorImage::create(nightSampler, nightData, 3);

    TerrainHeightGridView terrain;
    m_waterMaskValid = ReadEarthSurfaceTerrain(terrain);
    const uint32_t waterWidth = m_waterMaskValid ? static_cast<uint32_t>(terrain.width - 1) : 1;
    const uint32_t waterHeight = m_waterMaskValid ? static_cast<uint32_t>(terrain.height) : 1;
    auto waterData = vsg::ubyteArray2D::create(waterWidth, waterHeight);
    waterData->properties.format = VK_FORMAT_R8_UNORM;
    waterData->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
    waterData->properties.mipLevels = 1;
    waterData->properties.dataVariance = vsg::STATIC_DATA;
    if(m_waterMaskValid)
    {
        // Remove ETOPO's duplicate +180 column; the two pole rows are retained.
        // For geographic UV, sample (u+0.5/2160, (v*1080+0.5)/1081).
        for(uint32_t y = 0; y < waterHeight; ++y)
        {
            for(uint32_t x = 0; x < waterWidth; ++x)
            {
                const float height = terrain.samples[static_cast<std::size_t>(y) * terrain.width + x];
                const float sea = std::clamp(-height / 60.0f, 0.0f, 1.0f);
                (*waterData)(x, y) = static_cast<uint8_t>(sea * sea * (3.0f - 2.0f * sea) * 255.0f + 0.5f);
            }
        }
    }
    else
    {
        (*waterData)(0, 0) = 0;
    }
    // Reuse the linear, longitude-repeat/latitude-clamp sampler and immutable texture
    // descriptor across every target resize, just like night lights and cloud noise.
    m_waterMask = vsg::DescriptorImage::create(nightSampler, waterData, 5);
    qInfo().noquote() << "Earth water mask:" << waterWidth << "x" << waterHeight
        << "R8_UNORM, valid=" << m_waterMaskValid;

    constexpr uint32_t noiseSize = 64;
    auto noiseData = vsg::ubyteArray3D::create(noiseSize, noiseSize, noiseSize);
    noiseData->properties.format = VK_FORMAT_R8_UNORM;
    // Explicit 3D type makes VSG allocate depth=64 and one image layer.
    noiseData->properties.imageViewType = VK_IMAGE_VIEW_TYPE_3D;
    noiseData->properties.mipLevels = 1;
    uint32_t random = 0x6d2b79f5u;
    for(auto& value : *noiseData)
    {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
        value = static_cast<uint8_t>(random >> 24);
    }
    auto noiseSampler = vsg::Sampler::create();
    noiseSampler->minFilter = noiseSampler->magFilter = VK_FILTER_LINEAR;
    noiseSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    noiseSampler->addressModeU = noiseSampler->addressModeV = noiseSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    noiseSampler->maxLod = 0.0f;
    m_cloudNoise = vsg::DescriptorImage::create(noiseSampler, noiseData, 4);
    qInfo().noquote() << "Earth lighting textures:" << nightPath << nightImage.width() << "x" << nightImage.height()
        << "R8_UNORM, valid=" << m_nightTextureValid << "; cloud noise:" << noiseSize << "x" << noiseSize << "x" << noiseSize << "R8_UNORM";
}

bool HdrPass::BuildTargets(uint32_t width, uint32_t height)
{
    auto device = m_window->getDevice();
    vsg::ImageViews views;
    for(const auto format : {kColorFormat, kDepthFormat})
    {
        const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT
            | (format == kColorFormat ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        VkImageFormatProperties properties{};
        const auto result = vkGetPhysicalDeviceImageFormatProperties(*device->getPhysicalDevice(), format,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &properties);
        if(result != VK_SUCCESS || width == 0 || height == 0
            || width > properties.maxExtent.width || height > properties.maxExtent.height
            || !(properties.sampleCounts & VK_SAMPLE_COUNT_1_BIT))
        {
            qWarning() << "HDR target unavailable:" << format << width << height << "VkResult" << result
                       << "; using direct rendering";
            return false;
        }
        auto image = vsg::Image::create();
        image->imageType = VK_IMAGE_TYPE_2D;
        image->format = format;
        image->extent = {width, height, 1};
        image->mipLevels = 1;
        image->arrayLayers = 1;
        image->samples = VK_SAMPLE_COUNT_1_BIT;
        image->tiling = VK_IMAGE_TILING_OPTIMAL;
        image->usage = usage;
        image->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        image->sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        views.push_back(vsg::createImageView(device, image,
            format == kColorFormat ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT));
    }
    auto framebuffer = vsg::Framebuffer::create(m_scenePass, views, width, height, 1);

    auto colorSampler = vsg::Sampler::create();
    colorSampler->minFilter = VK_FILTER_LINEAR;
    colorSampler->magFilter = VK_FILTER_LINEAR;
    colorSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    colorSampler->addressModeU = colorSampler->addressModeV = colorSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    colorSampler->maxLod = 0.0f;
    auto depthSampler = vsg::Sampler::create();
    depthSampler->minFilter = depthSampler->magFilter = VK_FILTER_NEAREST;
    depthSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    depthSampler->addressModeU = depthSampler->addressModeV = depthSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    depthSampler->maxLod = 0.0f;
    auto colorTexture = vsg::DescriptorImage::create(vsg::ImageInfo::create(
        colorSampler, views[0], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL), 0);
    auto depthTexture = vsg::DescriptorImage::create(vsg::ImageInfo::create(
        depthSampler, views[1], VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL), 1);
    auto parameters = vsg::DescriptorBuffer::create(m_parameters, 2);
    auto descriptorLayout = vsg::DescriptorSetLayout::create(vsg::DescriptorSetLayoutBindings{
        {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {11, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {12, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {13, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {14, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {15, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {16, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}});
    auto layout = vsg::PipelineLayout::create(vsg::DescriptorSetLayouts{descriptorLayout}, vsg::PushConstantRanges{});
    auto rasterization = vsg::RasterizationState::create();
    rasterization->cullMode = VK_CULL_MODE_NONE;
    auto depthState = vsg::DepthStencilState::create();
    depthState->depthTestEnable = VK_FALSE;
    depthState->depthWriteEnable = VK_FALSE;
    auto pipeline = vsg::GraphicsPipeline::create(layout, vsg::ShaderStages{
        vsg::ShaderStage::create(VK_SHADER_STAGE_VERTEX_BIT, "main",
            vsg::ShaderModule::SPIRV(std::begin(EarthCompositeVert), std::end(EarthCompositeVert))),
        vsg::ShaderStage::create(VK_SHADER_STAGE_FRAGMENT_BIT, "main",
            vsg::ShaderModule::SPIRV(std::begin(EarthCompositeFrag), std::end(EarthCompositeFrag)))},
        vsg::GraphicsPipelineStates{vsg::VertexInputState::create(), vsg::InputAssemblyState::create(),
            rasterization, vsg::MultisampleState::create(), depthState, vsg::ColorBlendState::create()});
    m_compositeState = vsg::StateGroup::create();
    m_compositeState->add(vsg::BindGraphicsPipeline::create(pipeline));
    m_compositeSet = vsg::DescriptorSet::create(descriptorLayout,
        vsg::Descriptors{colorTexture, depthTexture, parameters, m_nightTexture, m_cloudNoise, m_waterMask,
            m_reflectionProbe->texture(), m_reflectionProbe->geometryBuffer(), m_reflectionProbe->instanceBuffer(),
            m_reflectionProbe->geometryBuffer(1), m_reflectionProbe->instanceBuffer(1), m_weatherTexture,
            m_gfsTextures[0], m_gfsTextures[1], m_gfsTextures[2], m_gfsEnvelopeTexture, m_gfsProfileTexture});
    m_compositeBinding = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, m_compositeSet);
    m_compositeBinding->dynamicOffsets = {0, 0};
    m_compositeState->add(m_compositeBinding);
    m_compositeState->addChild(vsg::Draw::create(3, 1, 0, 0));
    m_compositeView->children = {m_compositeState};

    // A framebuffer-backed graph must not retain window: VSG's AddViews chooses
    // window before framebuffer when establishing the main View's compile context.
    m_sceneGraph->window = {};
    m_sceneGraph->framebuffer = framebuffer;
    m_sceneGraph->renderPass = m_scenePass;
    m_sceneGraph->renderArea = {{0, 0}, {width, height}};
    // setClearValues identifies depth by its final layout; ours is read-only.
    VkClearValue colorClear{};
    colorClear.color = {{0.0002f, 0.0003f, 0.0006f, 1.0f}};
    VkClearValue depthClear{};
    depthClear.depthStencil = {0.0f, 0};
    m_sceneGraph->clearValues = {colorClear, depthClear};
    m_compositeGraph->renderArea = {{0, 0}, {width, height}};
    // Shared with the presentation camera, so both viewports resize together.
    m_compositeGraph->viewportState->set(0, 0, width, height);
    m_width = width;
    m_height = height;
    return true;
}

bool HdrPass::Resize(uint32_t width, uint32_t height)
{
    if(!m_compositeGraph || (m_width == width && m_height == height))
    {
        return false;
    }
    // SyncSurfaceSize retires the old targets before changing the render graph.
    if(!BuildTargets(width, height))
    {
        RestoreDirectRendering();
    }
    return true;
}

void HdrPass::RestoreDirectRendering()
{
    SetWeatherConsumer(false);
    if(m_weatherEnabled) std::fprintf(stderr, "Cloud weather: disabled (direct rendering)\n");
    m_weatherEnabled = false;
    m_gfsEnabled = false;
    m_gfsProfileEnabled = false;
    m_reflectionProbe->Reset();
    struct ReleaseScenePipelines : vsg::Visitor
    {
        uint32_t viewID{0};
        void apply(vsg::Object& object) override { object.traverse(*this); }
        void apply(vsg::View& view) override
        {
            const auto previous = viewID;
            viewID = view.viewID;
            view.traverse(*this);
            viewID = previous;
        }
        void apply(vsg::BindGraphicsPipeline& binding) override
        {
            if(binding.pipeline) binding.pipeline->release(viewID);
        }
    } release;
    // The same View will now target the window's different attachment formats.
    // VSG caches pipelines by View ID, so a compile alone cannot replace them.
    m_sceneGraph->accept(release);
    auto& children = m_commandGraph->children;
    children.erase(std::remove(children.begin(), children.end(), m_compositeGraph), children.end());
    m_sceneGraph->framebuffer = {};
    m_sceneGraph->renderPass = {};
    m_sceneGraph->window = m_window;
    m_sceneGraph->setClearValues({{0.0002f, 0.0003f, 0.0006f, 1.0f}}, {0.0f, 0});
    m_compositeGraph = {};
    m_compositeView = {};
    m_compositeSet = {};
    m_compositeState = {};
    m_compositeBinding = {};
}

bool HdrPass::Update(const MapRenderer& renderer, GpuFrames* frames)
{
    if(!m_compositeGraph)
    {
        SetWeatherConsumer(false);
        return false;
    }
    const auto camera = renderer.camera();
    if(!camera || !camera->viewMatrix || !camera->projectionMatrix)
    {
        SetWeatherConsumer(false);
        if(m_weatherEnabled) std::fprintf(stderr, "Cloud weather: disabled (camera unavailable)\n");
        m_weatherEnabled = false;
        m_gfsEnabled = false;
        m_gfsProfileEnabled = false;
        m_reflectionProbe->Reset();
        auto& p = *m_parameters;
        p[8] = vsg::vec4{};
        p[28] = vsg::vec4{};
        m_reflectionProbe->WriteParameters(p, {});
        p.dirty();
        return false;
    }
    const auto inverseView = vsg::inverse(camera->viewMatrix->transform());
    const auto projection = camera->projectionMatrix->transform();
    const bool perspectiveMap = renderer.worldNode() && std::abs(projection[2][3] + 1.0) < 1.0e-6;
    const auto right = vsg::normalize(vsg::dvec3(inverseView[0][0], inverseView[0][1], inverseView[0][2]));
    const auto up = vsg::normalize(vsg::dvec3(inverseView[1][0], inverseView[1][1], inverseView[1][2]));
    const auto forward = -vsg::normalize(vsg::dvec3(inverseView[2][0], inverseView[2][1], inverseView[2][2]));
    const auto sun = renderer.sunDirection();
    auto& p = *m_parameters;
    p[0].set(static_cast<float>(inverseView[3][0] / 1000.0), static_cast<float>(inverseView[3][1] / 1000.0),
        static_cast<float>(inverseView[3][2] / 1000.0), perspectiveMap && renderer.atmosphereEnabled() ? 1.0f : 0.0f);
    p[1].set(static_cast<float>(right.x), static_cast<float>(right.y), static_cast<float>(right.z), static_cast<float>(1.0 / projection[0][0]));
    p[2].set(static_cast<float>(up.x), static_cast<float>(up.y), static_cast<float>(up.z), static_cast<float>(1.0 / projection[1][1]));
    p[3].set(static_cast<float>(forward.x), static_cast<float>(forward.y), static_cast<float>(forward.z), perspectiveMap && renderer.sunVisible() ? 1.0f : 0.0f);
    p[4].set(static_cast<float>(sun.x), static_cast<float>(sun.y), static_cast<float>(sun.z), 1.0f);
    p[5].set(static_cast<float>(GeoMath::SemiMajorAxis() / 1000.0), static_cast<float>(GeoMath::SemiMinorAxis() / 1000.0),
        static_cast<float>(projection[2][2]), static_cast<float>(projection[3][2] / 1000.0));
    p[6].set(renderer.defaultEarthVisible() && std::abs(projection[2][3] + 1.0) < 1.0e-6 ? 1.0f : 0.0f,
        renderer.cloudWindPhase(), m_nightTextureValid ? 1.0f : 0.0f,
        std::abs(projection[2][3] + 1.0) < 1.0e-6 ? 1.0f : 0.0f);
    p[7].set(renderer.waterWavePhase(), m_waterMaskValid ? 1.0f : 0.0f,
        1.0f / static_cast<float>(m_width), 1.0f / static_cast<float>(m_height));
    const bool eligible = m_framePresented && p[0].w > 0.5f && p[6].x > 0.5f && renderer.realtimeSky();
    SetWeatherConsumer(eligible);
    const auto frame = eligible && m_weather ? m_weather->Latest() : nullptr;
    const bool enabled = frame && frame->cells.size() == CloudWeather::Width * CloudWeather::Height * 2;
    const auto now = std::chrono::steady_clock::now();
    float blend = m_weatherUtc ? std::clamp(std::chrono::duration<float>(now - m_weatherBlendStart).count() / 2.0f, 0.0f, 1.0f) : 0.0f;
    if(enabled && frame->observedUtc != m_weatherUtc)
    {
        const auto* cells = reinterpret_cast<const unsigned char*>(frame->cells.constData());
        size_t i = 0;
        for(auto& pixel : *m_weatherPixels)
        {
            // Fold an interrupted transition only on arrival, never each frame.
            pixel.r = static_cast<unsigned char>(pixel.r * (1.0f - blend) + pixel.b * blend);
            pixel.g = static_cast<unsigned char>(pixel.g * (1.0f - blend) + pixel.a * blend);
            // Premultiply before GPU bilinear filtering, including missing-cell edges.
            pixel.b = static_cast<unsigned char>((unsigned(cells[i]) * cells[i + 1] + 127) / 255);
            pixel.a = cells[i + 1];
            i += 2;
        }
        m_weatherPixels->dirty();
        m_weatherUtc = frame->observedUtc;
        m_weatherBlendStart = now;
        blend = 0.0f;
        m_weatherBlending = true;
        std::fprintf(stderr, "Cloud weather: blend utc %lld\n", m_weatherUtc);
    }
    if(enabled && m_weatherBlending && blend >= 1.0f)
    {
        m_weatherBlending = false;
        std::fprintf(stderr, "Cloud weather: active utc %lld\n", m_weatherUtc);
    }
    if(m_weatherEnabled && !enabled)
        std::fprintf(stderr, "Cloud weather: disabled (%s)\n", renderer.realtimeSky() ? "view or data unavailable" : "fixed simulation time");
    m_weatherEnabled = enabled;
    p[28].set(enabled ? 1.0f : 0.0f, blend, 0.0f, 0.0f);
    const auto gfs = eligible && m_weather ? m_weather->LatestGfs() : nullptr;
    constexpr size_t gfsPlateBytes = size_t(GfsFrame::Width) * GfsFrame::Height * 4;
    const bool gfsEnabled = gfs && gfs->cycleUtc > 0 && gfs->validUtc > 0 &&
        size_t(gfs->cells.size()) == 3 * gfsPlateBytes;
    const bool newGfs = gfsEnabled && (gfs->cycleUtc != m_gfsCycleUtc || gfs->validUtc != m_gfsValidUtc);
    if(newGfs)
    {
        for(unsigned plate = 0; plate < 3; ++plate)
        {
            if(m_gfsPixels[plate]->width() != GfsFrame::Width)
            {
                m_gfsPixels[plate] = vsg::ubvec4Array2D::create(GfsFrame::Width, GfsFrame::Height);
                m_gfsPixels[plate]->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
                m_gfsPixels[plate]->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
                m_gfsPixels[plate]->properties.mipLevels = 1;
                m_gfsPixels[plate]->properties.dataVariance = vsg::DYNAMIC_DATA;
                m_gfsTextures[plate] = vsg::DescriptorImage::create(
                    m_weatherTexture->imageInfoList.front()->sampler, m_gfsPixels[plate], 12 + plate);
            }
            std::memcpy(m_gfsPixels[plate]->dataPointer(), gfs->cells.constData() + plate * gfsPlateBytes, gfsPlateBytes);
            m_gfsPixels[plate]->dirty();
        }
        m_gfsCycleUtc = gfs->cycleUtc;
        m_gfsValidUtc = gfs->validUtc;
    }
    if(gfsEnabled && (!m_gfsEnabled || newGfs))
        std::fprintf(stderr, "GFS weather: active cycle %lld valid %lld\n", m_gfsCycleUtc, m_gfsValidUtc);
    m_gfsEnabled = gfsEnabled;
    p[28].z = gfsEnabled ? 1.0f : 0.0f;
    const bool profileEnabled = gfsEnabled && gfs->profile.size() == GfsFrame::ProfileBytes;
    // The optional extension can arrive after its base frame, without changing
    // either timestamp. Track its upload independently of the eleven fields.
    const bool newProfile = profileEnabled && (gfs->cycleUtc != m_gfsProfileCycleUtc ||
        gfs->validUtc != m_gfsProfileValidUtc);
    if(newProfile)
    {
        if(m_gfsEnvelopePixels->width() != GfsFrame::Width)
        {
            m_gfsEnvelopePixels = vsg::ubvec4Array2D::create(GfsFrame::Width, GfsFrame::Height);
            m_gfsEnvelopePixels->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
            m_gfsEnvelopePixels->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
            m_gfsEnvelopePixels->properties.mipLevels = 1;
            m_gfsEnvelopePixels->properties.dataVariance = vsg::DYNAMIC_DATA;
            m_gfsProfilePixels = vsg::ubyteArray3D::create(GfsFrame::Width, GfsFrame::Height, GfsFrame::ProfileSlices);
            m_gfsProfilePixels->properties.format = VK_FORMAT_R8_UNORM;
            m_gfsProfilePixels->properties.imageViewType = VK_IMAGE_VIEW_TYPE_3D;
            m_gfsProfilePixels->properties.mipLevels = 1;
            m_gfsProfilePixels->properties.dataVariance = vsg::DYNAMIC_DATA;
            const auto sampler = m_weatherTexture->imageInfoList.front()->sampler;
            m_gfsEnvelopeTexture = vsg::DescriptorImage::create(sampler, m_gfsEnvelopePixels, 15);
            m_gfsProfileTexture = vsg::DescriptorImage::create(sampler, m_gfsProfilePixels, 16);
        }
        std::memcpy(m_gfsEnvelopePixels->dataPointer(), gfs->profile.constData(), gfsPlateBytes);
        std::memcpy(m_gfsProfilePixels->dataPointer(), gfs->profile.constData() + gfsPlateBytes,
            size_t(GfsFrame::Width) * GfsFrame::Height * GfsFrame::ProfileSlices);
        m_gfsEnvelopePixels->dirty();
        m_gfsProfilePixels->dirty();
        m_gfsProfileCycleUtc = gfs->cycleUtc;
        m_gfsProfileValidUtc = gfs->validUtc;
    }
    if(profileEnabled && (!m_gfsProfileEnabled || newProfile))
        std::fprintf(stderr, "GFS profile: active cycle %lld valid %lld\n", m_gfsProfileCycleUtc, m_gfsProfileValidUtc);
    m_gfsProfileEnabled = profileEnabled;
    p[28].w = profileEnabled ? 1.0f : 0.0f;
    // Both flow phases share wall-clock UTC across views and process restarts.
    // Reset each phase only while its weight is zero; displacement remains
    // bounded to ten minutes instead of stretching local flow for hours.
    const double flowPhase = double(QDateTime::currentMSecsSinceEpoch() % 600000) / 600000.0;
    const float flowBlend = static_cast<float>(std::abs(2.0 * flowPhase - 1.0));
    p[29].set(static_cast<float>(flowPhase * 600.0),
        static_cast<float>(std::fmod(flowPhase + 0.5, 1.0) * 600.0),
        flowBlend * flowBlend * (3.0f - 2.0f * flowBlend), 0.0f);
    p[8].set(renderer.reflectionWeight(), 0.0f, 0.0f, 0.0f);
    const vsg::dvec3 eye(inverseView[3][0], inverseView[3][1], inverseView[3][2]);
    m_reflectionProbe->Update(renderer, eye, forward, *m_compositeBinding, frames);
    m_reflectionProbe->WriteParameters(p, eye);
    p.dirty();
    const auto texture = m_reflectionProbe->texture();
    if(m_compositeSet->descriptors[6] == texture && m_compositeSet->descriptors[12] == m_gfsTextures[0] &&
        m_compositeSet->descriptors[15] == m_gfsEnvelopeTexture &&
        m_compositeSet->descriptors[16] == m_gfsProfileTexture) return false;

    // ProbeScene's capacity callback above updated the currently compiled set.
    // The replacement keeps those same SSBO descriptors and all HDR attachments.
    auto descriptors = m_compositeSet->descriptors;
    descriptors[6] = texture;
    for(unsigned plate = 0; plate < 3; ++plate) descriptors[12 + plate] = m_gfsTextures[plate];
    descriptors[15] = m_gfsEnvelopeTexture;
    descriptors[16] = m_gfsProfileTexture;
    auto set = vsg::DescriptorSet::create(m_compositeSet->setLayout, descriptors);
    auto binding = vsg::BindDescriptorSet::create(VK_PIPELINE_BIND_POINT_GRAPHICS, m_compositeBinding->layout, 0, set);
    binding->dynamicOffsets = m_compositeBinding->dynamicOffsets;
    // Recreate the command as well: VSG caches its compiled VkDescriptorSet.
    m_compositeState->stateCommands[1] = binding;
    m_compositeSet = set;
    m_compositeBinding = binding;
    return true;
}

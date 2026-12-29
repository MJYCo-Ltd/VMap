#include "ModelEnvironment.h"
#include "IblFormat.h"
#include "ModelIbl.h"

#include <QDebug>
#include <QFile>
#include <QtEndian>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace
{
uint32_t CubeBytes(uint32_t size, uint32_t levels)
{
    uint32_t bytes = 0;
    for(uint32_t level = 0; level < levels; ++level)
    {
        const uint32_t width = std::max(1u, size >> level);
        bytes += width * width * 6 * 8;
    }
    return bytes;
}

using EnvironmentImages = std::array<vsg::ref_ptr<vsg::DescriptorImage>, 5>;

vsg::ref_ptr<vsg::ubyteArray> LoadStorage()
{
    QFile file(QStringLiteral(":/vmap/ibl.bin"));
    if(!file.open(QIODevice::ReadOnly))
    {
        qWarning() << "Model IBL unavailable: cannot open :/vmap/ibl.bin; retaining legacy environment fill";
        return {};
    }
    const QByteArray bytes = file.readAll();
    constexpr uint32_t headerBytes = 5 * sizeof(uint32_t);
    const uint32_t diffuseBytes = CubeBytes(IblFormat::DiffuseSize, 1);
    const uint32_t specularBytes = CubeBytes(IblFormat::SpecularSize, IblFormat::Levels);
    const uint32_t lutBytes = IblFormat::BrdfSize * IblFormat::BrdfSize * 4;
    const uint32_t payloadBytes = 2 * diffuseBytes + 2 * specularBytes + lutBytes;
    if(bytes.size() != headerBytes + payloadBytes)
    {
        qWarning() << "Model IBL unavailable: invalid resource length" << bytes.size() << "; retaining legacy environment fill";
        return {};
    }
    const uint32_t expected[] = {IblFormat::Magic, IblFormat::DiffuseSize, IblFormat::SpecularSize, IblFormat::Levels, IblFormat::BrdfSize};
    for(uint32_t i = 0; i < 5; ++i)
    {
        if(qFromLittleEndian<uint32_t>(bytes.constData() + i * sizeof(uint32_t)) != expected[i])
        {
            qWarning() << "Model IBL unavailable: invalid resource header field" << i << "; retaining legacy environment fill";
            return {};
        }
    }
    auto storage = vsg::ubyteArray::create(payloadBytes);
    std::memcpy(storage->dataPointer(), bytes.constData() + headerBytes, payloadBytes);
    qInfo() << "Model IBL resource: :/vmap/ibl.bin" << bytes.size() << "bytes; RGBA16F diffuse"
            << IblFormat::DiffuseSize << "specular" << IblFormat::SpecularSize << "baked levels" << IblFormat::Levels
            << "; RG16F BRDF" << IblFormat::BrdfSize << "; process-shared CPU bytes";
    return storage;
}

EnvironmentImages CreateImages(const vsg::ref_ptr<vsg::ubyteArray>& storage)
{
    auto diffuseSampler = vsg::Sampler::create();
    diffuseSampler->minFilter = diffuseSampler->magFilter = VK_FILTER_LINEAR;
    diffuseSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    diffuseSampler->addressModeU = diffuseSampler->addressModeV = diffuseSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    diffuseSampler->maxLod = 0.0f;
    auto specularSampler = vsg::Sampler::create();
    specularSampler->minFilter = specularSampler->magFilter = VK_FILTER_LINEAR;
    specularSampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    specularSampler->addressModeU = specularSampler->addressModeV = specularSampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    // This VSG treats Sampler::maxLod as a level count when determining uploads.
    // Keep all eight baked levels; shader samples are separately clamped to LOD 7.
    specularSampler->maxLod = static_cast<float>(IblFormat::Levels);

    uint32_t offset = 0;
    auto cube = [&](uint32_t size, uint32_t levels, uint32_t binding, vsg::ref_ptr<vsg::Sampler> sampler)
    {
        auto layout = vsg::MipmapLayout::create(levels);
        uint32_t mipOffset = 0;
        for(uint32_t level = 0; level < levels; ++level)
        {
            const uint32_t width = std::max(1u, size >> level);
            layout->set(level, vsg::uivec4(width, width, 1, mipOffset));
            mipOffset += width * width * 6 * 8;
        }
        vsg::Data::Properties properties(VK_FORMAT_R16G16B16A16_SFLOAT);
        properties.imageViewType = VK_IMAGE_VIEW_TYPE_CUBE;
        properties.mipLevels = static_cast<uint8_t>(levels);
        // ushort vectors retain the half-float bit pattern without CPU conversion.
        // Explicit byte offsets preserve mip-major / six-face order on upload.
        auto data = vsg::usvec4Array3D::create(storage, offset, 8, size, size, 6, properties, layout.get());
        offset += mipOffset;
        return vsg::DescriptorImage::create(sampler, data, binding);
    };
    EnvironmentImages images;
    images[0] = cube(IblFormat::DiffuseSize, 1, 0, diffuseSampler);
    images[1] = cube(IblFormat::SpecularSize, IblFormat::Levels, 1, specularSampler);
    images[2] = cube(IblFormat::DiffuseSize, 1, 2, diffuseSampler);
    images[3] = cube(IblFormat::SpecularSize, IblFormat::Levels, 3, specularSampler);
    vsg::Data::Properties lutProperties(VK_FORMAT_R16G16_SFLOAT);
    lutProperties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
    lutProperties.mipLevels = 1;
    auto lut = vsg::usvec2Array2D::create(storage, offset, 4, IblFormat::BrdfSize, IblFormat::BrdfSize, lutProperties);
    images[4] = vsg::DescriptorImage::create(diffuseSampler, lut, 4);
    return images;
}

bool SupportsImages(vsg::Device* device)
{
    if(!device) return false;
    auto physical = device->getPhysicalDevice();
    for(const auto format : {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16_SFLOAT})
    {
        VkFormatProperties features{};
        vkGetPhysicalDeviceFormatProperties(*physical, format, &features);
        const VkFormatFeatureFlags required = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        if((features.optimalTilingFeatures & required) != required) return false;
        VkImageFormatProperties properties{};
        const bool cube = format == VK_FORMAT_R16G16B16A16_SFLOAT;
        const auto result = vkGetPhysicalDeviceImageFormatProperties(*physical, format, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0, &properties);
        const uint32_t size = cube ? IblFormat::SpecularSize : IblFormat::BrdfSize;
        if(result != VK_SUCCESS || properties.maxExtent.width < size || properties.maxExtent.height < size
            || properties.maxMipLevels < (cube ? IblFormat::Levels : 1u) || properties.maxArrayLayers < (cube ? 6u : 1u)) return false;
    }
    return true;
}
}

bool ModelEnvironment::Ensure(vsg::Device* device)
{
    if(m_attempted) return static_cast<bool>(m_environment);
    m_attempted = true;
    if(!SupportsImages(device))
    {
        qWarning() << "Model IBL unavailable: sampled linear half-float cube/LUT unsupported; retaining legacy environment fill";
        return false;
    }
    // Cache only CPU bytes: Sampler::compile mutates implementation slots.
    // GPU samplers/descriptors belong to this renderer and its model instances.
    static const vsg::ref_ptr<vsg::ubyteArray> storage = LoadStorage();
    if(!storage) return false;
    const auto images = CreateImages(storage);
    if(!images[0]) return false;
    m_parameters = vsg::vec4Array::create(4);
    m_parameters->properties.dataVariance = vsg::DYNAMIC_DATA;
    (*m_parameters)[0].set(1.0f, 0.0f, 0.0f, 0.0f);
    (*m_parameters)[1].set(0.0f, 1.0f, 0.0f, 0.0f);
    (*m_parameters)[2].set(0.0f, 0.0f, 1.0f, static_cast<float>(IblFormat::Levels - 1));
    (*m_parameters)[3].set(0.0f, 0.0f, 0.0f, 0.0f);
    vsg::DescriptorSetLayoutBindings bindings;
    vsg::Descriptors descriptors;
    for(uint32_t i = 0; i < images.size(); ++i)
    {
        bindings.push_back({i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
        descriptors.push_back(images[i]);
    }
    bindings.push_back({5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr});
    descriptors.push_back(vsg::DescriptorBuffer::create(m_parameters, 5));
    m_environment = vsg::DescriptorSet::create(vsg::DescriptorSetLayout::create(bindings), descriptors);
    return true;
}

bool ModelEnvironment::Bind(vsg::Node& instance, vsg::Device* device)
{
    if(!Ensure(device)) return false;
    if(!ModelIbl::Bind(instance, m_environment))
    {
        qWarning() << "Model IBL bind unavailable for this instance; retaining original model pipeline";
        return false;
    }
    m_bound = true;
    qInfo() << "Model IBL bound: renderer-shared GPU textures, renderer-local vec4[4], set=2, maxLod=" << IblFormat::Levels - 1;
    return true;
}

void ModelEnvironment::Update(const vsg::dmat4& inverseView, const vsg::dvec3& up,
                              const vsg::dvec3& sun, const SceneColor& night, bool map2d, bool fillEnabled, float reflectionWeight)
{
    if(!m_bound) return;
    const auto z = vsg::normalize(up);
    auto x = sun - z * vsg::dot(sun, z);
    if(vsg::length(x) < 1.0e-6)
    {
        const auto reference = std::abs(z.z) < 0.9 ? vsg::dvec3(0.0, 0.0, 1.0) : vsg::dvec3(0.0, 1.0, 0.0);
        x = vsg::cross(reference, z);
    }
    x = vsg::normalize(x);
    const auto y = vsg::cross(z, x);
    const vsg::dvec3 eyeX(inverseView[0][0], inverseView[0][1], inverseView[0][2]);
    const vsg::dvec3 eyeY(inverseView[1][0], inverseView[1][1], inverseView[1][2]);
    const vsg::dvec3 eyeZ(inverseView[2][0], inverseView[2][1], inverseView[2][2]);
    const float altitude = static_cast<float>(vsg::dot(sun, z));
    const float dayT = std::clamp((altitude + 0.10f) / 0.45f, 0.0f, 1.0f);
    const float day = dayT * dayT * (3.0f - 2.0f * dayT);
    const float duskT = std::clamp((altitude + 0.14f) / 0.11f, 0.0f, 1.0f);
    const float dusk = (1.0f - day) * duskT * duskT * (3.0f - 2.0f * duskT);
    const float dark = std::max(0.0f, 1.0f - day - dusk);
    const float mode = map2d ? 0.0f : (fillEnabled ? 2.0f : 1.0f) + (reflectionWeight > 0.0f ? 4.0f : 0.0f);
    auto& p = *m_parameters;
    p[0].set(static_cast<float>(vsg::dot(x, eyeX)), static_cast<float>(vsg::dot(x, eyeY)), static_cast<float>(vsg::dot(x, eyeZ)), day);
    p[1].set(static_cast<float>(vsg::dot(y, eyeX)), static_cast<float>(vsg::dot(y, eyeY)), static_cast<float>(vsg::dot(y, eyeZ)), dusk);
    p[2].set(static_cast<float>(vsg::dot(z, eyeX)), static_cast<float>(vsg::dot(z, eyeY)), static_cast<float>(vsg::dot(z, eyeZ)), static_cast<float>(IblFormat::Levels - 1));
    p[3].set(dark * (0.025f + 0.12f * std::clamp(night.fR, 0.0f, 1.0f)),
        dark * (0.032f + 0.12f * std::clamp(night.fG, 0.0f, 1.0f)),
        dark * (0.045f + 0.12f * std::clamp(night.fB, 0.0f, 1.0f)), mode);
    p.dirty();
}

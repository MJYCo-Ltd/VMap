#include "ReflectionProbe.h"
#include "GpuFrames.h"
#include "MapRenderer.h"
#include "SharedGpuBudget.h"

#include <QDebug>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <new>
#include <numeric>

namespace
{
// x/y are atlas coordinates; z is the positive major cube component.
vsg::vec3 FacePoint(const vsg::vec3& p, uint32_t face)
{
    switch(face)
    {
    case 0: return {-p.z, -p.y, p.x};
    case 1: return {p.z, -p.y, -p.x};
    case 2: return {p.x, p.z, p.y};
    case 3: return {p.x, -p.z, -p.y};
    case 4: return {p.x, -p.y, p.z};
    default: return {-p.x, -p.y, -p.z};
    }
}

float ClipDistance(const vsg::vec3& p, uint32_t plane)
{
    switch(plane)
    {
    case 0: return p.z - 0.00001f;
    case 1: return p.z + p.x;
    case 2: return p.z - p.x;
    case 3: return p.z + p.y;
    default: return p.z - p.y;
    }
}

float Edge(const vsg::vec2& a, const vsg::vec2& b, const vsg::vec2& p)
{
    return (b.x - a.x) * (p.y - a.y) - (b.y - a.y) * (p.x - a.x);
}

float ThinWidth(const ProbeBounds& box)
{
    const auto extent = box.max - box.min;
    std::array<float, 3> dimensions{extent.x, extent.y, extent.z};
    std::sort(dimensions.begin(), dimensions.end());
    return dimensions[1];
}

// Inputs are clipped to nonnegative pixel-centre coordinates before integer
// conversion. This is ceil(minimum - .5), floor(maximum - .5) without libm.
bool PixelRange(float minimum, float maximum, int clipLow, int clipHigh, int& low, int& high)
{
    minimum = std::max(minimum, clipLow + 0.5f);
    maximum = std::min(maximum, clipHigh + 0.5f);
    if(minimum > maximum) return false;
    const float first = minimum - 0.5f;
    low = static_cast<int>(first);
    low += static_cast<float>(low) < first;
    high = static_cast<int>(maximum - 0.5f);
    return low <= high;
}
}

struct ReflectionProbe::RasterCache
{
    static constexpr int TileSize = 24;
    static constexpr int TilesAcross = FaceSize / TileSize;
    static constexpr int TilesPerFace = TilesAcross * TilesAcross;
    struct Region
    {
        int left{FaceSize}, top{FaceSize}, right{-1}, bottom{-1};
        bool inside{false};
        float nearDistance{0.0f};
        bool empty() const { return left > right || top > bottom; }
        bool overlaps(const Region& other) const
        {
            return !empty() && !other.empty() && left <= other.right && right >= other.left
                && top <= other.bottom && bottom >= other.top;
        }
        void include(const Region& other)
        {
            if(other.empty()) return;
            left = std::min(left, other.left);
            right = std::max(right, other.right);
            top = std::min(top, other.top);
            bottom = std::max(bottom, other.bottom);
        }
    };
    struct Chunk { std::array<Region, 6> faces; };
    // maxDistance stays an upper bound when a nearer sample replaces a pixel.
    // This deliberately permits missed culling, never a false occlusion.
    struct Tile { uint32_t empty{TileSize * TileSize}; float maxDistance{0.0f}; };
    struct FineChunk
    {
        uint64_t revision{};
        size_t count{};
        std::vector<ProbeBounds> boxes;
    };
    static constexpr size_t FineFaces = 16;
    std::array<std::vector<Chunk>, 3> chunks;
    std::array<std::array<Tile, 6 * TilesPerFace>, 3> tiles;
    std::vector<ProbeChunk> previousChunks;
    std::vector<FineChunk> fineChunks;

    static Region Project(const ProbeBounds& box, const vsg::vec3& center, uint32_t face)
    {
        const auto a = FacePoint(box.min - center, face);
        const auto b = FacePoint(box.max - center, face);
        const vsg::vec3 lo(std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z));
        const vsg::vec3 hi(std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z));
        Region result;
        if(hi.z < 0.00001f || lo.x > hi.z || hi.x < -hi.z || lo.y > hi.z || hi.y < -hi.z) return result;
        result.inside = lo.z >= 0.00001f && lo.x >= -lo.z && hi.x <= lo.z && lo.y >= -lo.z && hi.y <= lo.z;
        result.left = result.top = 0;
        result.right = result.bottom = FaceSize - 1;
        if(lo.z >= 0.00001f)
        {
            const float inverseNear = 1.0f / lo.z;
            const float inverseFar = 1.0f / hi.z;
            const float minX = lo.x * (lo.x < 0.0f ? inverseNear : inverseFar);
            const float maxX = hi.x * (hi.x > 0.0f ? inverseNear : inverseFar);
            const float minY = lo.y * (lo.y < 0.0f ? inverseNear : inverseFar);
            const float maxY = hi.y * (hi.y > 0.0f ? inverseNear : inverseFar);
            if(!PixelRange((minX * 0.5f + 0.5f) * FaceSize, (maxX * 0.5f + 0.5f) * FaceSize,
                    0, FaceSize - 1, result.left, result.right)
                || !PixelRange((minY * 0.5f + 0.5f) * FaceSize, (maxY * 0.5f + 0.5f) * FaceSize,
                    0, FaceSize - 1, result.top, result.bottom))
                return Region{};
        }
        vsg::vec3 nearest;
        for(uint32_t axis = 0; axis < 3; ++axis)
            nearest[axis] = std::max({box.min[axis] - center[axis], center[axis] - box.max[axis], 0.0f});
        result.nearDistance = vsg::length(nearest);
        return result;
    }

    bool Covered(uint32_t probe, uint32_t face, const Region& region, float nearDistance) const
    {
        for(int y = region.top / TileSize; y <= region.bottom / TileSize; ++y)
        {
            for(int x = region.left / TileSize; x <= region.right / TileSize; ++x)
            {
                const auto& tile = tiles[probe][face * TilesPerFace + y * TilesAcross + x];
                if(tile.empty || tile.maxDistance >= nearDistance) return false;
            }
        }
        return true;
    }
};

struct ReflectionProbe::RayStorage
{
    struct Allocation
    {
        vsg::ref_ptr<vsg::Buffer> buffer;
        vsg::ref_ptr<vsg::DeviceMemory> memory;
        void* mapped{nullptr};
        size_t capacity{0};
        uint32_t stride{0};
        void* Address(uint32_t slot) const { return static_cast<char*>(mapped) + slot * stride; }
        ~Allocation() { if(mapped) memory->unmap(); }
    };
    vsg::ref_ptr<vsg::Device> device;
    std::array<std::unique_ptr<Allocation>, 2> geometry, instances;
    size_t pageVec4{0};
    bool geometryReplaced{false};
    std::array<bool, 2> instancesValid{};
    bool failureLogged{false};
    std::shared_ptr<SharedGpuBudget> budget;
    uint64_t lastReclaim{};

    std::unique_ptr<Allocation> Allocate(size_t required, size_t current, bool instancePage) const
    {
        auto result = std::make_unique<Allocation>();
        // Large pages reserve at most another 256 KiB; small pages use smaller
        // steps. A crossing always asks for a completely full first page.
        const size_t granularity = required >= 16384 ? 16384 : (required >= 1024 ? 256 : (instancePage ? 16 : 64));
        result->capacity = std::min(pageVec4, std::max(current, required ? (required + granularity - 1) / granularity * granularity : size_t{1}));
        VkDeviceSize bytes = result->capacity * sizeof(vsg::vec4);
        if(instancePage)
        {
            // Dynamic offsets select independent coherent ranges. Descriptor
            // range still covers only one page, never the gap or second slot.
            const auto alignment = device->getPhysicalDevice()->getProperties().limits.minStorageBufferOffsetAlignment;
            const auto stride = (bytes + alignment - 1) / alignment * alignment;
            if(stride > UINT32_MAX) throw vsg::Exception{"Reflection instance offset exceeds uint32", VK_ERROR_OUT_OF_DEVICE_MEMORY};
            result->stride = static_cast<uint32_t>(stride);
            bytes += stride;
        }
        result->buffer = vsg::Buffer::create(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE);
        result->buffer->compile(device);
        result->memory = vsg::DeviceMemory::create(device, result->buffer->getMemoryRequirements(device->deviceID),
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        auto status = result->buffer->bind(result->memory, 0);
        if(status != VK_SUCCESS) throw vsg::Exception{"Reflection storage bind failed", status};
        void* mapped = nullptr;
        status = result->memory->map(0, bytes, 0, &mapped);
        if(status != VK_SUCCESS) throw vsg::Exception{"Reflection storage map failed", status};
        result->mapped = mapped;
        budget->Observe(result->memory.get(),result->memory.get(),0,result->memory->getMemoryRequirements().size);
        return result;
    }

    void Write(const std::vector<vsg::vec4>& values, const std::array<std::unique_ptr<Allocation>, 2>& pages, uint32_t slot) const
    {
        const size_t first = std::min(values.size(), pageVec4);
        std::memcpy(pages[0]->Address(slot), values.data(), first * sizeof(vsg::vec4));
        if(values.size() > first)
            std::memcpy(pages[1]->Address(slot), values.data() + first, (values.size() - first) * sizeof(vsg::vec4));
    }

    bool InstancesDiffer(const std::vector<vsg::vec4>& values, uint32_t slot) const
    {
        const size_t first = std::min(values.size(), pageVec4);
        if(std::memcmp(values.data(), instances[0]->Address(slot), first * sizeof(vsg::vec4)) != 0) return true;
        return values.size() > first && std::memcmp(values.data() + first, instances[1]->Address(slot),
            (values.size() - first) * sizeof(vsg::vec4)) != 0;
    }
};

ReflectionProbe::ReflectionProbe()
{
    m_raster = std::make_unique<RasterCache>();
    auto empty = vsg::vec4Array2D::create(1, 1, vsg::vec4{});
    empty->properties.format = VK_FORMAT_R32G32B32A32_SFLOAT;
    empty->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
    empty->properties.mipLevels = 1;
    empty->properties.dataVariance = vsg::STATIC_DATA;
    auto sampler = vsg::Sampler::create();
    // Do not interpolate empty texels or distances across separate surfaces.
    sampler->minFilter = sampler->magFilter = VK_FILTER_NEAREST;
    sampler->mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sampler->addressModeU = sampler->addressModeV = sampler->addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sampler->maxLod = 0.0f;
    m_texture = vsg::DescriptorImage::create(sampler, empty, 6);
    // No Data is attached: VSG's TransferTask must never retain or overwrite
    // these persistently mapped, independently growing storage buffers.
    for(uint32_t page = 0; page < 2; ++page)
    {
        m_rayGeometryBuffer[page] = vsg::DescriptorBuffer::create(vsg::BufferInfoList{}, 7 + 2 * page, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        m_rayInstanceBuffer[page] = vsg::DescriptorBuffer::create(vsg::BufferInfoList{}, 8 + 2 * page, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC);
    }
}

void ReflectionProbe::CreateAtlasPixels()
{
    auto pixels = vsg::vec4Array2D::create(FaceSize * 3, FaceSize * 6, vsg::vec4{});
    pixels->properties.format = VK_FORMAT_R32G32B32A32_SFLOAT;
    pixels->properties.imageViewType = VK_IMAGE_VIEW_TYPE_2D;
    pixels->properties.mipLevels = 1;
    pixels->properties.dataVariance = vsg::DYNAMIC_DATA;
    std::vector<float> rayLengths(FaceSize * FaceSize);
    for(uint32_t y = 0; y < FaceSize; ++y)
    {
        for(uint32_t x = 0; x < FaceSize; ++x)
        {
            const float rayX = (x + 0.5f) * (2.0f / FaceSize) - 1.0f;
            const float rayY = (y + 0.5f) * (2.0f / FaceSize) - 1.0f;
            rayLengths[y * FaceSize + x] = std::sqrt(1.0f + rayX * rayX + rayY * rayY);
        }
    }
    m_pixels = std::move(pixels);
    m_rayLengths = std::move(rayLengths);
}

ReflectionProbe::~ReflectionProbe()
{
    LogRayUploads();
}

void ReflectionProbe::Setup(vsg::ref_ptr<vsg::Device> device)
{
    m_rayStorage = std::make_unique<RayStorage>();
    m_rayStorage->device = device;
    m_rayStorage->budget = SharedGpuBudget::For(device);
    m_rayStorage->pageVec4 = device->getPhysicalDevice()->getProperties().limits.maxStorageBufferRange / sizeof(vsg::vec4);
    // Far views compile only four static vec4 placeholders. Mapped storage is
    // attempted by ProbeScene only when complete ray geometry actually exists;
    // failure then keeps these valid descriptors and the full raster fallback.
    for(uint32_t page = 0; page < 2; ++page)
    {
        m_rayGeometryBuffer[page]->bufferInfoList = {vsg::BufferInfo::create(vsg::vec4Array::create(1, vsg::vec4{}))};
        m_rayInstanceBuffer[page]->bufferInfoList = {vsg::BufferInfo::create(vsg::vec4Array::create(1, vsg::vec4{}))};
    }
}

bool ReflectionProbe::EnsureRayCapacity(size_t geometry, size_t instances, vsg::DescriptorSet& descriptorSet, GpuFrames* frames)
{
    auto& storage = *m_rayStorage;
    if(geometry > 2 * storage.pageVec4 || instances > 2 * storage.pageVec4) return false;
    const std::array<size_t, 4> required{std::min(geometry, storage.pageVec4), std::min(instances, storage.pageVec4),
        geometry > storage.pageVec4 ? geometry - storage.pageVec4 : 0,
        instances > storage.pageVec4 ? instances - storage.pageVec4 : 0};
    std::array<bool, 4> grow{};
    std::array<bool, 4> shrink{};
    bool anyGrowth = false;
    bool anyShrink = false;
    const auto tick=storage.budget->Sequence();
    const bool reclaim=frames && storage.budget->Pressured() && (!storage.lastReclaim || tick>=storage.lastReclaim+120);
    for(uint32_t i = 0; i < 4; ++i)
    {
        const auto& current = i % 2 == 0 ? storage.geometry[i / 2] : storage.instances[i / 2];
        grow[i] = required[i] > (current ? current->capacity : 0);
        anyGrowth |= grow[i];
        // A meaningful high-water reduction only. Current ray geometry and both
        // dynamic instance slots always fit; no LOD or reflection mode changes.
        shrink[i]=reclaim && current && current->capacity>std::max(size_t{16384},required[i]*2);
        anyShrink |= shrink[i];
    }
    // Growth is required for this picture; reclamation is optional. Never let
    // a failed replacement of an idle page turn a viable growth into fallback.
    if(anyGrowth) {shrink.fill(false);anyShrink=false;}
    if(!anyGrowth && !anyShrink) return true;
    if(anyShrink) storage.lastReclaim=tick;
    std::array<std::unique_ptr<RayStorage::Allocation>, 4> next;
    std::array<vsg::ref_ptr<vsg::BufferInfo>, 4> bufferInfos;
    try
    {
        for(uint32_t i = 0; i < 4; ++i)
        {
            if(!grow[i] && !shrink[i]) continue;
            const auto& current = i % 2 == 0 ? storage.geometry[i / 2] : storage.instances[i / 2];
            const auto& descriptor = i % 2 == 0 ? m_rayGeometryBuffer[i / 2] : m_rayInstanceBuffer[i / 2];
            next[i] = storage.Allocate(required[i], current && !shrink[i] ? current->capacity : 0, i % 2 != 0);
            bufferInfos[i] = vsg::BufferInfo::create(next[i]->buffer, 0, next[i]->capacity * sizeof(vsg::vec4));
            descriptor->bufferInfoList.reserve(1);
        }
    }
    catch(const vsg::Exception& error)
    {
        if(!storage.failureLogged) qWarning() << "Scene reflection storage unavailable:" << error.what() << error.result;
        storage.failureLogged = true;
        return !anyGrowth;
    }
    catch(const std::bad_alloc&)
    {
        if(!storage.failureLogged) qWarning() << "Scene reflection storage unavailable: host allocation failed";
        storage.failureLogged = true;
        return !anyGrowth;
    }
    // All four allocations and descriptor metadata are ready before any binding
    // changes. A failed page never discards the other pages or their high water.
    if(frames) frames->Drain();
    std::array<std::unique_ptr<RayStorage::Allocation>, 4> old;
    VkDescriptorBufferInfo infos[4]{};
    VkWriteDescriptorSet writes[4]{};
    uint32_t count = 0;
    for(uint32_t i = 0; i < 4; ++i)
    {
        if(!grow[i] && !shrink[i]) continue;
        auto& allocation = i % 2 == 0 ? storage.geometry[i / 2] : storage.instances[i / 2];
        const auto& descriptor = i % 2 == 0 ? m_rayGeometryBuffer[i / 2] : m_rayInstanceBuffer[i / 2];
        old[i] = std::move(allocation);
        allocation = std::move(next[i]);
        descriptor->bufferInfoList.front() = bufferInfos[i];
        infos[count] = {allocation->buffer->vk(storage.device->deviceID), 0, allocation->capacity * sizeof(vsg::vec4)};
        auto& write = writes[count];
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = descriptorSet.vk(storage.device->deviceID);
        write.dstBinding = 7 + i;
        write.descriptorCount = 1;
        write.descriptorType = descriptor->descriptorType;
        write.pBufferInfo = &infos[count++];
    }
    // No submitted set is in use. Keep old allocations through the update.
    if(count) vkUpdateDescriptorSets(*storage.device, count, writes, 0, nullptr);
    storage.geometryReplaced |= grow[0] || grow[2] || shrink[0] || shrink[2];
    if(grow[1] || grow[3] || shrink[1] || shrink[3]) storage.instancesValid.fill(false);
    storage.failureLogged = false;
    const auto capacity = [](const auto& pages)
    {
        return ((pages[0] ? pages[0]->capacity : 1) + (pages[1] ? pages[1]->capacity : 1)) * sizeof(vsg::vec4);
    };
    qInfo() << "Scene reflection storage: geometry" << capacity(storage.geometry) << "instances" << capacity(storage.instances)
            << "used" << geometry * sizeof(vsg::vec4) << instances * sizeof(vsg::vec4)
            << "pages" << (geometry > storage.pageVec4 ? 2 : geometry > 0 ? 1 : 0)
            << (instances > storage.pageVec4 ? 2 : instances > 0 ? 1 : 0)
            << "limit" << storage.pageVec4 * sizeof(vsg::vec4)
            << "reclaim" << int(anyShrink) << "frame" << storage.budget->Frame();
    return true;
}

void ReflectionProbe::LogRayUploads() const
{
    if(m_rayValid)
        qInfo() << "Scene reflection geometry uploads: geometry" << m_geometryUploads << "instances" << m_instanceUploads;
}

void ReflectionProbe::ClearRaster()
{
    m_enabled.fill(false);
    m_valid.fill(false);
    for(auto& cache : m_raster->chunks) cache.clear();
    for(auto& tiles : m_raster->tiles) tiles.fill(RasterCache::Tile{});
    m_raster->previousChunks.clear();
    m_raster->fineChunks.clear();
    if(m_populated)
    {
        std::fill(m_pixels->begin(), m_pixels->end(), vsg::vec4{});
        m_pixels->dirty();
        m_populated = false;
    }
}

void ReflectionProbe::Reset()
{
    LogRayUploads();
    m_scene.Reset();
    m_positioned = false;
    m_boundCount = 0;
    m_rayValid = m_rayOnly = false;
    m_rayGeometrySize = m_rayInstanceCount = 0;
    ClearRaster();
}

void ReflectionProbe::UpdateRayGeometry(GpuFrames* frames)
{
    if(m_scene.rayInstances.empty())
    {
        LogRayUploads();
        m_rayValid = m_rayOnly = false;
        m_rayGeometrySize = m_rayInstanceCount = 0;
        return;
    }
    const bool entering = !m_rayValid;
    if(entering || m_rayRevision != m_scene.rayRevision || m_rayStorage->geometryReplaced)
    {
        // The large immutable mesh is shared. Only a real mesh change (or
        // re-entry after fallback) requires waiting for outstanding readers.
        if(frames) frames->Drain();
        m_rayStorage->Write(m_scene.rayGeometry, m_rayStorage->geometry, 0);
        m_rayRevision = m_scene.rayRevision;
        m_rayStorage->geometryReplaced = false;
        ++m_geometryUploads;
    }
    const size_t instances = (m_scene.rayInstances.size() - 3) / 6;
    const uint32_t slot = frames ? frames->WriteSlot() : 0;
    if(entering || m_rayInstanceCount != instances) m_rayStorage->instancesValid.fill(false);
    if(!m_rayStorage->instancesValid[slot] || m_rayStorage->InstancesDiffer(m_scene.rayInstances, slot))
    {
        m_rayStorage->Write(m_scene.rayInstances, m_rayStorage->instances, slot);
        m_rayStorage->instancesValid[slot] = true;
        ++m_instanceUploads;
    }
    m_rayGeometrySize = m_scene.rayGeometry.size();
    m_rayInstanceCount = instances;
    if(entering || m_rayOnly != m_scene.rayOnly)
        qInfo() << "Scene reflection geometry: triangles" << m_scene.rayTriangles << "instances" << instances
                << "mode" << (m_scene.rayOnly ? "exact" : "hybrid");
    m_rayValid = true;
    m_rayOnly = m_scene.rayOnly;
}

void ReflectionProbe::Update(const MapRenderer& renderer, const vsg::dvec3& eye, const vsg::dvec3& forward,
                              vsg::BindDescriptorSet& binding, GpuFrames* frames)
{
    const double distance = renderer.reflectionDistance();
    if(renderer.reflectionWeight() <= 0.0f || !std::isfinite(distance) || distance <= 0.0)
    {
        if(m_positioned) Reset();
        EnsureRayCapacity(0,0,*binding.descriptorSet,frames);
        for(auto& offset:binding.dynamicOffsets) offset=0;
        return;
    }
    const auto focus = eye + forward * distance;
    const auto radialUp = vsg::normalize(vsg::length(focus) > 1.0 ? focus : eye);
    const auto candidate = focus + radialUp * std::max(1.0, 0.025 * distance);
    const bool moved = !m_positioned || vsg::length(candidate - m_origin) > std::max(2.0, 0.04 * distance);
    if(moved)
    {
        m_origin = candidate;
        m_positioned = true;
    }
    const bool changed = m_scene.Update(renderer, m_origin, 2 * m_rayStorage->pageVec4,
        [&](size_t geometry, size_t instances) { return EnsureRayCapacity(geometry, instances, *binding.descriptorSet, frames); });
    // ProbeScene can return early for an unchanged scene, but other windows may
    // just have triggered shared pressure. Poll without rebuilding the scene.
    if(m_rayStorage->budget->Pressured())
        EnsureRayCapacity(m_scene.rayInstances.empty()?0:m_scene.rayGeometry.size(),m_scene.rayInstances.size(),*binding.descriptorSet,frames);
    const bool sourceChanged = changed || moved;
    // A stationary frame can rotate back to a slot containing an older pose.
    // vkCmdBindDescriptorSets copies these offsets while recording the frame.
    if(sourceChanged || m_rayValid) UpdateRayGeometry(frames);
    for(size_t page = 0; page < m_rayStorage->instances.size(); ++page)
    {
        const auto& allocation = m_rayStorage->instances[page];
        binding.dynamicOffsets[page] = frames && allocation ? frames->WriteSlot() * allocation->stride : 0;
    }
    std::vector<bool> changedChunks;
    if(sourceChanged)
    {
        // Keep small instances separate when the shader's eight boxes are full.
        std::vector<size_t> boxOrder(m_scene.bounds.size());
        std::iota(boxOrder.begin(), boxOrder.end(), size_t{0});
        std::sort(boxOrder.begin(), boxOrder.end(), [this](size_t a, size_t b)
        {
            return ThinWidth(m_scene.bounds[a]) < ThinWidth(m_scene.bounds[b]);
        });
        m_boundCount = 0;
        if(m_rayValid || !m_scene.triangles.empty())
        {
            for(const auto index : boxOrder)
            {
                const auto& box = m_scene.bounds[index];
                if(m_boundCount < m_bounds.size()) m_bounds[m_boundCount++] = box;
                else
                {
                    auto& merged = m_bounds.back();
                    for(uint32_t axis = 0; axis < 3; ++axis)
                    {
                        merged.min[axis] = std::min(merged.min[axis], box.min[axis]);
                        merged.max[axis] = std::max(merged.max[axis], box.max[axis]);
                    }
                }
            }
        }
    }

    if(m_rayOnly)
    {
        // Exact large scenes publish the same origin/bounds without allocating
        // chunk projections or rasterizing/advertising empty probe layers.
        if(m_populated || m_enabled[0] || m_enabled[1] || m_enabled[2]) ClearRaster();
        return;
    }
    if(sourceChanged)
    {
        changedChunks.assign(m_scene.chunks.size(), true);
        for(size_t i = 0; i < m_scene.chunks.size(); ++i)
        {
            const auto& chunk = m_scene.chunks[i];
            if(i < m_raster->previousChunks.size())
            {
                const auto& previous = m_raster->previousChunks[i];
                changedChunks[i] = previous.count != chunk.count || previous.revision != chunk.revision;
            }
        }
    }

    std::array<vsg::vec3, 3> centers{};
    std::array<bool, 3> enabled{};
    enabled[0] = enabled[1] = m_boundCount && !m_scene.chunks.empty();
    const auto relativeFocus = (focus - m_origin) / 1000.0;
    auto towardEye = -forward + radialUp * vsg::dot(forward, radialUp);
    if(vsg::length(towardEye) < 1.0e-6)
    {
        const vsg::dvec3 axis = std::abs(radialUp.z) < 0.9 ? vsg::dvec3(0.0, 0.0, 1.0) : vsg::dvec3(1.0, 0.0, 0.0);
        towardEye = vsg::cross(radialUp, axis);
    }
    towardEye = vsg::normalize(towardEye);
    centers[1] = vsg::vec3(relativeFocus + towardEye * (0.00018 * distance)
        + radialUp * (std::max(1.0, 0.025 * distance) / 1000.0));

    float bestAngularSize = 1.0f;
    float smallSize = 0.0f;
    for(const auto& box : m_scene.bounds)
    {
        const auto center = (box.min + box.max) * 0.5f;
        // The middle extent ignores a plane's zero thickness and a pole's
        // height. A 3 m wide, 70 m tall panel needs a nearby front view.
        const float size = ThinWidth(box);
        const float range = vsg::length(center);
        // A distant narrow instance earns its own nearby view. Large mirrors,
        // floors and walls must not displace it simply by their screen area.
        if(size < 0.0005f || size > 0.08f || range < std::max(0.08f, size * 5.0f)) continue;
        const float angularSize = size / range;
        if(angularSize >= bestAngularSize) continue;
        auto toSurface = vsg::vec3(relativeFocus) - center;
        if(vsg::length(toSurface) < size) toSurface = vsg::vec3(towardEye);
        centers[2] = center + vsg::normalize(toSurface) * std::max(0.006f, size * 3.0f);
        bestAngularSize = angularSize;
        smallSize = size;
        enabled[2] = enabled[0];
    }
    if(!enabled[2] && enabled[0] && (m_scene.bounds.size() > 1 || m_scene.chunks.size() > 8))
    {
        centers[2] = vsg::vec3(vsg::cross(towardEye, radialUp) * (0.00018 * distance));
        enabled[2] = true;
    }
    if(enabled[0] && !m_pixels) CreateAtlasPixels();
    for(uint32_t probe = 0; probe < 3; ++probe)
    {
        const float tolerance = probe == 2 && smallSize > 0.0f ? std::max(0.0005f, smallSize * 0.1f)
            : std::max(0.002f, static_cast<float>(distance * 0.00002));
        const bool centerMoved = moved || vsg::length(centers[probe] - m_centers[probe]) > tolerance;
        const bool force = centerMoved || enabled[probe] != m_enabled[probe];
        if(centerMoved) m_centers[probe] = centers[probe];
        m_enabled[probe] = enabled[probe];
        if(sourceChanged || force) Rasterize(probe, changedChunks, force);
    }
    if(sourceChanged) m_raster->previousChunks = m_scene.chunks;
    m_populated = m_valid[0] || m_valid[1] || m_valid[2];
    if(m_populated && !m_atlasPublished)
    {
        // Publish only an atlas that contains rasterized samples. A far view or
        // an exact-only scene keeps its static 1x1 texture and no pixel storage.
        m_texture = vsg::DescriptorImage::create(m_texture->imageInfoList.front()->sampler, m_pixels, 6);
        m_atlasPublished = true;
        qInfo() << "Scene reflection atlas:" << FaceSize * 3 << "x" << FaceSize * 6 << "RGBA32F";
    }
    if(m_populated && m_boundCount && !m_logged)
    {
        qInfo() << "Scene reflection probe:" << FaceSize << "x" << FaceSize << "x 6, triangles"
                << m_scene.triangles.size() << "bounds" << m_boundCount;
        m_logged = true;
    }
    const uint32_t count = static_cast<uint32_t>(m_valid[0]) + static_cast<uint32_t>(m_valid[1]) + static_cast<uint32_t>(m_valid[2]);
    if(count > 1 && !m_multiLogged)
    {
        qInfo() << "Scene reflection probes:" << count << "offsets km: near"
                << m_centers[1].x << m_centers[1].y << m_centers[1].z << "detail"
                << m_centers[2].x << m_centers[2].y << m_centers[2].z;
        m_multiLogged = true;
    }
}

void ReflectionProbe::WriteParameters(vsg::vec4Array& p, const vsg::dvec3& eye) const
{
    p[8].y = std::bit_cast<float>(static_cast<uint32_t>(m_rayInstanceCount));
    p[8].z = std::bit_cast<float>(static_cast<uint32_t>(m_rayGeometrySize));
    p[8].w = m_rayOnly ? 1.0f : 0.0f;
    for(uint32_t i = 9; i < 28; ++i) p[i] = vsg::vec4{};
    if(!m_rayValid && (!m_boundCount || !m_populated)) return;
    const auto offset = (m_origin - eye) / 1000.0;
    p[9].set(static_cast<float>(offset.x), static_cast<float>(offset.y), static_cast<float>(offset.z),
             static_cast<float>(m_boundCount));
    for(uint32_t i = 0; i < m_boundCount; ++i)
    {
        const auto lo = vsg::dvec3(m_bounds[i].min) + offset;
        const auto hi = vsg::dvec3(m_bounds[i].max) + offset;
        p[10 + 2 * i].set(static_cast<float>(lo.x), static_cast<float>(lo.y), static_cast<float>(lo.z), 1.0f);
        p[11 + 2 * i].set(static_cast<float>(hi.x), static_cast<float>(hi.y), static_cast<float>(hi.z), 1.0f);
    }
    for(uint32_t probe = 1; probe < 3; ++probe)
    {
        if(!m_valid[probe]) continue;
        const auto center = vsg::dvec3(m_centers[probe]) + offset;
        p[25 + probe].set(static_cast<float>(center.x), static_cast<float>(center.y), static_cast<float>(center.z), 1.0f);
    }
}

void ReflectionProbe::Rasterize(uint32_t probe, const std::vector<bool>& changedChunks, bool force)
{
    using Cache = RasterCache;
    auto& cached = m_raster->chunks[probe];
    m_raster->fineChunks.resize(m_scene.chunks.size());
    std::array<Cache::Region, 6> dirty;
    if(!m_enabled[probe])
    {
        if(cached.empty() && !m_valid[probe]) return;
        for(auto& region : dirty)
        {
            region.left = region.top = 0;
            region.right = region.bottom = FaceSize - 1;
        }
        cached.clear();
    }
    else
    {
        for(size_t i = 0; i < cached.size(); ++i)
            if(force || i >= m_scene.chunks.size() || changedChunks[i])
                for(uint32_t face = 0; face < 6; ++face) dirty[face].include(cached[i].faces[face]);
        const auto previousSize = cached.size();
        cached.resize(m_scene.chunks.size());
        for(size_t i = 0; i < cached.size(); ++i)
        {
            if(!force && i < previousSize && !changedChunks[i]) continue;
            for(uint32_t face = 0; face < 6; ++face)
            {
                cached[i].faces[face] = Cache::Project(m_scene.chunks[i].box, m_centers[probe], face);
                dirty[face].include(cached[i].faces[face]);
            }
        }
    }

    bool modified = false;
    for(uint32_t face = 0; face < 6; ++face)
    {
        auto& region = dirty[face];
        if(region.empty()) continue;
        modified = true;
        // Whole tiles can be reset exactly, so coverage summaries remain
        // conservative while untouched static tiles keep their prior samples.
        region.left = region.left / Cache::TileSize * Cache::TileSize;
        region.top = region.top / Cache::TileSize * Cache::TileSize;
        region.right = (region.right / Cache::TileSize + 1) * Cache::TileSize - 1;
        region.bottom = (region.bottom / Cache::TileSize + 1) * Cache::TileSize - 1;
        const uint32_t atlasX = face % 3 * FaceSize;
        const uint32_t atlasY = (probe * 2 + face / 3) * FaceSize;
        constexpr uint32_t atlasWidth = FaceSize * 3;
        auto* pixels = m_pixels->data();
        auto* faceTiles = m_raster->tiles[probe].data() + face * Cache::TilesPerFace;
        for(int y = region.top; y <= region.bottom; ++y)
        {
            auto* row = pixels + (atlasY + y) * atlasWidth + atlasX;
            std::fill(row + region.left, row + region.right + 1, vsg::vec4{});
        }
        for(int y = region.top / Cache::TileSize; y <= region.bottom / Cache::TileSize; ++y)
            for(int x = region.left / Cache::TileSize; x <= region.right / Cache::TileSize; ++x)
                m_raster->tiles[probe][face * Cache::TilesPerFace + y * Cache::TilesAcross + x] = Cache::Tile{};

        std::vector<size_t> visible;
        for(size_t i = 0; i < cached.size(); ++i)
            if(cached[i].faces[face].overlaps(region)) visible.push_back(i);
        std::sort(visible.begin(), visible.end(), [&cached, face](size_t a, size_t b)
        {
            return cached[a].faces[face].nearDistance < cached[b].faces[face].nearDistance;
        });
        const uint32_t axisU = face < 2 ? 2 : 0;
        const uint32_t axisV = face >= 2 && face < 4 ? 2 : 1;
        const uint32_t axisZ = face / 2;
        const float signU = face == 0 || face == 5 ? -1.0f : 1.0f;
        const float signV = face == 2 ? 1.0f : -1.0f;
        const float signZ = face % 2 ? -1.0f : 1.0f;
        const auto center = m_centers[probe];
        const auto toFace = [&](const vsg::vec3& p)
        {
            return vsg::vec3((p[axisU] - center[axisU]) * signU,
                (p[axisV] - center[axisV]) * signV, (p[axisZ] - center[axisZ]) * signZ);
        };
        const auto drawTriangle = [&](const vsg::vec3& v0, const vsg::vec3& v1, const vsg::vec3& v2,
                                      const vsg::vec3& color, const Cache::Region& clip)
        {
            const float inverseZ[] = {1.0f / v0.z, 1.0f / v1.z, 1.0f / v2.z};
            const vsg::vec2 screen[] = {
                {(v0.x * inverseZ[0] * 0.5f + 0.5f) * FaceSize, (v0.y * inverseZ[0] * 0.5f + 0.5f) * FaceSize},
                {(v1.x * inverseZ[1] * 0.5f + 0.5f) * FaceSize, (v1.y * inverseZ[1] * 0.5f + 0.5f) * FaceSize},
                {(v2.x * inverseZ[2] * 0.5f + 0.5f) * FaceSize, (v2.y * inverseZ[2] * 0.5f + 0.5f) * FaceSize}};
            int left, right, top, bottom;
            // Most distant dense-mesh triangles have no pixel centre in one
            // axis. Reject these before computing area or interpolation state.
            if(!PixelRange(std::min({screen[0].x, screen[1].x, screen[2].x}),
                    std::max({screen[0].x, screen[1].x, screen[2].x}), clip.left, clip.right, left, right)
                || !PixelRange(std::min({screen[0].y, screen[1].y, screen[2].y}),
                    std::max({screen[0].y, screen[1].y, screen[2].y}), clip.top, clip.bottom, top, bottom)) return;
            const float area = Edge(screen[0], screen[1], screen[2]);
            if(std::abs(area) < 1.0e-8f) return;
            const float inverseArea = 1.0f / area;
            const float stepA = (screen[1].y - screen[2].y) * inverseArea;
            const float stepB = (screen[2].y - screen[0].y) * inverseArea;
            for(int y = top; y <= bottom; ++y)
            {
                const vsg::vec2 sample(left + 0.5f, y + 0.5f);
                float a = Edge(screen[1], screen[2], sample) * inverseArea;
                float b = Edge(screen[2], screen[0], sample) * inverseArea;
                auto* row = pixels + (atlasY + y) * atlasWidth + atlasX;
                const auto* rays = m_rayLengths.data() + y * FaceSize;
                auto* tileRow = faceTiles + y / Cache::TileSize * Cache::TilesAcross;
                for(int x = left; x <= right; ++x, a += stepA, b += stepB)
                {
                    const float c = 1.0f - a - b;
                    if(a < 0.0f || b < 0.0f || c < 0.0f) continue;
                    const float inverseDepth = a * inverseZ[0] + b * inverseZ[1] + c * inverseZ[2];
                    auto& pixel = row[x];
                    // Compare in reciprocal depth before paying for a radial
                    // division. Only samples that replace the Z buffer need it.
                    if(pixel.w != 0.0f && pixel.w * inverseDepth <= rays[x]) continue;
                    const float radial = rays[x] / inverseDepth;
                    auto& tile = tileRow[x / Cache::TileSize];
                    if(pixel.w == 0.0f) --tile.empty;
                    tile.maxDistance = std::max(tile.maxDistance, radial);
                    pixel.set(color.x, color.y, color.z, radial);
                }
            }
        };
        for(const auto index : visible)
        {
            const auto& projection = cached[index].faces[face];
            Cache::Region overlap = region;
            overlap.left = std::max(overlap.left, projection.left);
            overlap.right = std::min(overlap.right, projection.right);
            overlap.top = std::max(overlap.top, projection.top);
            overlap.bottom = std::min(overlap.bottom, projection.bottom);
            if(m_raster->Covered(probe, face, overlap, projection.nearDistance)) continue;
            const auto& chunk = m_scene.chunks[index];
            const auto drawRange = [&](size_t first, size_t end, bool inside, const Cache::Region& clip)
            {
                for(size_t triangleIndex = first; triangleIndex < end; ++triangleIndex)
                {
                    const auto& triangle = m_scene.triangles[triangleIndex];
                    const auto a = toFace(triangle.a);
                    const auto b = toFace(triangle.b);
                    const auto c = toFace(triangle.c);
                    if(inside)
                    {
                        drawTriangle(a, b, c, triangle.color, clip);
                        continue;
                    }
                    const vsg::vec3 vertices[] = {a, b, c};
                    uint32_t commonCode = 31, combinedCode = 0;
                    for(uint32_t vertex = 0; vertex < 3; ++vertex)
                    {
                        uint32_t code = 0;
                        for(uint32_t plane = 0; plane < 5; ++plane)
                            if(ClipDistance(vertices[vertex], plane) < 0.0f) code |= 1u << plane;
                        commonCode &= code;
                        combinedCode |= code;
                    }
                    if(commonCode) continue;
                    if(!combinedCode)
                    {
                        drawTriangle(a, b, c, triangle.color, clip);
                        continue;
                    }
                    // The twelve-point storage is needed only by triangles
                    // actually crossing a cube-face edge or the near plane.
                    std::array<vsg::vec3, 12> polygon{a, b, c};
                    uint32_t count = 3;
                    for(uint32_t plane = 0; plane < 5 && count; ++plane)
                    {
                        if(!(combinedCode & (1u << plane))) continue;
                        std::array<vsg::vec3, 12> clipped;
                        uint32_t nextCount = 0;
                        auto previous = polygon[count - 1];
                        float previousDistance = ClipDistance(previous, plane);
                        for(uint32_t i = 0; i < count; ++i)
                        {
                            const auto current = polygon[i];
                            const float currentDistance = ClipDistance(current, plane);
                            if((previousDistance >= 0.0f) != (currentDistance >= 0.0f))
                                clipped[nextCount++] = previous + (current - previous) * (previousDistance / (previousDistance - currentDistance));
                            if(currentDistance >= 0.0f) clipped[nextCount++] = current;
                            previous = current;
                            previousDistance = currentDistance;
                        }
                        std::copy_n(clipped.begin(), nextCount, polygon.begin());
                        count = nextCount;
                    }
                    for(uint32_t i = 1; i + 1 < count; ++i)
                        drawTriangle(polygon[0], polygon[i], polygon[i + 1], triangle.color, clip);
                }
            };
            if(m_scene.triangles.size() < 8192 || chunk.count < Cache::FineFaces * 4)
            {
                drawRange(chunk.first, chunk.first + chunk.count, projection.inside, overlap);
                continue;
            }
            auto& fine = m_raster->fineChunks[index];
            if(fine.count != chunk.count || fine.revision != chunk.revision)
            {
                fine.count = chunk.count;
                fine.revision = chunk.revision;
                fine.boxes.clear();
                for(size_t first = chunk.first; first < chunk.first + chunk.count; first += Cache::FineFaces)
                {
                    ProbeBounds box{m_scene.triangles[first].a, m_scene.triangles[first].a};
                    const size_t end = std::min(first + Cache::FineFaces, chunk.first + chunk.count);
                    for(size_t triangleIndex = first; triangleIndex < end; ++triangleIndex)
                    {
                        const auto& triangle = m_scene.triangles[triangleIndex];
                        for(uint32_t axis = 0; axis < 3; ++axis)
                        {
                            box.min[axis] = std::min({box.min[axis], triangle.a[axis], triangle.b[axis], triangle.c[axis]});
                            box.max[axis] = std::max({box.max[axis], triangle.a[axis], triangle.b[axis], triangle.c[axis]});
                        }
                    }
                    fine.boxes.push_back(box);
                }
            }
            for(size_t group = 0; group < fine.boxes.size(); ++group)
            {
                auto projected = Cache::Project(fine.boxes[group], center, face);
                if(!projected.overlaps(overlap)) continue;
                projected.left = std::max(projected.left, overlap.left);
                projected.right = std::min(projected.right, overlap.right);
                projected.top = std::max(projected.top, overlap.top);
                projected.bottom = std::min(projected.bottom, overlap.bottom);
                if(m_raster->Covered(probe, face, projected, projected.nearDistance)) continue;
                const size_t first = chunk.first + group * Cache::FineFaces;
                drawRange(first, std::min(first + Cache::FineFaces, chunk.first + chunk.count), projected.inside, projected);
            }
        }
    }
    m_valid[probe] = false;
    for(const auto& tile : m_raster->tiles[probe])
        if(tile.empty < Cache::TileSize * Cache::TileSize) { m_valid[probe] = true; break; }
    if(modified) m_pixels->dirty();
}

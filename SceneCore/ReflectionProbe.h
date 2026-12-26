#ifndef VMAP_REFLECTIONPROBE_H
#define VMAP_REFLECTIONPROBE_H

#include "ProbeScene.h"
#include <vsg/all.h>
#include <array>

class MapRenderer;
class GpuFrames;

// Render-thread CPU depth/radiance atlas, shared by successive HDR targets.
class ReflectionProbe
{
public:
    ReflectionProbe();
    ~ReflectionProbe();
    void Setup(vsg::ref_ptr<vsg::Device> device);
    void Update(const MapRenderer& renderer, const vsg::dvec3& eye, const vsg::dvec3& forward,
                vsg::BindDescriptorSet& binding, GpuFrames* frames);
    void Reset();
    vsg::ref_ptr<vsg::DescriptorImage> texture() const { return m_texture; }
    vsg::ref_ptr<vsg::DescriptorBuffer> geometryBuffer(uint32_t page = 0) const { return m_rayGeometryBuffer[page]; }
    vsg::ref_ptr<vsg::DescriptorBuffer> instanceBuffer(uint32_t page = 0) const { return m_rayInstanceBuffer[page]; }
    void WriteParameters(vsg::vec4Array& parameters, const vsg::dvec3& eye) const;

private:
    void CreateAtlasPixels();
    void ClearRaster();
    void UpdateRayGeometry(GpuFrames* frames);
    void LogRayUploads() const;
    bool EnsureRayCapacity(size_t geometry, size_t instances, vsg::DescriptorSet& descriptorSet, GpuFrames* frames);
    void Rasterize(uint32_t probe, const std::vector<bool>& changedChunks, bool force);
    static constexpr uint32_t FaceSize = 144;
    struct RasterCache;
    std::unique_ptr<RasterCache> m_raster;
    struct RayStorage;
    std::unique_ptr<RayStorage> m_rayStorage;
    ProbeScene m_scene;
    vsg::ref_ptr<vsg::vec4Array2D> m_pixels;
    vsg::ref_ptr<vsg::DescriptorImage> m_texture;
    std::array<vsg::ref_ptr<vsg::DescriptorBuffer>, 2> m_rayGeometryBuffer;
    std::array<vsg::ref_ptr<vsg::DescriptorBuffer>, 2> m_rayInstanceBuffer;
    vsg::dvec3 m_origin;
    std::array<vsg::vec3, 3> m_centers;
    std::array<bool, 3> m_enabled{};
    std::array<bool, 3> m_valid{};
    std::array<ProbeBounds, 8> m_bounds;
    std::vector<float> m_rayLengths;
    uint32_t m_boundCount{0};
    size_t m_rayGeometrySize{0};
    size_t m_rayInstanceCount{0};
    uint64_t m_rayRevision{0};
    uint64_t m_geometryUploads{0};
    uint64_t m_instanceUploads{0};
    bool m_rayValid{false};
    bool m_rayOnly{false};
    bool m_positioned{false};
    bool m_populated{false};
    bool m_logged{false};
    bool m_multiLogged{false};
    bool m_atlasPublished{false};
};

#endif

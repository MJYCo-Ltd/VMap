#ifndef VMAP_PROBESCENEINTERNAL_H
#define VMAP_PROBESCENEINTERNAL_H

#include "ProbeScene.h"
#include <vsg/all.h>
#include <array>
#include <cstring>
#include <unordered_map>

namespace VMapProbeScene
{
inline void Hash(uint64_t& value, const void* bytes, size_t count)
{
    const auto* data = static_cast<const uint8_t*>(bytes);
    for(size_t i = 0; i < count; ++i) { value ^= data[i]; value *= 1099511628211ull; }
}
template<class T> void Hash(uint64_t& value, const T& data) { Hash(value,&data,sizeof(data)); }
inline void HashData(uint64_t& value, const vsg::Data* data)
{
    Hash(value,data);
    if(data) { vsg::ModifiedCount count; data->getModifiedCount(count); Hash(value,count.count); }
}

struct Attribute
{
    vsg::ref_ptr<vsg::Data> data;
    vsg::ArrayState::AttributeDetails details;
    uint32_t instance{};
    vsg::vec4 Read(uint32_t vertex, vsg::vec4 fallback) const
    {
        if(!data) return fallback;
        const uint32_t element = details.inputRate == VK_VERTEX_INPUT_RATE_INSTANCE ? instance : vertex;
        const size_t offset = static_cast<size_t>(element)*details.stride+details.offset;
        size_t bytes = 0;
        switch(details.format)
        {
        case VK_FORMAT_R32G32_SFLOAT: bytes=8; break;
        case VK_FORMAT_R32G32B32_SFLOAT: bytes=12; break;
        case VK_FORMAT_R32G32B32A32_SFLOAT: bytes=16; break;
        case VK_FORMAT_R8G8B8A8_UNORM: bytes=4; break;
        default: return fallback;
        }
        if(offset+bytes > data->dataSize()) return fallback;
        const auto* source = static_cast<const uint8_t*>(data->dataPointer())+offset;
        if(details.format == VK_FORMAT_R8G8B8A8_UNORM)
            return vsg::vec4(source[0],source[1],source[2],source[3])*(1.0f/255.0f);
        std::memcpy(&fallback,source,bytes);
        return fallback;
    }
};

struct Material
{
    vsg::PbrMaterial pbr;
    std::array<vsg::ref_ptr<vsg::ImageInfo>,7> images;
    bool opaque{false}, specGloss{false}, known{false};
};

struct Draw
{
    const vsg::Node* instance{};
    uint64_t identity{}, arraysRevision{};
    vsg::ref_ptr<const vsg::vec3Array> vertices;
    vsg::ref_ptr<vsg::Data> positionSource;
    vsg::ref_ptr<const vsg::Data> indices;
    Attribute uv, colors;
    Material material;
    vsg::dmat4 matrix;
    uint32_t first{}, count{};
    int32_t vertexOffset{};
    VkPrimitiveTopology topology{};
};

struct GeneratedVertices { vsg::ref_ptr<const vsg::vec3Array> vertices; uint64_t epoch{}; };
using VertexCache=std::unordered_map<uint64_t,GeneratedVertices>;

struct Surface
{
    vsg::vec3 diffuse, specular, emission;
    float rough{}, ao{};
    bool visible{false};
};

struct Face
{
    std::array<uint32_t,3> indices{}, positions{};
    vsg::dvec3 normal;
    uint32_t order{};
};
struct MeshChunk
{
    vsg::dbox box;
    size_t first{},count{};
    std::vector<uint32_t> vertices;
};
struct RayNode
{
    vsg::box box;
    size_t offset{},escape{},first{},count{};
};
struct RayMaterial { std::array<uint32_t,9> words; };
struct RayBvh
{
    bool built{false},valid{false};
    size_t vec4Count{},limit{};
    std::vector<size_t> faces;
    std::vector<uint32_t> faceMaterials;
    std::vector<RayMaterial> materials;
    std::vector<RayNode> nodes;
};
struct MaterialChunks
{
    uint64_t epoch{};
    std::vector<std::vector<Surface>> values;
    RayBvh ray;
};
struct Mesh
{
    Draw source; // Strong references to the actual vertex/index/attribute storage.
    vsg::dbox box;
    vsg::dvec3 center;
    std::vector<vsg::dvec3> vertices;
    std::vector<Face> faces;
    std::vector<MeshChunk> chunks;
    std::unordered_map<uint64_t,MaterialChunks> materials;
    uint64_t epoch{};
};

struct ActiveDraw
{
    const Draw* draw;
    Mesh* mesh;
    MaterialChunks* material;
    uint64_t geometryKey,materialKey,pairKey;
    vsg::dbox worldBox;
    vsg::dvec3 anchor;
};
struct RayRoot
{
    size_t first{},escape{},triangles{};
    std::vector<uint32_t> materials;
};
struct RayPacking
{
    uint64_t key{};
    size_t limit{};
    bool initialized{false},valid{false};
    std::unordered_map<uint64_t,RayRoot> roots;
};


std::vector<Draw> CollectDraws(VertexCache& vertices, uint64_t epoch,
                               const std::vector<const vsg::Node*>& excluded, const vsg::Node* root);
const std::vector<Surface>& ChunkSurfaces(const Mesh& mesh, const Draw& draw, MaterialChunks& material, size_t chunkIndex);
ProbeBounds RelativeBounds(const vsg::dbox& box, const vsg::dvec3& origin);
bool UpdateRayLighting(std::vector<vsg::vec4>& instances, const vsg::vec3& sun,
                       const vsg::vec3& direct, const vsg::vec3& ambient);
void UpdateRays(ProbeScene& scene, RayPacking& packing, const std::vector<ActiveDraw>& draws,
                const vsg::dvec3& origin, const vsg::vec3& sun, const vsg::vec3& direct,
                const vsg::vec3& ambient, size_t maxRayVec4);
}

#endif

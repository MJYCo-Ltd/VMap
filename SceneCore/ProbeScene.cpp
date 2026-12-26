#include "ProbeScene.h"
#include "SceneConstants.h"
#include "ProbeSceneInternal.h"
#include "MapRenderer.h"
#include <vsg/all.h>
#include <QDebug>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <unordered_map>
#include <unordered_set>

namespace VMapProbeScene
{
constexpr size_t chunkFaces = 192;

// Sample the already-loaded CPU image, never reopen or decode an asset. Vulkan
// image coordinates are used directly, matching the loader's adjusted UVs.
vsg::vec4 Sample(const vsg::ImageInfo* info, vsg::vec2 uv)
{
    if(!info || !info->imageView || !info->imageView->image || !info->imageView->image->data) return vsg::vec4(1.0f,1.0f,1.0f,1.0f);
    const auto& data = *info->imageView->image->data;
    const auto width = data.width(), height = data.height();
    const auto format = info->imageView->image->format;
    uint32_t channels = 0;
    bool srgb = false, bgra = false;
    switch(format)
    {
    case VK_FORMAT_R8_UNORM: channels=1; break;
    case VK_FORMAT_R8G8_UNORM: channels=2; break;
    case VK_FORMAT_R8G8B8_SRGB: srgb=true; [[fallthrough]];
    case VK_FORMAT_R8G8B8_UNORM: channels=3; break;
    case VK_FORMAT_B8G8R8A8_SRGB: srgb=true; [[fallthrough]];
    case VK_FORMAT_B8G8R8A8_UNORM: channels=4; bgra=true; break;
    case VK_FORMAT_R8G8B8A8_SRGB: srgb=true; [[fallthrough]];
    case VK_FORMAT_R8G8B8A8_UNORM: channels=4; break;
    default: return vsg::vec4(1.0f,1.0f,1.0f,1.0f);
    }
    if(!width || !height || !data.dataPointer()) return vsg::vec4(1.0f,1.0f,1.0f,1.0f);
    const auto address = [](float coordinate, VkSamplerAddressMode mode) {
        if(mode == VK_SAMPLER_ADDRESS_MODE_REPEAT) return coordinate-std::floor(coordinate);
        if(mode == VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT)
        {
            coordinate = coordinate-2.0f*std::floor(coordinate*0.5f);
            return coordinate > 1.0f ? 2.0f-coordinate : coordinate;
        }
        return std::clamp(coordinate,0.0f,1.0f);
    };
    uv.x = address(uv.x,info->sampler ? info->sampler->addressModeU : VK_SAMPLER_ADDRESS_MODE_REPEAT);
    uv.y = address(uv.y,info->sampler ? info->sampler->addressModeV : VK_SAMPLER_ADDRESS_MODE_REPEAT);
    const uint32_t x = std::min(width-1,static_cast<uint32_t>(uv.x*width));
    const uint32_t y = std::min(height-1,static_cast<uint32_t>(uv.y*height));
    const size_t offset = (static_cast<size_t>(y)*width+x)*data.stride();
    if(offset+channels > data.dataSize()) return vsg::vec4(1.0f,1.0f,1.0f,1.0f);
    const auto* pixel = static_cast<const uint8_t*>(data.dataPointer())+offset;
    vsg::vec4 result(1.0f,1.0f,1.0f,1.0f);
    for(uint32_t i=0;i<channels;++i) result[i]=pixel[i]*(1.0f/255.0f);
    if(bgra) std::swap(result.r,result.b);
    if(srgb) for(int i=0;i<3;++i) result[i]=result[i]<=0.04045f ? result[i]/12.92f : std::pow((result[i]+0.055f)/1.055f,2.4f);
    return result;
}

Surface ReadSurface(const Draw& draw, const std::array<uint32_t,3>& indices)
{
    vsg::vec2 uv;
    vsg::vec4 vertex(0.0f,0.0f,0.0f,0.0f);
    for(auto index : indices)
    {
        const auto st=draw.uv.Read(index,vsg::vec4(0.0f,0.0f,0.0f,0.0f));
        uv+=vsg::vec2(st.x,st.y)*(1.0f/3.0f);
        vertex+=draw.colors.Read(index,vsg::vec4(1.0f,1.0f,1.0f,1.0f))*(1.0f/3.0f);
    }
    const auto& material=draw.material;
    const auto& pbr=material.pbr;
    auto base=Sample(material.images[0],uv);
    const auto factor=material.specGloss?pbr.diffuseFactor:pbr.baseColorFactor;
    base=vsg::vec4(base.r*factor.r*vertex.r,base.g*factor.g*vertex.g,base.b*factor.b*vertex.b,base.a*factor.a*vertex.a);
    // Alpha-blended pipelines were rejected earlier. Do not turn cut-out texels
    // or translucent material fragments into solid probe occluders.
    if(base.a<1.0f-1e-6f) return {};
    const auto emission=Sample(material.images[4],uv);
    const auto mr=Sample(material.images[6],uv);
    const float metal=material.specGloss?0.0f:std::clamp(pbr.metallicFactor*mr.b,0.0f,1.0f);
    const auto specular=Sample(material.images[5],uv);
    const float rough=std::clamp(material.specGloss?1.0f-pbr.specularFactor.a*specular.a:pbr.roughnessFactor*mr.g,0.0f,1.0f);
    const float ao=std::clamp(Sample(material.images[3],uv).r,0.0f,1.0f);
    Surface result;
    result.rough=rough; result.ao=ao; result.visible=true;
    for(int i=0;i<3;++i)
    {
        const float f0=std::clamp(material.specGloss?pbr.specularFactor[i]*specular[i]:0.04f*(1.0f-metal)+base[i]*metal,0.0f,1.0f);
        result.diffuse[i]=base[i]*(1.0f-metal)*(1.0f-f0);
        result.specular[i]=f0;
        result.emission[i]=emission[i]*pbr.emissiveFactor[i]*pbr.emissiveFactor.a;
    }
    return result;
}

vsg::vec3 Radiance(const Surface& surface,const vsg::dvec3& normal,const vsg::vec3& sun,
                    const vsg::vec3& direct,const vsg::vec3& ambient)
{
    const float nl=std::max(0.0f,static_cast<float>(vsg::dot(normal,vsg::dvec3(sun))));
    vsg::vec3 result;
    for(int i=0;i<3;++i)
        result[i]=surface.diffuse[i]*(direct[i]*(nl/static_cast<float>(VMapConstants::Pi))+ambient[i]*surface.ao)+
            surface.specular[i]*ambient[i]*surface.ao*(1.0f-0.4f*surface.rough)+surface.emission[i];
    return result;
}

uint64_t GeometryKey(const Draw& draw)
{
    uint64_t key=draw.arraysRevision;
    HashData(key,draw.positionSource?draw.positionSource.get():draw.vertices.get());
    HashData(key,draw.indices); Hash(key,draw.first); Hash(key,draw.count);
    Hash(key,draw.vertexOffset); Hash(key,draw.topology);
    return key;
}

uint64_t MaterialKey(const Draw& draw)
{
    uint64_t key=1469598103934665603ull;
    Hash(key,draw.material.pbr); Hash(key,draw.material.specGloss);
    for(const auto* attribute : {&draw.uv,&draw.colors})
    {
        HashData(key,attribute->data);
        Hash(key,attribute->details.binding); Hash(key,attribute->details.format);
        Hash(key,attribute->details.stride); Hash(key,attribute->details.offset); Hash(key,attribute->details.inputRate);
        if(attribute->details.inputRate==VK_VERTEX_INPUT_RATE_INSTANCE) Hash(key,attribute->instance);
    }
    for(const auto& image : draw.material.images)
    {
        Hash(key,image.get());
        if(image && image->imageView && image->imageView->image)
        {
            HashData(key,image->imageView->image->data);
            Hash(key,image->imageView->image->format);
        }
        if(image && image->sampler)
        { Hash(key,image->sampler->addressModeU); Hash(key,image->sampler->addressModeV); }
    }
    return key;
}

uint32_t MortonPart(uint32_t value)
{
    value&=0x000003ff;
    value=(value|(value<<16))&0x030000ff;
    value=(value|(value<<8))&0x0300f00f;
    value=(value|(value<<4))&0x030c30c3;
    return (value|(value<<2))&0x09249249;
}

void BuildMesh(Mesh& mesh,const Draw& draw)
{
    mesh.source=draw;
    mesh.source.material.images={}; // Surface caches own derived samples, not stale textures.
    const size_t count=draw.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST?draw.count/3:draw.count-2;
    mesh.faces.reserve(count);
    const auto readIndex=[&](uint32_t element)->int64_t {
        const size_t index=static_cast<size_t>(draw.first)+element;
        if(!draw.indices) return static_cast<int64_t>(index);
        if(index>=draw.indices->valueCount()) return -1;
        uint32_t value=0;
        const auto bytes=draw.indices->valueSize();
        if(bytes!=1 && bytes!=2 && bytes!=4) return -1;
        std::memcpy(&value,draw.indices->dataPointer(index),bytes);
        return static_cast<int64_t>(value)+draw.vertexOffset;
    };
    for(uint32_t primitive=0;primitive<count;++primitive)
    {
        std::array<uint32_t,3> elements;
        if(draw.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST) elements={primitive*3,primitive*3+1,primitive*3+2};
        else if(draw.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN) elements={0,primitive+1,primitive+2};
        else elements={primitive,primitive+1,primitive+2};
        if(draw.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP && (primitive&1u)) std::swap(elements[0],elements[1]);
        Face face;
        bool valid=true;
        for(int i=0;i<3;++i)
        {
            const auto index=readIndex(elements[i]);
            if(index<0 || static_cast<uint64_t>(index)>=draw.vertices->size()) { valid=false; break; }
            face.indices[i]=static_cast<uint32_t>(index);
        }
        if(!valid) continue;
        for(auto index : face.indices) mesh.box.add(vsg::dvec3((*draw.vertices)[index]));
        mesh.faces.push_back(face);
    }
    if(mesh.faces.size()>chunkFaces)
    {
        const auto extent=mesh.box.max-mesh.box.min;
        for(auto& face : mesh.faces)
        {
            vsg::dvec3 center;
            for(auto index : face.indices) center+=vsg::dvec3((*draw.vertices)[index])*(1.0/3.0);
            uint32_t cell[3];
            for(int axis=0;axis<3;++axis)
                cell[axis]=extent[axis]>0.0?static_cast<uint32_t>(std::clamp((center[axis]-mesh.box.min[axis])/extent[axis],0.0,1.0)*1023.0):0;
            face.order=MortonPart(cell[0])|(MortonPart(cell[1])<<1)|(MortonPart(cell[2])<<2);
        }
        std::sort(mesh.faces.begin(),mesh.faces.end(),[](const Face& a,const Face& b) {
            return a.order!=b.order?a.order<b.order:a.indices<b.indices;
        });
    }
    if(mesh.faces.empty()) return;
    mesh.center=(mesh.box.min+mesh.box.max)*0.5;
    std::unordered_map<uint32_t,uint32_t> positions;
    for(auto& face : mesh.faces)
    {
        for(int j=0;j<3;++j)
        {
            const auto index=face.indices[j];
            auto found=positions.find(index);
            if(found==positions.end())
            {
                const auto compact=static_cast<uint32_t>(mesh.vertices.size());
                found=positions.emplace(index,compact).first;
                mesh.vertices.push_back(vsg::dvec3((*draw.vertices)[index])-mesh.center);
            }
            face.positions[j]=found->second;
        }
        face.normal=vsg::cross(mesh.vertices[face.positions[1]]-mesh.vertices[face.positions[0]],
                               mesh.vertices[face.positions[2]]-mesh.vertices[face.positions[0]]);
    }
    for(size_t first=0;first<mesh.faces.size();first+=chunkFaces)
    {
        MeshChunk chunk;
        chunk.first=first; chunk.count=std::min(chunkFaces,mesh.faces.size()-first);
        for(size_t i=first;i<first+chunk.count;++i)
        {
            for(auto index : mesh.faces[i].indices) chunk.box.add(vsg::dvec3((*draw.vertices)[index]));
            for(auto index : mesh.faces[i].positions) chunk.vertices.push_back(index);
        }
        std::sort(chunk.vertices.begin(),chunk.vertices.end());
        chunk.vertices.erase(std::unique(chunk.vertices.begin(),chunk.vertices.end()),chunk.vertices.end());
        mesh.chunks.push_back(std::move(chunk));
    }
}

const std::vector<Surface>& ChunkSurfaces(const Mesh& mesh,const Draw& draw,MaterialChunks& material,size_t chunkIndex)
{
    if(material.values.empty()) material.values.resize(mesh.chunks.size());
    auto& surfaces=material.values[chunkIndex];
    if(surfaces.empty())
    {
        const auto& chunk=mesh.chunks[chunkIndex];
        surfaces.reserve(chunk.count);
        for(size_t i=chunk.first;i<chunk.first+chunk.count;++i) surfaces.push_back(ReadSurface(draw,mesh.faces[i].indices));
    }
    return surfaces;
}

vsg::dbox TransformBox(const vsg::dbox& box,const vsg::dmat4& matrix)
{
    vsg::dbox result;
    for(int corner=0;corner<8;++corner)
        result.add(matrix*vsg::dvec3(corner&1?box.max.x:box.min.x,corner&2?box.max.y:box.min.y,corner&4?box.max.z:box.min.z));
    return result;
}

bool Overlap(const vsg::dbox& a,const vsg::dbox& b)
{
    for(int axis=0;axis<3;++axis) if(a.max[axis]<b.min[axis] || a.min[axis]>b.max[axis]) return false;
    return true;
}

ProbeBounds RelativeBounds(const vsg::dbox& box,const vsg::dvec3& origin)
{
    ProbeBounds result{vsg::vec3((box.min-origin)*0.001),vsg::vec3((box.max-origin)*0.001)};
    // Full-instance boxes also serve SSR. Inflate for float conversion, never
    // restrict an original screen-space hit to the retained probe triangles.
    for(int axis=0;axis<3;++axis)
    {
        const float magnitude=std::max(std::abs(result.min[axis]),std::abs(result.max[axis]));
        const float margin=std::max(0.00001f,2.0f*std::numeric_limits<float>::epsilon()*magnitude);
        result.min[axis]-=margin; result.max[axis]+=margin;
    }
    return result;
}

struct LitFace { std::array<uint32_t,3> positions; vsg::vec3 color; };
struct RenderedChunk
{
    uint64_t key{},epoch{},boxVersion{};
    vsg::box box;
    std::vector<LitFace> faces;
};
struct Instance
{
    uint64_t transformKey{},epoch{},positionKey{},outputKey{},positionVersion{},outputVersion{};
    vsg::dvec3 anchor;
    std::array<vsg::dvec3,3> linear,cofactor;
    std::vector<vsg::dvec3> relativeVertices,normals;
    std::vector<vsg::vec3> vertices;
    std::vector<uint64_t> vertexVersions,outputVersions,normalVersions;
    std::vector<uint8_t> normalValid;
    std::vector<vsg::dbox> boxes;
    std::unordered_map<size_t,RenderedChunk> chunks;
};
}

using namespace VMapProbeScene;

struct ProbeScene::Impl
{
    uint64_t signature{}, epoch{}, scanEpoch{};
    bool initialized{false}, largeLogged{false};
    std::unordered_map<uint64_t,Mesh> meshes;
    std::unordered_map<uint64_t,Instance> instances;
    VertexCache generatedVertices;
    RayPacking rays;
};

ProbeScene::ProbeScene() : m_impl(std::make_unique<Impl>()) {}
ProbeScene::~ProbeScene() = default;
void ProbeScene::Reset()
{
    triangles.clear(); bounds.clear(); chunks.clear();
    if(!rayGeometry.empty() || !rayInstances.empty()) ++rayRevision;
    rayGeometry.clear(); rayInstances.clear(); rayTriangles=0; rayOnly=false;
    m_impl->initialized=false; m_impl->largeLogged=false;
    m_impl->meshes.clear(); m_impl->instances.clear();
    m_impl->generatedVertices.clear();
    m_impl->rays=RayPacking{};
}

bool ProbeScene::Update(const MapRenderer& renderer,const vsg::dvec3& origin,size_t maxRayVec4,
                        const std::function<bool(size_t,size_t)>& ensureRayCapacity)
{
    // Device ranges are expressed in vec4. The ABI stores escape indices as
    // uint32 bits; also respect the host containers' representable lengths.
    maxRayVec4=std::min({maxRayVec4,static_cast<size_t>(std::numeric_limits<uint32_t>::max()),
        rayGeometry.max_size(),rayInstances.max_size()});
    const auto scanEpoch=++m_impl->scanEpoch;
    std::vector<const vsg::Node*> excluded{
        renderer.m_skyRoot.get(), renderer.m_hudRoot.get(), renderer.m_onTopRoot.get(), renderer.m_flatRoot.get()};
    if(renderer.m_defaultEarthContent && renderer.m_worldGroup) excluded.push_back(renderer.m_worldGroup);
    const auto draws=CollectDraws(m_impl->generatedVertices,scanEpoch,excluded,renderer.m_sceneRoot);
    for(auto it=m_impl->generatedVertices.begin();it!=m_impl->generatedVertices.end();)
        if(it->second.epoch!=scanEpoch) it=m_impl->generatedVertices.erase(it); else ++it;
    const auto sun=vsg::vec3(renderer.sunDirection());
    const auto direct=renderer.m_sunLight ? renderer.m_sunLight->color*renderer.m_sunLight->intensity : vsg::vec3(0.0f,0.0f,0.0f);
    const auto ambient=renderer.m_ambient ? renderer.m_ambient->color*renderer.m_ambient->intensity : vsg::vec3(0.0f,0.0f,0.0f);
    const bool rayLightingChanged=UpdateRayLighting(rayInstances,sun,direct,ambient);
    uint64_t lightKey=1469598103934665603ull;
    for(float value : {sun.x,sun.y,sun.z,direct.r,direct.g,direct.b,ambient.r,ambient.g,ambient.b})
    { const auto quantized=static_cast<int32_t>(std::lround(value*1000.0f)); Hash(lightKey,quantized); }

    // The existing reflection ray reaches 2.5 km from its receiver. Include
    // both the probe and the real camera with generous additional reach. Only
    // spatially remote chunks are rejected; this is never a camera-frustum test.
    vsg::dbox region;
    region.add(origin);
    if(renderer.m_camera && renderer.m_camera->viewMatrix)
    {
        const auto inverse=vsg::inverse(renderer.m_camera->viewMatrix->transform());
        const vsg::dvec3 eye(inverse[3][0],inverse[3][1],inverse[3][2]);
        if(std::isfinite(eye.x) && std::isfinite(eye.y) && std::isfinite(eye.z)) region.add(eye);
    }
    for(int axis=0;axis<3;++axis)
    {
        region.min[axis]=std::floor((region.min[axis]-5000.0)/1000.0)*1000.0;
        region.max[axis]=std::ceil((region.max[axis]+5000.0)/1000.0)*1000.0;
    }
    uint64_t signature=lightKey;
    Hash(signature,origin); Hash(signature,region.min); Hash(signature,region.max); Hash(signature,maxRayVec4);
    std::vector<std::pair<uint64_t,uint64_t>> keys;
    keys.reserve(draws.size());
    size_t inputTriangles=0;
    for(const auto& draw : draws)
    {
        const auto geometry=GeometryKey(draw), material=MaterialKey(draw);
        keys.emplace_back(geometry,material);
        Hash(signature,draw.identity); Hash(signature,geometry); Hash(signature,material); Hash(signature,draw.matrix);
        const size_t count=draw.topology==VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST?draw.count/3:draw.count-2;
        inputTriangles+=std::min(count,std::numeric_limits<size_t>::max()-inputTriangles);
    }
    if(m_impl->initialized && m_impl->signature==signature) return rayLightingChanged;
    m_impl->signature=signature; m_impl->initialized=true;
    const auto epoch=++m_impl->epoch;
    triangles.clear(); bounds.clear(); chunks.clear();
    std::unordered_map<const vsg::Node*,vsg::dbox> instanceBounds;
    size_t spatialChunks=0;
    std::vector<ActiveDraw> activeDraws;
    activeDraws.reserve(draws.size());
    for(size_t drawIndex=0;drawIndex<draws.size();++drawIndex)
    {
        const auto& draw=draws[drawIndex];
        const auto geometryKey=keys[drawIndex].first, materialKey=keys[drawIndex].second;
        auto& mesh=m_impl->meshes[geometryKey];
        if(!mesh.source.vertices) BuildMesh(mesh,draw);
        mesh.epoch=epoch;
        if(mesh.faces.empty()) continue;
        spatialChunks+=mesh.chunks.size();
        auto& material=mesh.materials[materialKey];
        material.epoch=epoch;
        uint64_t pairKey=geometryKey;
        Hash(pairKey,materialKey);
        ActiveDraw active{&draw,&mesh,&material,geometryKey,materialKey,pairKey,
            TransformBox(mesh.box,draw.matrix),draw.matrix*mesh.center};
        // Full source bounds remain authoritative for SSR, including remote
        // geometry and the ray-only path which publishes no CPU triangles.
        auto& full=instanceBounds[draw.instance];
        full.add(active.worldBox.min); full.add(active.worldBox.max);
        activeDraws.push_back(active);
    }
    UpdateRays(*this,m_impl->rays,activeDraws,origin,sun,direct,ambient,maxRayVec4);
    if(!rayInstances.empty() && !ensureRayCapacity(rayGeometry.size(),rayInstances.size()))
    { rayInstances.clear(); rayTriangles=0; rayOnly=false; }
    for(const auto& active : activeDraws)
    {
        if(rayOnly) break;
        const auto& draw=*active.draw;
        auto& mesh=*active.mesh;
        auto& material=*active.material;
        const auto geometryKey=active.geometryKey,materialKey=active.materialKey;
        auto& instance=m_impl->instances[draw.identity];
        instance.epoch=epoch;
        uint64_t transformKey=geometryKey;
        Hash(transformKey,draw.matrix);
        if(instance.transformKey!=transformKey || instance.boxes.size()!=mesh.chunks.size())
        {
            instance.transformKey=transformKey;
            instance.anchor=active.anchor;
            instance.boxes.clear(); instance.boxes.reserve(mesh.chunks.size());
            for(const auto& chunk : mesh.chunks) instance.boxes.push_back(TransformBox(chunk.box,draw.matrix));
        }
        const bool affine=draw.matrix[0][3]==0.0 && draw.matrix[1][3]==0.0 &&
            draw.matrix[2][3]==0.0 && draw.matrix[3][3]==1.0;
        uint64_t positionKey=geometryKey;
        Hash(positionKey,affine);
        if(affine)
            for(int column=0;column<3;++column)
                for(int row=0;row<3;++row) Hash(positionKey,draw.matrix[column][row]);
        else Hash(positionKey,draw.matrix);
        if(instance.positionKey!=positionKey || instance.relativeVertices.size()!=mesh.vertices.size())
        {
            instance.positionKey=positionKey; ++instance.positionVersion;
            for(int column=0;column<3;++column)
                instance.linear[column]=vsg::dvec3(draw.matrix[column][0],draw.matrix[column][1],draw.matrix[column][2]);
            instance.cofactor={vsg::cross(instance.linear[1],instance.linear[2]),
                vsg::cross(instance.linear[2],instance.linear[0]),vsg::cross(instance.linear[0],instance.linear[1])};
            instance.relativeVertices.resize(mesh.vertices.size()); instance.vertices.resize(mesh.vertices.size());
            instance.vertexVersions.resize(mesh.vertices.size()); instance.outputVersions.resize(mesh.vertices.size());
            instance.normals.resize(mesh.faces.size()); instance.normalVersions.resize(mesh.faces.size());
            instance.normalValid.resize(mesh.faces.size());
        }
        uint64_t outputKey=transformKey;
        Hash(outputKey,origin);
        if(instance.outputKey!=outputKey || instance.outputVersion==0) { instance.outputKey=outputKey; ++instance.outputVersion; }
        const auto offset=instance.anchor-origin;
        uint64_t renderedKey=positionKey;
        Hash(renderedKey,materialKey); Hash(renderedKey,lightKey);
        for(size_t chunkIndex=0;chunkIndex<mesh.chunks.size();++chunkIndex)
        {
            if(!Overlap(instance.boxes[chunkIndex],region)) continue;
            const auto& source=mesh.chunks[chunkIndex];
            auto& rendered=instance.chunks[chunkIndex];
            rendered.epoch=epoch;
            const bool updateBox=rendered.boxVersion!=instance.outputVersion;
            if(updateBox) rendered.box=vsg::box{};
            // Shared indexed vertices are transformed once, only after the
            // spatial chunk passes culling. Translation remains double ECEF;
            // convert to float only after subtracting the exact probe origin.
            for(auto index : source.vertices)
            {
                if(instance.vertexVersions[index]!=instance.positionVersion)
                {
                    const auto& local=mesh.vertices[index];
                    instance.relativeVertices[index]=affine?
                        instance.linear[0]*local.x+instance.linear[1]*local.y+instance.linear[2]*local.z:
                        draw.matrix*(local+mesh.center)-instance.anchor;
                    instance.vertexVersions[index]=instance.positionVersion;
                }
                if(instance.outputVersions[index]!=instance.outputVersion)
                {
                    instance.vertices[index]=vsg::vec3((instance.relativeVertices[index]+offset)*0.001);
                    instance.outputVersions[index]=instance.outputVersion;
                }
                if(updateBox) rendered.box.add(instance.vertices[index]);
            }
            if(updateBox) rendered.boxVersion=instance.outputVersion;
            uint64_t contentKey=renderedKey;
            Hash(contentKey,chunkIndex);
            if(rendered.key!=contentKey)
            {
                const auto& surfaces=ChunkSurfaces(mesh,draw,material,chunkIndex);
                rendered.faces.clear(); rendered.faces.reserve(source.count);
                for(size_t i=0;i<source.count;++i)
                {
                    const auto& surface=surfaces[i];
                    if(!surface.visible) continue;
                    const size_t faceIndex=source.first+i;
                    const auto& face=mesh.faces[faceIndex];
                    if(instance.normalVersions[faceIndex]!=instance.positionVersion)
                    {
                        // Cofactor(A) * cross(u,v) equals cross(Au,Av), including
                        // non-uniform scale, reflections and rank-two transforms.
                        const auto normal=affine?
                            instance.cofactor[0]*face.normal.x+instance.cofactor[1]*face.normal.y+instance.cofactor[2]*face.normal.z:
                            vsg::cross(instance.relativeVertices[face.positions[1]]-instance.relativeVertices[face.positions[0]],
                                       instance.relativeVertices[face.positions[2]]-instance.relativeVertices[face.positions[0]]);
                        const double area=vsg::length(normal);
                        instance.normalValid[faceIndex]=area>=1e-10;
                        if(instance.normalValid[faceIndex]) instance.normals[faceIndex]=normal/area;
                        instance.normalVersions[faceIndex]=instance.positionVersion;
                    }
                    if(!instance.normalValid[faceIndex]) continue;
                    rendered.faces.push_back({face.positions,Radiance(surface,instance.normals[faceIndex],sun,direct,ambient)});
                }
                rendered.key=contentKey;
            }
            if(rendered.faces.empty()) continue;
            uint64_t revision=contentKey;
            Hash(revision,transformKey); Hash(revision,draw.identity); Hash(revision,origin);
            const ProbeBounds box{rendered.box.min,rendered.box.max};
            chunks.push_back({box,triangles.size(),rendered.faces.size(),revision});
            for(const auto& face : rendered.faces)
            {
                const auto& positions=face.positions;
                triangles.push_back({instance.vertices[positions[0]],instance.vertices[positions[1]],
                    instance.vertices[positions[2]],face.color});
            }
        }
        for(auto it=instance.chunks.begin();it!=instance.chunks.end();)
            if(it->second.epoch!=epoch) it=instance.chunks.erase(it); else ++it;
    }
    // Preserve scene traversal order for stable small-object selection, rather
    // than publishing unordered-map iteration order.
    std::unordered_set<const vsg::Node*> published;
    for(const auto& draw : draws)
        if(published.insert(draw.instance).second)
            if(auto found=instanceBounds.find(draw.instance); found!=instanceBounds.end()) bounds.push_back(RelativeBounds(found->second,origin));
    for(auto it=m_impl->instances.begin();it!=m_impl->instances.end();)
        if(it->second.epoch!=epoch) it=m_impl->instances.erase(it); else ++it;
    for(auto it=m_impl->meshes.begin();it!=m_impl->meshes.end();)
    {
        if(it->second.epoch!=epoch) { it=m_impl->meshes.erase(it); continue; }
        auto& materials=it->second.materials;
        for(auto material=materials.begin();material!=materials.end();)
            if(material->second.epoch!=epoch) material=materials.erase(material); else ++material;
        ++it;
    }
    if(inputTriangles>32768 && !m_impl->largeLogged)
    {
        qInfo() << "Scene probe large model: input triangles" << inputTriangles << "retained" << triangles.size()
                << "spatial chunks" << spatialChunks << "retained chunks" << chunks.size()
                << "cached meshes" << m_impl->meshes.size() << "ray triangles" << rayTriangles << "ray-only" << rayOnly;
        m_impl->largeLogged=true;
    }
    return true;
}

#include "ProbeSceneInternal.h"
#include <QDebug>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <new>
#include <numeric>
#include <queue>

namespace VMapProbeScene
{
RayMaterial EncodeMaterial(const Surface& surface)
{
    const auto ambient=(surface.diffuse+surface.specular*(1.0f-0.4f*surface.rough))*surface.ao;
    RayMaterial material;
    for(size_t i=0;i<3;++i)
    {
        material.words[i]=std::bit_cast<uint32_t>(surface.diffuse[i]);
        material.words[i+3]=std::bit_cast<uint32_t>(ambient[i]);
        material.words[i+6]=std::bit_cast<uint32_t>(surface.emission[i]);
    }
    return material;
}

void DeduplicateMaterials(RayBvh& ray)
{
    if(ray.materials.size()<2) return; // Uniform materials take no per-face table or sort.
    std::vector<uint32_t> order(ray.materials.size()),remap(ray.materials.size());
    std::iota(order.begin(),order.end(),0u);
    std::sort(order.begin(),order.end(),[&](uint32_t a,uint32_t b){return ray.materials[a].words<ray.materials[b].words;});
    size_t count=0;
    for(size_t i=0;i<order.size();++i)
    {
        if(i==0 || ray.materials[order[i]].words!=ray.materials[order[i-1]].words) ++count;
        remap[order[i]]=static_cast<uint32_t>(count-1);
    }
    std::vector<RayMaterial> unique;
    unique.reserve(count);
    for(auto index : order)
        if(unique.empty() || unique.back().words!=ray.materials[index].words) unique.push_back(ray.materials[index]);
    for(auto& index : ray.faceMaterials) index=remap[index];
    ray.materials=std::move(unique);
}

void BuildRayBvh(const Mesh& mesh,const Draw& draw,MaterialChunks& material,size_t maxRayVec4)
{
    auto& ray=material.ray;
    ray.built=false; ray.valid=false; ray.vec4Count=0; ray.limit=maxRayVec4;
    ray.faces.clear(); ray.nodes.clear(); ray.materials.clear(); ray.faceMaterials.clear();
    const auto reject=[&] {
        ray.faces.clear(); ray.nodes.clear(); ray.materials.clear(); ray.faceMaterials.clear(); ray.built=true;
    };
    for(size_t chunkIndex=0;chunkIndex<mesh.chunks.size();++chunkIndex)
    {
        const auto& chunk=mesh.chunks[chunkIndex];
        const auto& surfaces=ChunkSurfaces(mesh,draw,material,chunkIndex);
        for(size_t i=0;i<chunk.count;++i)
        {
            const auto face=chunk.first+i;
            if(!surfaces[i].visible || !(vsg::length2(mesh.faces[face].normal)>0.0)) continue;
            ray.faces.push_back(face);
            const auto record=EncodeMaterial(surfaces[i]);
            if(ray.materials.empty() || ray.materials.back().words!=record.words) ray.materials.push_back(record);
            if(ray.materials.size()>1 && ray.faceMaterials.empty()) ray.faceMaterials.resize(ray.faces.size()-1,0u);
            if(!ray.faceMaterials.empty()) ray.faceMaterials.push_back(static_cast<uint32_t>(ray.materials.size()-1));
        }
        // Three vec4 per face is already a strict lower bound. Abort only this
        // derived GPU representation; the complete CPU chunk path remains.
        if(ray.faces.size()>maxRayVec4/3) { reject(); return; }
    }
    if(ray.faces.empty()) { ray.valid=true; ray.built=true; return; }
    DeduplicateMaterials(ray);
    if(ray.materials.size()>maxRayVec4/3) { reject(); return; }
    const size_t nodeLimit=maxRayVec4-ray.materials.size()*3;
    ray.nodes.reserve((ray.faces.size()+1)/2);
    size_t cursor=0;
    const auto build=[&](auto&& self,size_t first,size_t count,vsg::box& box)->bool {
        if(cursor>nodeLimit || nodeLimit-cursor<2) return false;
        const size_t index=ray.nodes.size();
        ray.nodes.emplace_back();
        RayNode node;
        node.offset=cursor; cursor+=2;
        if(count<=8)
        {
            if(count>(nodeLimit-cursor)/3) return false;
            node.first=first; node.count=count;
            for(size_t i=first;i<first+count;++i)
                for(auto vertex : mesh.faces[ray.faces[i]].positions) node.box.add(vsg::vec3(mesh.vertices[vertex]*0.001));
            cursor+=count*3;
        }
        else
        {
            vsg::box left,right;
            if(!self(self,first,count/2,left) || !self(self,first+count/2,count-count/2,right)) return false;
            node.box.add(left); node.box.add(right);
        }
        node.escape=cursor;
        ray.nodes[index]=node;
        box=node.box;
        return true;
    };
    vsg::box box;
    ray.valid=build(build,0,ray.faces.size(),box);
    ray.built=true;
    ray.vec4Count=ray.valid?cursor:0;
    if(!ray.valid) reject();
}

bool MergeMaterialTables(const std::vector<const ActiveDraw*>& unique,RayPacking& packing,
                         size_t geometryVec4,size_t maxRayVec4,size_t& materialCount)
{
    materialCount=0;
    for(const auto* active : unique)
        packing.roots.at(active->pairKey).materials.resize(active->material->ray.materials.size());
    const size_t available=(maxRayVec4-geometryVec4)/3;
    if(unique.size()==1)
    {
        materialCount=unique.front()->material->ray.materials.size();
        if(materialCount>available) return false;
        auto& indices=packing.roots.at(unique.front()->pairKey).materials;
        for(size_t i=0;i<indices.size();++i) indices[i]=static_cast<uint32_t>(geometryVec4+i*3);
        return true;
    }
    struct Cursor { size_t draw,material; RayRoot* root; };
    const auto later=[&](const Cursor& a,const Cursor& b) {
        return unique[a.draw]->material->ray.materials[a.material].words>
            unique[b.draw]->material->ray.materials[b.material].words;
    };
    std::priority_queue<Cursor,std::vector<Cursor>,decltype(later)> pending(later);
    for(size_t i=0;i<unique.size();++i)
        if(!unique[i]->material->ray.materials.empty()) pending.push({i,0,&packing.roots.at(unique[i]->pairKey)});
    RayMaterial previous{};
    bool havePrevious=false;
    uint32_t offset=0;
    while(!pending.empty())
    {
        auto cursor=pending.top(); pending.pop();
        const auto* active=unique[cursor.draw];
        const auto& material=active->material->ray.materials[cursor.material];
        if(!havePrevious || previous.words!=material.words)
        {
            if(materialCount>=available) return false;
            offset=static_cast<uint32_t>(geometryVec4+materialCount*3);
            ++materialCount; previous=material; havePrevious=true;
        }
        cursor.root->materials[cursor.material]=offset;
        if(++cursor.material<active->material->ray.materials.size()) pending.push(cursor);
    }
    return true;
}

vsg::vec4 Pack3(const vsg::vec3& value,float w=0.0f)
{ return vsg::vec4(value.x,value.y,value.z,w); }

bool UpdateRayLighting(std::vector<vsg::vec4>& instances,const vsg::vec3& sun,const vsg::vec3& direct,const vsg::vec3& ambient)
{
    if(instances.size()<3) return false;
    const vsg::vec4 values[]{Pack3(sun),Pack3(direct),Pack3(ambient)};
    bool changed=false;
    for(size_t i=0;i<3;++i) { changed=changed || instances[i]!=values[i]; instances[i]=values[i]; }
    return changed;
}

void UpdateRays(ProbeScene& scene,RayPacking& packing,const std::vector<ActiveDraw>& draws,const vsg::dvec3& origin,
                const vsg::vec3& sun,const vsg::vec3& direct,const vsg::vec3& ambient,size_t maxRayVec4)
try
{
    uint64_t key=1469598103934665603ull;
    for(const auto& active : draws)
    { Hash(key,active.draw->identity); Hash(key,active.geometryKey); Hash(key,active.materialKey); }
    if(!packing.initialized || packing.key!=key || packing.limit!=maxRayVec4)
    {
        packing.initialized=true; packing.key=key; packing.limit=maxRayVec4; packing.valid=true;
        packing.roots.clear(); scene.rayGeometry.clear();
        ++scene.rayRevision;
        size_t instanceCount=0,vec4Count=0;
        std::vector<const ActiveDraw*> unique;
        const size_t maxInstances=maxRayVec4>=3?(maxRayVec4-3)/6:0;
        for(const auto& active : draws)
        {
            auto& ray=active.material->ray;
            if(!ray.built || (!ray.valid && ray.limit!=maxRayVec4)) BuildRayBvh(*active.mesh,*active.draw,*active.material,maxRayVec4);
            if(!ray.valid) { packing.valid=false; break; }
            if(ray.faces.empty()) continue;
            if(instanceCount>=maxInstances) { packing.valid=false; break; }
            ++instanceCount;
            if(!packing.roots.count(active.pairKey))
            {
                if(ray.vec4Count>maxRayVec4-vec4Count) { packing.valid=false; break; }
                const size_t escape=vec4Count+ray.vec4Count;
                packing.roots.emplace(active.pairKey,RayRoot{vec4Count,escape,ray.faces.size(),{}});
                unique.push_back(&active);
                vec4Count=escape;
            }
        }
        size_t materialCount=0;
        if(packing.valid && !MergeMaterialTables(unique,packing,vec4Count,maxRayVec4,materialCount)) packing.valid=false;
        if(packing.valid)
        {
            vec4Count+=materialCount*3; // The merge checked the remaining capacity before multiplication.
            scene.rayGeometry.resize(vec4Count);
            for(const auto* item : unique)
            {
                const auto& active=*item;
                auto found=packing.roots.find(active.pairKey);
                if(found==packing.roots.end()) continue;
                const auto& mesh=*active.mesh;
                const auto& ray=active.material->ray;
                const size_t base=found->second.first;
                for(const auto& node : ray.nodes)
                {
                    auto min=node.box.min,max=node.box.max;
                    for(int axis=0;axis<3;++axis)
                    {
                        const float magnitude=std::max(std::abs(min[axis]),std::abs(max[axis]));
                        const float margin=std::max(0.000001f,4.0f*std::numeric_limits<float>::epsilon()*magnitude);
                        min[axis]-=margin; max[axis]+=margin;
                    }
                    scene.rayGeometry[base+node.offset]=Pack3(min,std::bit_cast<float>(static_cast<uint32_t>(base+node.escape)));
                    scene.rayGeometry[base+node.offset+1]=Pack3(max,static_cast<float>(node.count));
                    for(size_t i=0;i<node.count;++i)
                    {
                        const size_t rayFace=node.first+i;
                        const size_t faceIndex=ray.faces[rayFace];
                        const auto& face=mesh.faces[faceIndex];
                        const size_t material=ray.faceMaterials.empty()?0:ray.faceMaterials[rayFace];
                        const size_t offset=base+node.offset+2+i*3;
                        for(int j=0;j<3;++j)
                            scene.rayGeometry[offset+j]=Pack3(vsg::vec3(mesh.vertices[face.positions[j]]*0.001),j==0?
                                std::bit_cast<float>(found->second.materials[material]):0.0f);
                    }
                }
                for(size_t material=0;material<ray.materials.size();++material)
                {
                    const auto& words=ray.materials[material].words;
                    const size_t offset=found->second.materials[material];
                    for(size_t field=0;field<3;++field)
                        scene.rayGeometry[offset+field]=vsg::vec4(std::bit_cast<float>(words[field*3]),
                            std::bit_cast<float>(words[field*3+1]),std::bit_cast<float>(words[field*3+2]),0.0f);
                }
                std::vector<uint32_t>().swap(found->second.materials);
            }
        }
        else
        {
            packing.roots.clear();
            qInfo() << "Scene ray geometry: GPU capacity exceeded; keeping complete chunk probes" << "vec4 limit" << maxRayVec4;
        }
    }
    scene.rayInstances.clear(); scene.rayTriangles=0; scene.rayOnly=false;
    if(!packing.valid || packing.roots.empty()) return;
    scene.rayInstances.push_back(Pack3(sun)); scene.rayInstances.push_back(Pack3(direct)); scene.rayInstances.push_back(Pack3(ambient));
    bool valid=true;
    for(const auto& active : draws)
    {
        const auto root=packing.roots.find(active.pairKey);
        if(root==packing.roots.end()) continue;
        const auto& matrix=active.draw->matrix;
        if(matrix[0][3]!=0.0 || matrix[1][3]!=0.0 || matrix[2][3]!=0.0 || matrix[3][3]!=1.0)
        { valid=false; break; }
        const vsg::dvec3 a(matrix[0][0],matrix[0][1],matrix[0][2]);
        const vsg::dvec3 b(matrix[1][0],matrix[1][1],matrix[1][2]);
        const vsg::dvec3 c(matrix[2][0],matrix[2][1],matrix[2][2]);
        const auto row0=vsg::cross(b,c),row1=vsg::cross(c,a),row2=vsg::cross(a,b);
        const double determinant=vsg::dot(a,row0);
        const double scale=vsg::length(a)*vsg::length(b)*vsg::length(c);
        if(!std::isfinite(determinant) || !std::isfinite(scale) || scale==0.0 || std::abs(determinant)<=scale*1e-12)
        { valid=false; break; }
        const vsg::vec3 rows[]{vsg::vec3(row0/determinant),vsg::vec3(row1/determinant),vsg::vec3(row2/determinant)};
        const auto anchor=vsg::vec3((active.anchor-origin)*0.001);
        const auto box=RelativeBounds(active.worldBox,origin);
        for(int axis=0;axis<3;++axis)
            if(!std::isfinite(anchor[axis]) || !std::isfinite(box.min[axis]) || !std::isfinite(box.max[axis]) ||
               !std::isfinite(rows[0][axis]) || !std::isfinite(rows[1][axis]) || !std::isfinite(rows[2][axis])) valid=false;
        if(!valid) break;
        if(root->second.triangles>std::numeric_limits<size_t>::max()-scene.rayTriangles) { valid=false; break; }
        scene.rayInstances.push_back(Pack3(box.min,std::bit_cast<float>(static_cast<uint32_t>(root->second.first))));
        scene.rayInstances.push_back(Pack3(box.max,std::bit_cast<float>(static_cast<uint32_t>(root->second.escape))));
        scene.rayInstances.push_back(Pack3(anchor,determinant<0.0?-1.0f:1.0f));
        for(const auto& row : rows) scene.rayInstances.push_back(Pack3(row));
        scene.rayTriangles+=root->second.triangles;
    }
    if(!valid || scene.rayInstances.size()==3)
    { scene.rayInstances.clear(); scene.rayTriangles=0; return; }
    scene.rayOnly=scene.rayTriangles>=8192;
}
catch(const std::bad_alloc&)
{
    // Ray data is optional. A host allocation failure must not skip the
    // complete CPU path or mark a partially constructed BVH as usable.
    packing.initialized=false; packing.valid=false; packing.roots.clear();
    for(const auto& active : draws) active.material->ray=RayBvh{};
    std::vector<vsg::vec4>().swap(scene.rayGeometry);
    std::vector<vsg::vec4>().swap(scene.rayInstances);
    scene.rayTriangles=0; scene.rayOnly=false;
    qWarning() << "Scene ray geometry: host allocation failed; keeping complete chunk probes";
}

}

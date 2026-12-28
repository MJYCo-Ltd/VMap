#include "MapRendererInternal.h"
#include "ProjectTerrain.h"
#include "SharedGpuBudget.h"
#include "RenderPipeline.h"
#include "RenderData.h"
#include "LocalTerrain.h"
#include "TerrainView.h"
#include "TerrainShaderPrepare.h"
#include "TiandituTiles.h"
#include "TiandituGround.h"
#include <Cesium3DTilesSelection/RasterOverlayCollection.h>
#include <CesiumRasterOverlays/RasterOverlay.h>

struct LocalTerrainRenderState
{
    struct Geometry
    {
        std::shared_ptr<const LocalTerrainGeometry> source;
        vsg::ref_ptr<vsg::vec3Array> vertices, normals;
        vsg::ref_ptr<vsg::vec2Array> localUv;
        vsg::ref_ptr<vsg::vec4Array> colors;
        std::array<vsg::ref_ptr<vsg::BufferInfo>,4> buffers;
        std::shared_ptr<TerrainSurfaceGrid> surface;
    };
    struct Chunk
    {
        std::shared_ptr<const LocalTerrainChunk> source;
        vsg::ref_ptr<vsg::Node> node;
        std::shared_ptr<TerrainSurfaceGrid> surface;
    };
    struct Surface
    {
        std::shared_ptr<const LocalTerrainGeometry> source;
        std::shared_ptr<TerrainSurfaceGrid> grid;
    };
    struct ViewPose
    {
        vsg::dvec3 eye,forward,up;
        vsg::dmat4 projection;
        double width{},height{};
        int mode{};
        bool imagery{};
        bool Matches(const ViewPose& other,double maximumDistance=0.25,double minimumCosine=0.99999999) const
        {
            if(mode!=other.mode || imagery!=other.imagery || width!=other.width || height!=other.height
                || vsg::length(eye-other.eye)>maximumDistance || vsg::dot(forward,other.forward)<minimumCosine
                || vsg::dot(up,other.up)<minimumCosine) return false;
            for(int column=0;column<4;++column)
                for(int row=0;row<4;++row)
                {
                    // Collision adjusts near/far depths with the displayed
                    // mesh. These do not change a perspective view's footprint.
                    if(row==2 && (column==2 || column==3)) continue;
                    if(std::abs(projection[column][row]-other.projection[column][row])>1.0e-8) return false;
                }
            return true;
        }
    };
    struct Resident
    {
        ViewPose pose;
        ViewPose anchor;
        std::shared_ptr<TiandituGround> request;
        std::shared_ptr<const LocalTerrainResult> result;
        vsg::ref_ptr<vsg::Group> node;
        std::shared_ptr<TerrainSurfaceGrid> surface;
    };
    std::shared_ptr<const LocalTerrainBase> base;
    std::shared_ptr<TiandituGround> native;
    vsg::ref_ptr<vsg::Builder> builder;
    std::array<vsg::ref_ptr<vsg::StateGroup>,TiandituGround::ImageLayerCount+1> states;
    std::array<bool,TiandituGround::ImageLayerCount+1> stateCompiled{};
    double shaderMilliseconds{};
    std::unordered_map<const LocalTerrainGeometry*,std::shared_ptr<Geometry>> geometries;
    std::unordered_map<const LocalTerrainGeometry*,Surface> collision;
    std::vector<Resident> recent;
    std::optional<ViewPose> previousPose;
    std::optional<ViewPose> reuseRegion;
    std::unordered_map<const LocalTerrainChunk*,Chunk> chunks;
    std::shared_ptr<const LocalTerrainResult> pending;
    vsg::ref_ptr<vsg::Group> restoredNode;
    std::shared_ptr<TerrainSurfaceGrid> restoredSurface;
    std::vector<vsg::ref_ptr<vsg::Node>> nodes;
    std::vector<std::shared_ptr<TerrainSurfaceGrid>> surfaces;
    size_t next{};
    uint64_t submittedFrame{~uint64_t{0}};
    bool workerPending{};
    std::shared_ptr<SharedGpuBudget> gpuBudget;
    uint64_t budgetFrame{~uint64_t{0}};
};

namespace MapRendererDetail
{
// Shared with the global earth material; keep one shader construction path.
vsg::ref_ptr<vsg::ShaderSet> EarthShader();

// VSG needs mutable pointers in its Data interface, but these STATIC_DATA
// views only feed read-only collision queries and CPU-to-GPU transfers. Each
// view independently owns its immutable source, including after cache eviction.
template<class Value,class Owner>
class OwnedTerrainArray final : public vsg::Array<Value>
{
public:
    OwnedTerrainArray(const std::shared_ptr<const Owner>& owner,const std::vector<Value>& values)
        :vsg::Array<Value>(static_cast<uint32_t>(values.size()),const_cast<Value*>(values.data()),[]
        {
            vsg::Data::Properties properties;
            properties.allocatorType=vsg::ALLOCATOR_TYPE_NO_DELETE;
            return properties;
        }()),m_owner(owner),m_values(values) {}
    vsg::ref_ptr<vsg::Object> clone(const vsg::CopyOp& = {}) const override
    {
        // Array's default clone copies data and retains NO_DELETE. Preserve
        // this immutable view's ownership instead of allocating another copy.
        return vsg::ref_ptr<vsg::Object>(new OwnedTerrainArray(m_owner,m_values));
    }
private:
    std::shared_ptr<const Owner> m_owner;
    const std::vector<Value>& m_values;
};
template<class Owner,class Value>
vsg::ref_ptr<vsg::Array<Value>> TerrainArray(const std::shared_ptr<const Owner>& owner,const std::vector<Value>& values)
{
    return vsg::ref_ptr<vsg::Array<Value>>(new OwnedTerrainArray<Value,Owner>(owner,values));
}

LocalTerrainRenderState::Chunk CreateLocalTerrainChunk(LocalTerrainRenderState& render,
    const std::shared_ptr<const LocalTerrainChunk>& source)
{
    auto found=render.geometries.find(source->geometry.get());
    std::shared_ptr<LocalTerrainRenderState::Geometry> geometry;
    if(found!=render.geometries.end()) geometry=found->second;
    else
    {
        geometry=std::make_shared<LocalTerrainRenderState::Geometry>();
        geometry->source=source->geometry;
        const auto& cpu=*source->geometry;
        geometry->vertices=TerrainArray(source->geometry,cpu.vertices);
        geometry->normals=TerrainArray(source->geometry,cpu.normals);
        geometry->localUv=TerrainArray(source->geometry,cpu.localUv);
        // Builder binds colour per instance; every terrain draw has one instance.
        geometry->colors=vsg::vec4Array::create(1,vsg::vec4(1,1,1,1));
        geometry->buffers={vsg::BufferInfo::create(geometry->vertices),vsg::BufferInfo::create(geometry->normals),
            vsg::BufferInfo::create(geometry->localUv),vsg::BufferInfo::create(geometry->colors)};
        const auto canonical=cpu.surfaceSource?cpu.surfaceSource:source->geometry;
        auto cached=render.collision.find(canonical.get());
        if(cached==render.collision.end())
        {
            auto surface=std::make_shared<TerrainSurfaceGrid>();
            surface->west=canonical->west;surface->north=canonical->north;
            surface->xAxis=canonical->x;surface->yAxis=canonical->y;
            if(canonical==source->geometry) surface->vertices=geometry->vertices;
            else
                surface->vertices=TerrainArray(canonical,canonical->vertices);
            cached=render.collision.emplace(canonical.get(),LocalTerrainRenderState::Surface{canonical,surface}).first;
        }
        geometry->surface=cached->second.grid;
        render.geometries.emplace(source->geometry.get(),geometry);
    }
    const auto& materialBinding=render.builder->shaderSet->getDescriptorBinding("material");
    std::array<vsg::ref_ptr<vsg::vec2Array>,TiandituGround::ImageLayerCount+1> uv{};
    uv[0]=geometry->localUv;
    for(int i=0;i<TiandituGround::ImageLayerCount;++i)
        if(!source->imageUv[i].empty())
            uv[i+1]=TerrainArray(source,source->imageUv[i]);
    std::array<vsg::ref_ptr<vsg::BufferInfo>,TiandituGround::ImageLayerCount+1> uvBuffers{};
    uvBuffers[0]=geometry->buffers[2];
    for(int i=1;i<=TiandituGround::ImageLayerCount;++i)
        if(uv[i]) uvBuffers[i]=vsg::BufferInfo::create(uv[i]);
    auto node=vsg::Group::create();
    for(size_t part=0;part<source->indices.size();++part)
    {
        if(source->indices[part].empty()) continue;
        const size_t image=part/2;
        const auto& base=render.states[image];
        if(!base || !uv[image]) continue;
        auto material=MakePbrMaterial(SceneColor(1,1,1,1),0.0f,part%2==0?0.26f:0.91f,false);
        const auto cloneSet=[&](const vsg::ref_ptr<vsg::DescriptorSet>& original)
        {
            auto descriptors=original->descriptors;
            for(auto& descriptor:descriptors)
                if(descriptor->dstBinding==materialBinding.binding)
                    descriptor=vsg::DescriptorBuffer::create(material,descriptor->dstBinding,
                        descriptor->dstArrayElement,descriptor->descriptorType);
            return vsg::DescriptorSet::create(original->setLayout,descriptors);
        };
        auto group=vsg::StateGroup::create();
        group->stateCommands=base->stateCommands;group->prototypeArrayState=base->prototypeArrayState;
        for(auto& command:group->stateCommands)
        {
            if(auto binding=command.cast<vsg::BindDescriptorSet>();binding && binding->firstSet==materialBinding.set)
                command=vsg::BindDescriptorSet::create(binding->pipelineBindPoint,binding->layout,binding->firstSet,cloneSet(binding->descriptorSet));
            else if(auto bindings=command.cast<vsg::BindDescriptorSets>();bindings && materialBinding.set>=bindings->firstSet
                && materialBinding.set-bindings->firstSet<bindings->descriptorSets.size())
            {
                auto cloned=vsg::BindDescriptorSets::create(*bindings);
                cloned->descriptorSets[materialBinding.set-bindings->firstSet]=cloneSet(bindings->descriptorSets[materialBinding.set-bindings->firstSet]);
                command=cloned;
            }
        }
        auto indices=TerrainArray(source,source->indices[part]);
        auto draw=vsg::VertexIndexDraw::create();
        // Water/land and imagery parts share immutable attribute uploads.
        draw->arrays={geometry->buffers[0],geometry->buffers[1],uvBuffers[image],geometry->buffers[3]};
        draw->assignIndices(indices);draw->indexCount=static_cast<uint32_t>(indices->size());draw->instanceCount=1;
        group->addChild(draw);node->addChild(group);
    }
    auto cull=vsg::CullNode::create();cull->bound=source->geometry->bound;cull->child=node;
    return {source,cull,geometry->surface};
}

void PruneTerrainCache(LocalTerrainRenderState& render, const LocalTerrainResult& result)
{
    std::unordered_set<const LocalTerrainChunk*> keepChunks;
    std::unordered_set<const LocalTerrainGeometry*> keepGeometry;
    std::unordered_set<const LocalTerrainGeometry*> keepSurface;
    for(const auto& chunk:result.base->chunks) {keepChunks.insert(chunk.get());keepGeometry.insert(chunk->geometry.get());}
    for(const auto& chunk:result.chunks) {keepChunks.insert(chunk.get());keepGeometry.insert(chunk->geometry.get());}
    for(const auto* geometry:keepGeometry) keepSurface.insert(geometry->surfaceSource?geometry->surfaceSource.get():geometry);
    for(auto it=render.chunks.begin();it!=render.chunks.end();) if(!keepChunks.count(it->first)) it=render.chunks.erase(it);else ++it;
    for(auto it=render.geometries.begin();it!=render.geometries.end();) if(!keepGeometry.count(it->first)) it=render.geometries.erase(it);else ++it;
    for(auto it=render.collision.begin();it!=render.collision.end();) if(!keepSurface.count(it->first)) it=render.collision.erase(it);else ++it;
}

void MaintainTerrainBudget(LocalTerrainRenderState& render,vsg::Device* device,uint64_t frame,
    const std::shared_ptr<const LocalTerrainResult>& displayed,vsg::Node* displayedNode)
{
    if(!render.gpuBudget) render.gpuBudget=SharedGpuBudget::For(device);
    auto& budget=*render.gpuBudget;
    if(budget.Pressured())
    {
        const auto before=render.recent.size();
        // Only this scene's rendering thread mutates the cache. Current and
        // compiling/restored terrain remain intact. Recorded commands already
        // retain their buffers/images through GpuFrames, so no drain is needed.
        std::erase_if(render.recent,[&](const auto& entry)
            {return entry.result!=displayed && entry.result!=render.pending && entry.node!=render.restoredNode;});
        if(before!=render.recent.size())
        {
            if(render.pending) PruneTerrainCache(render,*render.pending);
            else if(displayed) PruneTerrainCache(render,*displayed);
            qInfo()<<"Scene GPU reclaim: terrain"<<"frame"<<frame<<"history"<<before<<"remaining"<<render.recent.size();
        }
    }
    if(render.budgetFrame!=~uint64_t{0} && frame<render.budgetFrame+30) return;
    render.budgetFrame=frame;
    // Builder's existing shared-object pool also owns descriptor/image objects.
    // Retry after ordinary frame retirement; pruning only singular references
    // preserves current, pending and in-flight users without any queue wait.
    if(budget.Pressured() && render.builder && render.builder->sharedObjects)
        render.builder->sharedObjects->prune();
    SharedGpuBudget::TerrainVisitor visitor(budget);
    if(displayedNode) displayedNode->accept(visitor);
    for(const auto& entry:render.recent) entry.node->accept(visitor);
    for(const auto& entry:render.chunks) entry.second.node->accept(visitor);
    for(const auto& node:render.nodes) node->accept(visitor);
    for(const auto& state:render.states) if(state) state->accept(visitor);
    if(render.restoredNode) render.restoredNode->accept(visitor);
}

void BeginTerrainSubmission(LocalTerrainRenderState& render,const std::shared_ptr<const LocalTerrainResult>& result,
    bool diagnostics,uint64_t frame)
{
    const auto start=std::chrono::steady_clock::now();
    render.restoredNode={};render.restoredSurface.reset();
    if(!render.builder)
    {
        render.builder=CreatePbrBuilder();render.builder->shaderSet=EarthShader();
    }
    const bool baseChanged=render.base!=result->base;
    if(baseChanged)
    {
        render.base=result->base;render.chunks.clear();render.geometries.clear();render.collision.clear();
        vsg::StateInfo state;InitPbrState(state);
        state.image=result->textures[0];
        render.states[0]=render.builder->createStateGroup(state);
        render.stateCompiled[0]=false;
    }
    // A fast-moving camera can supersede a partially uploaded focus. Keep
    // only immutable base blocks and the new focus in this upload cache; the
    // currently displayed graph itself retains its live GPU resources.
    PruneTerrainCache(render, *result);
    if(baseChanged || render.native!=result->native)
    {
        const auto previous=render.native;
        render.native=result->native;
        for(int band=0;band<TiandituGround::ImageLayerCount;++band)
        {
            if(!baseChanged && previous && result->native &&
                previous->Image(band).cacheKey()==result->native->Image(band).cacheKey()) continue;
            render.states[band+1]={};
            render.stateCompiled[band+1]=true;
            if(!result->textures[band+1]) continue;
            vsg::StateInfo state;InitPbrState(state);
            state.image=result->textures[band+1];
            render.states[band+1]=render.builder->createStateGroup(state);
            render.stateCompiled[band+1]=false;
        }
    }
    for(const auto& state:render.states)
        if(state)
            for(const auto& command:state->stateCommands)
                if(const auto binding=command.cast<vsg::BindGraphicsPipeline>())
                    render.shaderMilliseconds=std::max(render.shaderMilliseconds,TerrainShaderPrepare::Prepare(binding->pipeline->stages).milliseconds);
    render.pending=result;render.next=0;render.nodes.clear();render.surfaces.clear();
    if(diagnostics)
        qInfo()<<"Tianditu submission:"<<"frame"<<frame<<"phase prepare-texture"<<"prepare-ms"
            <<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()
            <<"compile-ms"<<0.0<<"shader-cpu-ms"<<render.shaderMilliseconds<<"status queued";
}
}

using namespace MapRendererDetail;

struct WorldRenderer::TerrainFrame
{
    double longitude,latitude;
    double& height;
    double oldGround;
    bool sameAnchor;
    LocalTerrainRenderState::ViewPose pose;
    uint64_t frameCount;
};

void WorldRenderer::ReceiveTerrainResult(bool presented,uint64_t frameCount,double longitude,double latitude,double height)
{
    auto& render=*m_localTerrainRender;
    if(auto result=presented?m_localTerrainWorker->TakeReady():nullptr)
    {
        render.workerPending=false;
        const bool keepRefined=result->base && !result->native && m_localTerrainApplied && m_appliedTiandituGround
            && m_localTerrainApplied->base->tileX==result->base->tileX
            && m_localTerrainApplied->base->tileY==result->base->tileY;
        const bool keepImagery=m_appliedImagery && result->native && result->native->ImageryCount()==0
            && m_appliedTiandituGround && m_appliedTiandituGround->ImageryCount()>0
            && m_localTerrainApplied && m_localTerrainApplied->base->Covers(longitude,latitude,height);
        if(result->generation==m_localTerrainGeneration && result->base
            && result->base->tileX==m_terrainTileX && result->base->tileY==m_terrainTileY
            && result->base->Covers(longitude,latitude,height)
            && (!result->native || (m_tiandituGround && m_tiandituGround->Owns(result->native))) && !keepRefined && !keepImagery)
            BeginTerrainSubmission(render,result,m_view.diagnostics,frameCount);
        else if(m_view.diagnostics) qInfo()<<"Tianditu terrain drop:"<<"generation"<<result->generation<<"current"<<m_localTerrainGeneration;
    }
}

// A completed submission is applied by the caller in the same frame. Shader,
// texture and mesh work retain their independent per-frame budgets.
bool WorldRenderer::SubmitTerrainFrame(vsg::Viewer* viewer,uint64_t frameCount)
{
    auto& render=*m_localTerrainRender;
    if(render.pending && render.submittedFrame!=frameCount && viewer && viewer->compileManager)
    {
        render.submittedFrame=frameCount;
        const auto compileNode=[&](vsg::ref_ptr<vsg::Node> node)
        {
            return viewer->compileManager->compile(node,[&](vsg::Context& context)
            {
                const auto view=context.view.ref_ptr();
                return !m_lighting.view() || !view || view==m_lighting.view();
            });
        };
        bool prepareNodes=true;
        if(!render.restoredNode)
        {
            bool fallback=false;
            for(size_t index=0;index<render.states.size();++index)
                if(render.states[index] && !render.stateCompiled[index])
                    for(const auto& command:render.states[index]->stateCommands)
                        if(const auto binding=command.cast<vsg::BindGraphicsPipeline>())
                        {
                            const auto shader=TerrainShaderPrepare::Prepare(binding->pipeline->stages);
                            prepareNodes=prepareNodes && shader.ready;fallback=fallback || shader.fallback;
                            render.shaderMilliseconds=std::max(render.shaderMilliseconds,shader.milliseconds);
                        }
            if(!prepareNodes && m_view.diagnostics)
                qInfo()<<"Tianditu submission:"<<"frame"<<frameCount<<"phase shader"<<"prepare-ms"<<0.0
                    <<"compile-ms"<<0.0<<"shader-cpu-ms"<<render.shaderMilliseconds<<"status waiting";
            if(prepareNodes)
                for(size_t index=0;index<render.states.size();++index)
                    if(render.states[index] && !render.stateCompiled[index])
                    {
                        // Upload one unchanged-resolution atlas separately from
                        // geometry. All Vulkan work remains on this render thread.
                        prepareNodes=false;
                        ColorOnlyStages colorStages(kColorOnlyMask);render.states[index]->accept(colorStages);
                        const auto start=std::chrono::steady_clock::now();
                        const auto uploaded=compileNode(render.states[index]);
                        if(uploaded.result==VK_SUCCESS)
                        {vsg::updateViewer(*viewer,uploaded);render.stateCompiled[index]=true;}
                        else
                        {qWarning()<<"Local terrain texture submission failed:"<<uploaded.result;render.pending.reset();}
                        if(m_view.diagnostics)
                            qInfo()<<"Tianditu submission:"<<"frame"<<frameCount<<"phase upload-texture"<<"band"<<index
                                <<"prepare-ms"<<0.0<<"compile-ms"<<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count()
                                <<"shader-cpu-ms"<<render.shaderMilliseconds<<"status"<<(fallback?"fallback":uploaded.result==VK_SUCCESS?"ready":"failed");
                        break;
                    }
        }
        if(prepareNodes && render.pending)
        {
            const auto nodeStart=std::chrono::steady_clock::now();
            auto delta=vsg::Group::create();
            std::vector<const LocalTerrainChunk*> fresh;
            size_t vertices=0,newChunks=0;
            while(render.next<render.pending->chunks.size())
            {
                const auto& cpu=render.pending->chunks[render.next];
                auto found=render.chunks.find(cpu.get());
                if(found==render.chunks.end())
                {
                    const bool baseOnly=!render.pending->native;
                    if(newChunks && (vertices+cpu->geometry->vertices.size()>(baseOnly?80000:24000) || newChunks>=(baseOnly?16:4)
                        || std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-nodeStart).count()>=3.0)) break;
                    auto chunk=CreateLocalTerrainChunk(render,cpu);
                    delta->addChild(chunk.node);fresh.push_back(cpu.get());vertices+=cpu->geometry->vertices.size();++newChunks;
                    found=render.chunks.emplace(cpu.get(),std::move(chunk)).first;
                }
                render.nodes.push_back(found->second.node);render.surfaces.push_back(found->second.surface);++render.next;
            }
            const double nodeMilliseconds=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-nodeStart).count();
            const auto compileStart=std::chrono::steady_clock::now();
            bool compiled=true;
            if(!fresh.empty())
            {
                ColorOnlyStages colorStages(kColorOnlyMask);
                delta->accept(colorStages);
                const auto result=compileNode(delta);
                compiled=result.result==VK_SUCCESS;
                if(compiled) vsg::updateViewer(*viewer,result);
                else qWarning()<<"Local terrain GPU submission failed:"<<result.result<<QString::fromStdString(result.message);
            }
            if(m_view.diagnostics)
                qInfo()<<"Tianditu submission:"<<"frame"<<frameCount<<"phase nodes"<<"chunks"<<newChunks<<"vertices"<<vertices
                    <<"prepare-ms"<<nodeMilliseconds<<"compile-ms"<<std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-compileStart).count()
                    <<"shader-cpu-ms"<<render.shaderMilliseconds<<"status"<<(!compiled?"failed":render.next==render.pending->chunks.size()?"ready":"pending");
            if(!compiled)
            {
                for(const auto* key:fresh) render.chunks.erase(key);
                render.pending.reset();
            }
            else if(render.next==render.pending->chunks.size())
            {
                return true;
            }
        }
    }
    return false;
}

// Publish drawing, collision and camera clearance together, then retain only
// complete reusable views. Pending and displayed results remain distinct.
void WorldRenderer::ApplyTerrainResult(TerrainFrame& context)
{
    auto& render=*m_localTerrainRender;
    auto& [longitude,latitude,height,oldGround,sameAnchor,pose,frameCount]=context;
    constexpr double reuseDistance=1.0;
    const double reuseCosine=std::cos(5.0*VMapConstants::DegToRad);
    const auto result=render.pending;
    auto group=render.restoredNode;
    auto surface=render.restoredSurface;
    if(!group)
    {
        group=vsg::Group::create();group->children.assign(render.nodes.begin(),render.nodes.end());
        surface=std::make_shared<TerrainSurfaceGrid>();surface->patches=render.surfaces;
    }
    const double newGround=surface->HeightAt(longitude,latitude);
    if(std::isfinite(newGround) && result->base->Covers(longitude,latitude,height))
    {
        if(m_terrainSwitch->children.size()>1) m_terrainSwitch->children[1].node=group;
        else m_terrainSwitch->addChild(true,group);
        // Mesh and collision surface become visible together, after
        // every changed subtree has compiled successfully.
        m_terrainSurface=surface;m_localTerrainApplied=result;m_appliedTiandituGround=result->native;
        auto completedPose=pose;
        if(m_groundClearanceAnchor && sameAnchor && newGround<oldGround-0.05)
        {
            if(auto look=m_view.camera->viewMatrix.cast<vsg::LookAt>())
            {
                // Preserve small zoom increments already applied by
                // the manipulator against the previous displayed mesh.
                const double correctedHeight=newGround+std::max(2.0001,height-oldGround);
                const auto lifted=GeoMath::GeodeticToEcef(longitude,latitude,correctedHeight);
                look->center+=lifted-look->eye;look->eye=lifted;height=correctedHeight;
                completedPose.eye=lifted;
            }
        }
        // Match the safe eye that MatchCamera will retain immediately
        // after this mesh/collision swap, including an upward lift.
        if(height<newGround+2.0)
            completedPose.eye=GeoMath::GeodeticToEcef(longitude,latitude,newGround+2.0001);
        // A request can publish many immutable progressive versions.
        // Cache only the final version with its requested centre detail,
        // and replace the same camera's earlier focus/outer-LOD version.
        if(result->native && m_tiandituGround && m_tiandituGround->Ready()
            && result->native==m_tiandituGround->Snapshot()
            && (!m_appliedImagery || result->native->EffectiveImageLevel()>=result->native->ImageLevel()))
        {
            if(render.restoredNode)
            {
                // Reusing a nearby view changes recency, never the pose
                // or fixed anchor of the cached geometry's real view.
                const auto found=std::find_if(render.recent.begin(),render.recent.end(),[&](const auto& entry)
                    {return entry.result==result && entry.node==group;});
                if(found!=render.recent.end())
                {
                    auto entry=*found;render.recent.erase(found);render.recent.push_back(std::move(entry));
                }
            }
            else
            {
                auto anchor=completedPose;
                const auto found=std::find_if(render.recent.begin(),render.recent.end(),[&](const auto& entry)
                    {return entry.anchor.Matches(completedPose,reuseDistance,reuseCosine);});
                if(found!=render.recent.end()) {anchor=found->anchor;render.recent.erase(found);}
                render.recent.push_back({completedPose,anchor,m_tiandituGround,result,group,surface});
                render.reuseRegion=completedPose;
            }
            if(render.recent.size()>3) render.recent.erase(render.recent.begin());
        }
        const auto ground=result->native;
        qInfo()<<"Tianditu terrain apply:"<<"frame"<<frameCount<<"generation"<<result->generation
               <<"view"<<longitude<<latitude<<"request image"<<(ground?ground->ImageLevel():0)<<"terrain"<<(ground?ground->TerrainLevel():0)
               <<"effective image"<<(ground?ground->EffectiveImageLevel():0)<<"terrain"<<(ground?ground->EffectiveTerrainLevel():0)
               <<"base cache"<<static_cast<int>(result->baseCacheHit)<<"geometry cache"<<static_cast<int>(result->geometryCacheHit)
               <<"changed chunks"<<result->rebuiltChunks<<"vertices"<<result->totalVertices;
        if(ground)
        {
            if(m_view.diagnostics)
                qInfo().noquote().nospace()<<"Tianditu visible: frame "<<frameCount
                    <<" fine "<<QString::number(ground->View().fineLon,'f',8)<<" "<<QString::number(ground->View().fineLat,'f',8)
                    <<" level "<<ground->EffectiveImageLevel()<<" tiles "<<ground->ImageryCount();
            uint32_t changed=0;double maximum=0;
            for(const auto& chunk:result->chunks) {changed+=chunk->geometry->changedSamples;maximum=std::max(maximum,chunk->geometry->maxHeightChange);}
            qInfo()<<"Tianditu terrain:"<<"view"<<ground->Longitude()<<ground->Latitude()<<"tiles"<<ground->TerrainCount()
                   <<"samples"<<changed<<"max height change"<<maximum<<"imagery tiles"<<ground->ImageryCount();
        }
        PruneTerrainCache(render, *result);
    }
    render.pending.reset();
    render.restoredNode={};render.restoredSurface.reset();
}

void WorldRenderer::UpdateLocalTerrain(vsg::Viewer* viewer, bool defaultEarthVisible, double frameSeconds)
{
    if(m_projectTerrain) return;
    const auto frame=viewer?viewer->getFrameStamp():nullptr;
    if(m_localTerrainRender && frame && !viewer->recordAndSubmitTasks.empty())
        MaintainTerrainBudget(*m_localTerrainRender,viewer->recordAndSubmitTasks.front()->device,frame->frameCount,
            m_localTerrainApplied,m_terrainSwitch && m_terrainSwitch->children.size()>1?m_terrainSwitch->children[1].node.get():nullptr);
    // Before the first present only queue the local base. Keep network access,
    // result consumption and incremental GPU submissions on their normal frames.
    const bool presented=frame && frame->frameCount>0;
    if(m_tiandituTiles && presented) m_tiandituTiles->Start();
    const auto hide=[&]
    {
        if(m_terrainAttempted && m_localTerrainWorker) m_localTerrainWorker->Cancel();
        m_terrainAttempted=false;m_localTerrainRequestedNative.reset();m_tiandituGround.reset();
        m_localTerrainPrefetch=-1;
        if(m_localTerrainRender)
        {
            m_localTerrainRender->pending.reset();m_localTerrainRender->workerPending=false;
            m_localTerrainRender->restoredNode={};m_localTerrainRender->restoredSurface.reset();
            m_localTerrainRender->previousPose.reset();
            m_localTerrainRender->reuseRegion.reset();
        }
        m_terrainView.reset();
        SetLocalTerrainActive(false);
        if(m_terrainSwitch) m_terrainSwitch->setSingleChildOn(0);
    };
    if(!m_terrainSwitch || !defaultEarthVisible || !viewer || !m_view.camera->viewMatrix
        || m_view.camera->projectionMatrix.cast<vsg::Orthographic>()) {hide();return;}
    const auto inverseView=vsg::inverse(m_view.camera->viewMatrix->transform());
    const vsg::dvec3 eye(inverseView[3][0],inverseView[3][1],inverseView[3][2]);
    double longitude=0,latitude=0,height=0;
    GeoMath::EcefToGeodetic(eye,longitude,latitude,height);
    if(height>35000.0 || std::abs(latitude)>=60.0) {hide();return;}
    if(!m_localTerrainWorker) m_localTerrainWorker=std::make_shared<LocalTerrainWorker>();
    if(!m_localTerrainRender) m_localTerrainRender=std::make_shared<LocalTerrainRenderState>();
    auto& render=*m_localTerrainRender;
    double oldGround=GroundHeightAt(longitude,latitude);
    if(!std::isfinite(oldGround)) oldGround=0.0;
    const bool sameAnchor=std::abs(std::remainder(longitude-m_groundAnchorLon,360.0))<1e-5
        && std::abs(latitude-m_groundAnchorLat)<1e-5;
    if(!sameAnchor) m_groundClearanceAnchor=false;
    if(height<=oldGround+2.1)
    {
        m_groundClearanceAnchor=true;m_groundAnchorLon=longitude;m_groundAnchorLat=latitude;
    }
    else if(height>oldGround+7.0) m_groundClearanceAnchor=false;
    const double clearance=m_groundClearanceAnchor?2.0:std::max(2.0,height-oldGround);
    constexpr double tileDegrees=5.625;
    const int nearestX=(static_cast<int>(std::floor((longitude+180.0)/tileDegrees+0.5))+64)%64;
    const int nearestY=static_cast<int>(std::floor((latitude+90.0)/tileDegrees+0.5));
    const int locationKey=nearestY*64+nearestX;
    const int previousTileX=m_terrainTileX,previousTileY=m_terrainTileY;
    // Retain an anchor through ordinary nearest-tile boundaries. The same
    // canonical cell remembers its first usable anchor on later return visits.
    bool retain=m_terrainAttempted
        && std::abs(std::remainder(longitude-(-180.0+m_terrainTileX*tileDegrees),360.0))<4.0
        && std::abs(latitude-(-90.0+m_terrainTileY*tileDegrees))<4.0;
    if(!retain)
    {
        const auto found=m_localTerrainAnchors.find(locationKey);
        const bool reusable=found!=m_localTerrainAnchors.end()
            && std::abs(std::remainder(longitude-(-180.0+found->second.first*tileDegrees),360.0))<4.0
            && std::abs(latitude-(-90.0+found->second.second*tileDegrees))<4.0;
        m_terrainTileX=reusable?found->second.first:nearestX;
        m_terrainTileY=reusable?found->second.second:nearestY;
    }
    m_localTerrainAnchors[locationKey]={m_terrainTileX,m_terrainTileY};
    if(m_localTerrainAnchors.size()>64) m_localTerrainAnchors.erase(m_localTerrainAnchors.begin());
    ReceiveTerrainResult(presented,frame?frame->frameCount:0,longitude,latitude,height);
    const auto perspective=m_view.camera->projectionMatrix.cast<vsg::Perspective>();
    const auto viewport=m_view.camera->getViewport();
    const int pixels=std::max(1,static_cast<int>(viewport.height));
    const double vfov=perspective?vsg::radians(perspective->fieldOfViewY):vsg::radians(30.0);
    const auto forward=-vsg::normalize(vsg::dvec3(inverseView[2][0],inverseView[2][1],inverseView[2][2]));
    const auto right=vsg::normalize(vsg::dvec3(inverseView[0][0],inverseView[0][1],inverseView[0][2]));
    const auto up=vsg::normalize(vsg::dvec3(inverseView[1][0],inverseView[1][1],inverseView[1][2]));
    const auto projection=m_view.camera->projectionMatrix->transform();
    const LocalTerrainRenderState::ViewPose pose{eye,forward,up,projection,viewport.width,viewport.height,
        static_cast<int>(m_view.type),m_appliedImagery};
    constexpr double reuseDistance=1.0;
    const double reuseCosine=std::cos(5.0*VMapConstants::DegToRad);
    if(presented && m_tiandituEnabled)
    {
        const auto levels=TiandituGround::Levels(clearance,latitude,vfov,pixels,m_imageLod,m_heightLod);
        if(!m_terrainView) m_terrainView=std::make_shared<TerrainViewState>();
        auto& selection=*m_terrainView;
        // Match the returning camera before consulting another orientation's
        // currently displayed mesh, whose focus and outer LOD may differ.
        LocalTerrainRenderState::Resident* cached=nullptr;
        const bool poseChanged=!render.previousPose || !render.previousPose->Matches(pose);
        render.previousPose=pose;
        // Restore once on entering a completed view's neighbourhood. Retain a
        // wider exit margin so mouse jitter cannot repeatedly cancel refinement.
        if(render.reuseRegion && !render.reuseRegion->Matches(pose,2.0,std::cos(8.0*VMapConstants::DegToRad)))
            render.reuseRegion.reset();
        if(poseChanged)
            for(int pass=0;pass<2 && !cached;++pass)
            {
                if(pass==1 && render.reuseRegion) break;
                for(auto it=render.recent.rbegin();it!=render.recent.rend();++it)
                    if((pass==0?it->pose.Matches(pose):it->pose.Matches(pose,reuseDistance,reuseCosine))
                        && (!render.reuseRegion || !it->pose.Matches(*render.reuseRegion))
                        && it->request->Ready() && it->result->base->tileX==m_terrainTileX
                        && it->result->base->tileY==m_terrainTileY && it->result->base->Covers(longitude,latitude,height)
                        && std::isfinite(it->surface->HeightAt(longitude,latitude)))
                    {cached=&*it;break;}
            }
        if(!cached)
            selection.Select(eye,forward,right,up,1.0/std::abs(projection[0][0]),1.0/std::abs(projection[1][1]),
                vfov,pixels,frameSeconds,longitude,latitude,levels.first,levels.second,m_imageLod,
                m_localTerrainActive && m_localTerrainApplied && m_localTerrainApplied->base->Covers(longitude,latitude,height)?m_terrainSurface:nullptr);
        const int imageLevel=cached?cached->request->ImageLevel():(selection.valid?selection.imageLevel:m_imageLod);
        const bool changed=imageLevel!=m_imageLod || levels.second!=m_heightLod;
        const bool needsRequest=cached || (selection.valid && (changed || !m_tiandituGround
            || !m_tiandituGround->Covers(longitude,latitude,selection.view)));
        // Finish one progressive version before accepting a new focus. During
        // sustained rotation this guarantees visible progress instead of an
        // endless sequence of cancelled CPU jobs/GPU partial submissions.
        const bool submitting=render.pending && render.pending->native && m_tiandituGround
            && m_tiandituGround->Owns(render.pending->native);
        const double requestAge=frameSeconds-selection.requestTime;
        const bool working=render.workerPending && m_localTerrainRequestedNative && m_tiandituGround
            && m_tiandituGround->Owns(m_localTerrainRequestedNative);
        const bool settled=frameSeconds-selection.motionTime>=0.08;
        if(needsRequest && (cached || selection.urgent || settled || (!submitting && !working))
            && (cached || !m_tiandituGround || selection.urgent || settled || requestAge>=0.35))
        {
            // Once this focus is accepted, retire any old native CPU/GPU work.
            // Its last displayed mesh remains usable until the new generation
            // atomically replaces both drawing and collision. Never cancel the
            // initial local base just because the first native focus arrives.
            if(working || submitting)
            {
                m_localTerrainWorker->Cancel();render.workerPending=false;render.pending.reset();
                m_localTerrainRequestedNative.reset();
            }
            m_imageLod=imageLevel;m_heightLod=cached?cached->request->TerrainLevel():levels.second;
            std::shared_ptr<TiandituGround> restored;
            if(cached)
            {
                restored=cached->request;
                render.reuseRegion=cached->pose;
                m_localTerrainWorker->Cancel();render.workerPending=false;
                m_localTerrainGeneration=cached->result->generation;m_localTerrainRequestedNative=cached->result->native;
                // This group already owns compiled textures and geometry.
                // Carry it directly to the same atomic mesh/collision swap.
                render.pending=cached->result;render.restoredNode=cached->node;render.restoredSurface=cached->surface;
                render.nodes.clear();render.surfaces.clear();render.next=cached->result->chunks.size();
                const auto& focus=restored->View();
                const double ground=cached->surface->HeightAt(focus.fineLon,focus.fineLat);
                if(std::isfinite(ground)) selection.focusDistance=vsg::length(GeoMath::GeodeticToEcef(focus.fineLon,focus.fineLat,ground)-eye);
                if(m_view.diagnostics)
                    qInfo().noquote().nospace()<<"Tianditu reuse: frame "<<frame->frameCount
                        <<" fine "<<QString::number(focus.fineLon,'f',8)<<" "<<QString::number(focus.fineLat,'f',8)
                        <<" level "<<cached->result->native->EffectiveImageLevel()<<" tiles "<<cached->result->native->ImageryCount();
            }
            m_tiandituGround=restored?restored:TiandituGround::Request(m_tiandituTiles,longitude,latitude,
                m_appliedImagery,m_imageLod,m_heightLod,selection.view,m_appliedTiandituGround,
                m_tiandituGround?m_tiandituGround->Snapshot():nullptr);
            selection.requestTime=frameSeconds;
            selection.urgent=false;
            qInfo()<<"Tianditu LOD:"<<"frame"<<frame->frameCount<<"selected image"<<m_imageLod<<"terrain"<<m_heightLod
                   <<"clearance"<<clearance<<"view"<<longitude<<latitude<<"viewport"<<viewport.width<<viewport.height;
            if(m_view.diagnostics)
            {
                const auto& focus=m_tiandituGround->View();
                qInfo().noquote().nospace()<<"Tianditu focus: frame "<<frame->frameCount<<" eye "<<QString::number(longitude,'f',8)<<" "<<QString::number(latitude,'f',8)
                    <<" fine "<<QString::number(focus.fineLon,'f',8)<<" "<<QString::number(focus.fineLat,'f',8)<<" level "<<m_imageLod
                    <<" coarse "<<QString::number(focus.coarseLon,'f',8)<<" "<<QString::number(focus.coarseLat,'f',8)
                    <<" level "<<focus.coarseLevel<<" hits "<<selection.hits
                    <<" distance "<<selection.focusDistance<<" vfov "<<vfov<<" pixels "<<pixels;
            }
        }
    }
    const auto native=m_tiandituGround?m_tiandituGround->Snapshot():nullptr;
    // Do not let an image-less/parent-only progressive upload block the first
    // real centre image. Supersede it once for better centre resolution; outer
    // arrivals at the same resolution finish the current upload and coalesce.
    const bool centreUpgrade=native && m_localTerrainRequestedNative &&
        m_tiandituGround->Owns(m_localTerrainRequestedNative) &&
        native->EffectiveImageLevel()>m_localTerrainRequestedNative->EffectiveImageLevel();
    if(centreUpgrade && (render.workerPending || (render.pending && render.pending->native)))
    {
        if(m_view.diagnostics)
            qInfo()<<"Tianditu centre upgrade:"<<"frame"<<frame->frameCount
                <<"from"<<m_localTerrainRequestedNative->EffectiveImageLevel()<<"to"<<native->EffectiveImageLevel()
                <<"worker"<<render.workerPending<<"submission"<<bool(render.pending);
        m_localTerrainWorker->Cancel();render.workerPending=false;render.pending.reset();
    }
    const bool baseChanged=!m_terrainAttempted || previousTileX!=m_terrainTileX || previousTileY!=m_terrainTileY;
    if(baseChanged || (native && native!=m_localTerrainRequestedNative && !render.pending && !render.workerPending))
    {
        m_terrainAttempted=true;m_localTerrainRequestedNative=native;
        const bool data=native && (native->TerrainCount()>0 || native->ImageryCount()>0);
        if(baseChanged || data)
        {
            m_localTerrainGeneration=m_localTerrainWorker->Request(m_defaultImageryDir,m_appliedImagery,
                m_terrainTileX,m_terrainTileY,data?native:nullptr);
            render.workerPending=true;
            if(m_view.diagnostics)
                qInfo()<<"Tianditu refinement request:"<<"frame"<<frame->frameCount<<"generation"<<m_localTerrainGeneration
                    <<"centre"<<(data?native->EffectiveImageLevel():0)<<"terrain"<<(data?native->EffectiveTerrainLevel():0)
                    <<"images"<<(data?native->ImageryCount():0)<<"complete"<<(data?native->Ready():false);
        }
        else
            qInfo()<<"Tianditu terrain:"<<"view"<<longitude<<latitude<<"tiles 0 imagery tiles 0; retaining local fallback";
    }
    if(!presented) return;
    // Prefetch one neighbouring immutable base while the worker is otherwise
    // idle. A new visible request always takes priority and cancels that work.
    const double offX=std::remainder(longitude-(-180.0+m_terrainTileX*tileDegrees),360.0);
    const double offY=latitude-(-90.0+m_terrainTileY*tileDegrees);
    if(std::abs(offX)>2.5 || std::abs(offY)>2.5)
    {
        const int x=(m_terrainTileX+(std::abs(offX)>2.5?(offX>0?1:-1):0)+64)%64;
        const int y=std::clamp(m_terrainTileY+(std::abs(offY)>2.5?(offY>0?1:-1):0),3,29);
        const int key=y*64+x;
        if(key!=m_localTerrainPrefetch) {m_localTerrainPrefetch=key;m_localTerrainWorker->Prefetch(x,y);}
    }
    if(render.pending && (render.pending->base->tileX!=m_terrainTileX || render.pending->base->tileY!=m_terrainTileY
        || (render.pending->native && (!m_tiandituGround || !m_tiandituGround->Owns(render.pending->native)))))
    {render.pending.reset();render.restoredNode={};render.restoredSurface.reset();}
    if(SubmitTerrainFrame(viewer,frame->frameCount))
    {
        TerrainFrame application{longitude,latitude,height,oldGround,sameAnchor,pose,frame->frameCount};
        ApplyTerrainResult(application);
    }
    const bool usable=m_localTerrainApplied && m_terrainSurface && m_terrainSwitch->children.size()>1
        && m_localTerrainApplied->base->Covers(longitude,latitude,height);
    SetLocalTerrainActive(usable);m_terrainSwitch->setSingleChildOn(usable?1:0);
}
void WorldRenderer::SetLocalTerrainActive(bool active)
{
    m_localTerrainActive = active;
    if(!m_tiandituEnabled || !m_worldNode || active == m_backgroundTerrainThrottled) return;
    // Tileset updates and camera selection both run on the renderer thread.
    // Keep the hidden global mesh at its root rather than refining imagery
    // behind the local terrain; restore the actual original setting on exit.
    for(const auto& node : m_worldNode->tilesetNodes())
    {
        auto* tilesetNode = dynamic_cast<vsgCs::TilesetNode*>(node.get());
        if(!tilesetNode || !tilesetNode->getTileset()) continue;
        auto& options = tilesetNode->getTileset()->getOptions();
        if(active) m_backgroundTerrainSse = options.maximumScreenSpaceError;
        // An eye inside the root bound uses a 1e-7 m SSE denominator in
        // Cesium, so use a value exceeding even that finite projected error.
        constexpr double coarseSse = 1.0e30;
        options.maximumScreenSpaceError = active ? coarseSse : m_backgroundTerrainSse;
        // Cesium derives raster target pixels from geometry SSE. Scale raster
        // SSE by the same ratio to preserve coarse-root imagery resolution;
        // changing geometry SSE alone would request excessively detailed root
        // imagery. Both level selection reads run on the renderer thread.
        if(active) m_backgroundOverlaySse.clear();
        size_t index = 0;
        for(const auto& overlay : tilesetNode->getTileset()->getOverlays())
        {
            auto& raster = overlay->getOptions();
            if(active)
            {
                m_backgroundOverlaySse.push_back(raster.maximumScreenSpaceError);
                raster.maximumScreenSpaceError *= coarseSse / m_backgroundTerrainSse;
            }
            else if(index < m_backgroundOverlaySse.size())
                raster.maximumScreenSpaceError = m_backgroundOverlaySse[index];
            ++index;
        }
        if(!active) m_backgroundOverlaySse.clear();
        m_backgroundTerrainThrottled = active;
        qInfo() << "Tianditu background:" << (active ? "coarse" : "restored")
                << "SSE" << options.maximumScreenSpaceError;
        break;
    }
}

double WorldRenderer::GroundHeightAt(double longitude, double latitude) const
{
    if(m_projectTerrain) return m_projectTerrain->Height(longitude, latitude);
    if(m_localTerrainActive && m_terrainSurface)
    {
        const double height = m_terrainSurface->HeightAt(longitude, latitude);
        if(std::isfinite(height)) return height;
    }
    return m_globalTerrainSurface ? EarthSurfaceHeightAt(longitude, latitude) : 0.0;
}

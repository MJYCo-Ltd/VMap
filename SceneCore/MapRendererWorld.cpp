#include "MapRendererInternal.h"
#include "ResourcePaths.h"
#include "RenderPipeline.h"
#include "RenderData.h"
#include "TiandituTiles.h"
#include "TiandituGround.h"
#include "TiandituOverlay.h"
#include "LocalTerrain.h"
#include <Cesium3DTilesSelection/RasterOverlayCollection.h>
#include <CesiumRasterOverlays/RasterOverlay.h>
#include <vsgCs/CesiumGltfBuilder.h>
#include <vsgCs/LoadGltfResult.h>

struct LocalTerrainRenderState
{
    struct Geometry
    {
        std::shared_ptr<const LocalTerrainGeometry> source;
        vsg::ref_ptr<vsg::vec3Array> vertices, normals;
        vsg::ref_ptr<vsg::vec2Array> localUv;
        vsg::ref_ptr<vsg::vec4Array> colors;
        std::shared_ptr<TerrainSurfaceGrid> surface;
    };
    struct Chunk
    {
        std::shared_ptr<const LocalTerrainChunk> source;
        vsg::ref_ptr<vsg::Node> node;
        std::shared_ptr<TerrainSurfaceGrid> surface;
    };
    std::shared_ptr<const LocalTerrainBase> base;
    std::shared_ptr<TiandituGround> native;
    vsg::ref_ptr<vsg::Builder> builder;
    std::array<vsg::ref_ptr<vsg::StateGroup>,3> states;
    std::unordered_map<const LocalTerrainGeometry*,std::shared_ptr<Geometry>> geometries;
    std::unordered_map<const LocalTerrainChunk*,Chunk> chunks;
    std::shared_ptr<const LocalTerrainResult> pending;
    std::vector<vsg::ref_ptr<vsg::Node>> nodes;
    std::vector<std::shared_ptr<TerrainSurfaceGrid>> surfaces;
    size_t next{};
    uint64_t submittedFrame{~uint64_t{0}};
};

namespace MapRendererDetail
{
// The installed TilesetNode records the selection without checking whether a
// newly upsampled tile has finished prepareInMainThread/attachTileData. Multiple
// raster projections can leave its tile StateGroup empty for an update. Keep
// Cesium's full LOD selection, but never record a model without tile set 2.
class ReadyEarthTileset : public vsg::Inherit<vsgCs::TilesetNode, ReadyEarthTileset>
{
public:
    ReadyEarthTileset(const vsgCs::DeviceFeatures& features, const vsgCs::TilesetSource& source,
        const Cesium3DTilesSelection::TilesetOptions& options, const vsg::ref_ptr<vsg::Options>& vsgOptions,
        bool diagnostics)
        : Inherit(features, source, options, vsgOptions), m_diagnostics(diagnostics) {}
    using vsgCs::TilesetNode::traverse;

    void traverse(vsg::RecordTraversal& visitor) const override
    {
        if(!_viewUpdateResult) return;
        int reason = 0;
        const char* missing = "none";
        const auto ready = [&](const Cesium3DTilesSelection::Tile* tile) -> vsg::ref_ptr<vsg::Node>
        {
            if(!tile || tile->getState() != Cesium3DTilesSelection::TileLoadState::Done)
            { reason = 1; missing = "not-Done"; return {}; }
            const auto* content = tile->getContent().getRenderContent();
            if(!content || !content->getRenderResources())
            { reason = 2; missing = "render-resources"; return {}; }
            const auto* resources = static_cast<const vsgCs::RenderResources*>(content->getRenderResources());
            if(!resources->model) { reason = 3; missing = "model"; return {}; }
            const auto state = vsgCs::CesiumGltfBuilder::getTileStateGroup(resources->model);
            if(!state || state->stateCommands.empty())
            { reason = 4; missing = "tile-state-command"; return {}; }
            const auto binding = state->stateCommands.front().cast<vsg::BindDescriptorSet>();
            constexpr uint32_t tileDescriptorSet = 2;
            // Done follows vsgCs prepareInMainThread/miniCompile. vk() itself
            // dereferences a private implementation and is not a safe probe
            // for an unprepared layout or descriptor in this VSG version.
            if(!binding || binding->firstSet != tileDescriptorSet || !binding->layout || !binding->descriptorSet)
            { reason = 5; missing = "tile-descriptor-set-2"; return {}; }
            return resources->model;
        };
        const Cesium3DTilesSelection::Tile* invalid = nullptr;
        for(const auto& tile : _viewUpdateResult->tilesToRenderThisFrame)
            if(tile->getContent().isRenderContent() && !ready(tile.get()))
            { invalid = tile.get(); break; }
        if(!invalid)
            for(const auto& tile : _viewUpdateResult->tilesFadingOut)
            {
                const auto* content = tile->getContent().getRenderContent();
                if(content && content->getLodTransitionFadePercentage() < 1.0f && !ready(tile.get()))
                { invalid = tile.get(); break; }
            }
        const bool fallback = invalid != nullptr;
        const bool changed = m_fallback.exchange(fallback, std::memory_order_relaxed) != fallback;
        if(!fallback)
        {
            if(changed && m_diagnostics) qInfo() << "Tianditu tile guard: refined selection ready";
            vsgCs::TilesetNode::traverse(visitor);
            return;
        }
        const int failureReason = reason;
        const char* failure = missing;
        vsg::ref_ptr<vsg::Node> root;
        const Cesium3DTilesSelection::Tile* rootTile = nullptr;
        // The tileset root may be an external wrapper. Climb the selected
        // tile's parent chain and choose the highest ready drawable ancestor.
        for(auto* parent = invalid->getParent(); parent; parent = parent->getParent())
            if(parent->getContent().isRenderContent())
                if(auto model = ready(parent)) { root = model; rootTile = parent; }
        if(!root && _tileset)
        {
            const auto* candidate = _tileset->getRootTile();
            while(candidate && !candidate->getContent().isRenderContent() && candidate->getChildren().size() == 1)
                candidate = &candidate->getChildren().front();
            if(candidate && candidate->getContent().isRenderContent())
            {
                root = ready(candidate);
                if(root) rootTile = candidate;
            }
        }
        const int signature = failureReason + 16 * static_cast<int>(invalid->getState()) + (root ? 256 : 0);
        const bool diagnosticChanged = m_lastFailure.exchange(signature, std::memory_order_relaxed) != signature;
        if(m_diagnostics && (changed || diagnosticChanged))
            qInfo() << "Tianditu tile guard:" << "frame" << (visitor.getFrameStamp() ? visitor.getFrameStamp()->frameCount : 0)
                    << "missing" << failure << "state" << static_cast<int>(invalid->getState())
                    << "render-content" << invalid->getContent().isRenderContent()
                    << "id-type" << invalid->getTileID().index()
                    << "tile" << QString::fromStdString(Cesium3DTilesSelection::TileIdUtilities::createTileIdString(invalid->getTileID()))
                    << "root fallback" << static_cast<bool>(root)
                    << "fallback tile" << (rootTile ? QString::fromStdString(Cesium3DTilesSelection::TileIdUtilities::createTileIdString(rootTile->getTileID())) : QString());
        // Use one complete root rather than partially drawing children with
        // missing descriptors or drawing overlapping parent/child surfaces.
        if(root) root->accept(visitor);
    }

private:
    mutable std::atomic<bool> m_fallback{false};
    mutable std::atomic<int> m_lastFailure{-1};
    const bool m_diagnostics;
};

std::string ToFileUrl(const std::string& path)
{
    std::string normalized = QFileInfo(QString::fromStdString(path)).absoluteFilePath().toStdString();
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    if(normalized.rfind("file:", 0) == 0)
    {
        return normalized;
    }
    if(normalized.size() >= 2 && normalized[1] == ':')
    {
        return "file:///" + normalized;
    }
    return "file://" + normalized;
}

int HighestImageryZoom(const std::string& imageryDir)
{
    int maxZoom = -1;
    const QDir root(QString::fromStdString(imageryDir));
    const auto zooms = root.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for(const auto& name : zooms)
    {
        bool ok = false;
        const int zoom = name.toInt(&ok);
        if(ok && zoom > maxZoom)
        {
            maxZoom = zoom;
        }
    }
    return maxZoom;
}

void EnsureTmsDescriptor(const std::string& imageryDir)
{
    const int maxZoom = HighestImageryZoom(imageryDir);
    if(maxZoom < 0)
    {
        return;
    }

    const QString tilemap = QString::fromStdString(imageryDir + "/tilemapresource.xml");
    QFile file(tilemap);
    if(!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
    {
        return;
    }

    QTextStream out(&file);
    out << "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        << "<TileMap version=\"1.0.0\" tilemapservice=\"http://tms.osgeo.org/1.0.0\">\n"
        << "  <Title>earth-image</Title>\n"
        << "  <SRS>EPSG:4326</SRS>\n"
        << "  <BoundingBox minx=\"-180\" miny=\"-90\" maxx=\"180\" maxy=\"90\"/>\n"
        << "  <Origin x=\"-180\" y=\"-90\"/>\n"
        << "  <TileFormat width=\"256\" height=\"256\" mime-type=\"image/jpeg\" extension=\"jpg\"/>\n"
        << "  <TileSets profile=\"global-geodetic\">\n";
    for(int zoom = 0; zoom <= maxZoom; ++zoom)
    {
        out << "    <TileSet href=\"" << zoom << "\" order=\"" << zoom << "\"/>\n";
    }
    out << "  </TileSets>\n"
        << "</TileMap>\n";
}

bool TileExists(const QString& root, int zoom, int x, int y)
{
    return QFileInfo::exists(root + QString("/%1/%2/%3.jpg").arg(zoom).arg(x).arg(y));
}

int HighestCompleteZoom(const QString& root, int maxZoom)
{
    for(int zoom = maxZoom; zoom >= 0; --zoom)
    {
        const int tilesX = 1 << (zoom + 1);
        const int tilesY = 1 << zoom;
        bool complete = true;
        for(int x = 0; x < tilesX && complete; ++x)
        {
            for(int y = 0; y < tilesY; ++y)
            {
                if(!TileExists(root, zoom, x, y))
                {
                    complete = false;
                    break;
                }
            }
        }
        if(complete)
        {
            return zoom;
        }
    }
    return -1;
}

vsg::ref_ptr<vsg::Data> MosaicImagery(const std::string& imageryDir)
{
    const QString root = QString::fromStdString(imageryDir);
    QImage canvas;
    const int zoom = HighestCompleteZoom(root, 3);
    if(zoom >= 0)
    {
        const int tilesX = 1 << (zoom + 1);
        const int tilesY = 1 << zoom;
        canvas = QImage(tilesX * 256, tilesY * 256, QImage::Format_RGBA8888);
        canvas.fill(QColor(20, 60, 120));
        QPainter painter(&canvas);
        for(int x = 0; x < tilesX; ++x)
        {
            for(int y = 0; y < tilesY; ++y)
            {
                QImage tile;
                tile.load(root + QString("/%1/%2/%3.jpg").arg(zoom).arg(x).arg(y));
                if(tile.isNull())
                {
                    continue;
                }
                const int destY = (tilesY - 1 - y) * 256;
                painter.drawImage(QRect(x * 256, destY, 256, 256), tile);
            }
        }
        painter.end();
    }
    else
    {
        canvas = QImage(512, 256, QImage::Format_RGBA8888);
        canvas.fill(QColor(20, 60, 120));
    }

    return ConvertRgbaImage(canvas, VK_FORMAT_R8G8B8A8_UNORM, false, true);
}

vsg::ref_ptr<vsg::Node> CreateTexturedGlobe(const std::string& imageryDir)
{
    auto image = MosaicImagery(imageryDir);
    auto builder = CreatePbrBuilder();
    builder->shaderSet = ModelIbl::EarthSurfaceShaderSet();
    vsg::StateInfo state;
    InitPbrState(state);
    state.image = image;
    state.two_sided = true;

    const int stacks = 64;
    const int slices = 128;
    const uint32_t vertexCount = static_cast<uint32_t>((stacks + 1) * (slices + 1));
    auto vertices = vsg::vec3Array::create(vertexCount);
    auto normals = vsg::vec3Array::create(vertexCount);
    auto texcoords = vsg::vec2Array::create(vertexCount);
    auto colors = vsg::vec4Array::create(vertexCount);
    uint32_t cursor = 0;
    for(int y = 0; y <= stacks; ++y)
    {
        const double v = static_cast<double>(y) / stacks;
        const double lat = 90.0 - v * 180.0;
        for(int x = 0; x <= slices; ++x)
        {
            const double u = static_cast<double>(x) / slices;
            const double lon = -180.0 + u * 360.0;
            const auto p = GeoMath::GeodeticToEcef(lon, lat, 0.0);
            const auto n = vsg::normalize(p);
            (*vertices)[cursor] = vsg::vec3(static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z));
            (*normals)[cursor] = vsg::vec3(static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z));
            (*texcoords)[cursor] = vsg::vec2(static_cast<float>(u), static_cast<float>(v));
            (*colors)[cursor] = vsg::vec4(1.0f, 1.0f, 1.0f, 1.0f);
            ++cursor;
        }
    }

    auto indices = vsg::uintArray::create(static_cast<uint32_t>(stacks * slices * 6));
    uint32_t indexCursor = 0;
    for(int y = 0; y < stacks; ++y)
    {
        for(int x = 0; x < slices; ++x)
        {
            const uint32_t i0 = static_cast<uint32_t>(y * (slices + 1) + x);
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + static_cast<uint32_t>(slices + 1);
            const uint32_t i3 = i2 + 1;
            (*indices)[indexCursor++] = i0;
            (*indices)[indexCursor++] = i1;
            (*indices)[indexCursor++] = i2;
            (*indices)[indexCursor++] = i1;
            (*indices)[indexCursor++] = i3;
            (*indices)[indexCursor++] = i2;
        }
    }

    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;

    auto group = builder->createStateGroup(state);
    group->addChild(draw);
    ApplyPbrMaterial(group, SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.0f, 0.92f, false);
    return group;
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
        const uint32_t count=static_cast<uint32_t>(cpu.vertices.size());
        geometry->vertices=vsg::vec3Array::create(count);
        geometry->normals=vsg::vec3Array::create(count);
        geometry->localUv=vsg::vec2Array::create(count);
        geometry->colors=vsg::vec4Array::create(count,vsg::vec4(1,1,1,1));
        std::copy(cpu.vertices.begin(),cpu.vertices.end(),geometry->vertices->begin());
        std::copy(cpu.normals.begin(),cpu.normals.end(),geometry->normals->begin());
        std::copy(cpu.localUv.begin(),cpu.localUv.end(),geometry->localUv->begin());
        geometry->surface=std::make_shared<TerrainSurfaceGrid>();
        geometry->surface->west=cpu.west;geometry->surface->north=cpu.north;
        geometry->surface->xAxis=cpu.x;geometry->surface->yAxis=cpu.y;geometry->surface->vertices=geometry->vertices;
        render.geometries.emplace(source->geometry.get(),geometry);
    }
    const auto& materialBinding=render.builder->shaderSet->getDescriptorBinding("material");
    std::array<vsg::ref_ptr<vsg::vec2Array>,3> uv{geometry->localUv,{},{}};
    const std::vector<vsg::vec2>* coordinates[2]={&source->fineUv,&source->coarseUv};
    for(int i=0;i<2;++i)
        if(!coordinates[i]->empty())
        {
            uv[i+1]=vsg::vec2Array::create(static_cast<uint32_t>(coordinates[i]->size()));
            std::copy(coordinates[i]->begin(),coordinates[i]->end(),uv[i+1]->begin());
        }
    auto node=vsg::Group::create();
    for(int part=0;part<6;++part)
    {
        if(source->indices[part].empty()) continue;
        const int image=part/2;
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
        auto indices=vsg::uintArray::create(static_cast<uint32_t>(source->indices[part].size()));
        std::copy(source->indices[part].begin(),source->indices[part].end(),indices->begin());
        auto draw=vsg::VertexIndexDraw::create();
        draw->assignArrays({geometry->vertices,geometry->normals,uv[image],geometry->colors});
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
    for(const auto& chunk:result.base->chunks) {keepChunks.insert(chunk.get());keepGeometry.insert(chunk->geometry.get());}
    for(const auto& chunk:result.chunks) {keepChunks.insert(chunk.get());keepGeometry.insert(chunk->geometry.get());}
    for(auto it=render.chunks.begin();it!=render.chunks.end();) if(!keepChunks.count(it->first)) it=render.chunks.erase(it);else ++it;
    for(auto it=render.geometries.begin();it!=render.geometries.end();) if(!keepGeometry.count(it->first)) it=render.geometries.erase(it);else ++it;
}

void BeginTerrainSubmission(LocalTerrainRenderState& render,const std::shared_ptr<const LocalTerrainResult>& result)
{
    if(!render.builder)
    {
        render.builder=CreatePbrBuilder();render.builder->shaderSet=ModelIbl::EarthSurfaceShaderSet();
    }
    const bool baseChanged=render.base!=result->base;
    if(baseChanged)
    {
        render.base=result->base;render.chunks.clear();render.geometries.clear();
        vsg::StateInfo state;InitPbrState(state);
        if(!result->base->image.isNull()) state.image=CreateRgbaTexture(result->base->image);
        render.states[0]=render.builder->createStateGroup(state);
    }
    // A fast-moving camera can supersede a partially uploaded focus. Keep
    // only immutable base blocks and the new focus in this upload cache; the
    // currently displayed graph itself retains its live GPU resources.
    PruneTerrainCache(render, *result);
    if(baseChanged || render.native!=result->native)
    {
        render.native=result->native;
        for(int band=0;band<2;++band)
        {
            render.states[band+1]={};
            if(!result->native || result->native->Image(band!=0).isNull()) continue;
            vsg::StateInfo state;InitPbrState(state);
            state.image=ConvertRgbaImage(result->native->Image(band!=0), VK_FORMAT_R8G8B8A8_SRGB);
            render.states[band+1]=render.builder->createStateGroup(state);
        }
    }
    render.pending=result;render.next=0;render.nodes.clear();render.surfaces.clear();
}
}

using namespace MapRendererDetail;

void MapRenderer::RebuildWorld(const MapBusinessState& state, bool imagery)
{
    if(!m_worldGroup)
    {
        m_worldGroup = vsg::Group::create();
    }
    m_worldGroup->children.clear();
    m_worldNode = {};
    m_defaultEarthContent = false;
    m_terrainSwitch = {};
    m_terrainSurface.reset();
    m_localTerrainActive = false;
    m_backgroundTerrainThrottled = false;
    m_backgroundOverlaySse.clear();
    m_globalTerrainSurface = false;
    m_terrainAttempted = false;
    m_tiandituGround.reset();
    m_appliedTiandituGround.reset();
    if(m_localTerrainWorker) m_localTerrainWorker->Cancel();
    m_localTerrainRender.reset();m_localTerrainApplied.reset();m_localTerrainRequestedNative.reset();
    m_localTerrainGeneration=0;m_imageLod=0;m_heightLod=0;m_groundClearanceAnchor=false;
    m_localTerrainPrefetch=-1;
    // CMapImpl stores the resolved built-in directory in its initial state.
    // An explicit different directory remains a user imagery source.
    const auto builtinImagery = QFileInfo(QString::fromStdString(ResourcePaths::ImageryTemplate())).absoluteFilePath();
    const auto selectedImagery = QFileInfo(QString::fromStdString(state.imageryDir)).absoluteFilePath();
    m_tiandituEnabled = state.userMapPath.empty() && (state.imageryDir.empty()
        || QString::compare(QDir::cleanPath(QDir::fromNativeSeparators(selectedImagery)),
            QDir::cleanPath(QDir::fromNativeSeparators(builtinImagery)),
#ifdef Q_OS_WIN
            Qt::CaseInsensitive
#else
            Qt::CaseSensitive
#endif
        ) == 0);

    vsg::ref_ptr<vsg::Node> content;
    if(!state.userMapPath.empty())
    {
        content = BuildUserWorld(state.userMapPath);
    }
    if(!content)
    {
        m_defaultImageryDir = state.imageryDir.empty() ? ResourcePaths::ImageryTemplate() : state.imageryDir;
        content = BuildDefaultWorld(m_defaultImageryDir, imagery);
        m_defaultEarthContent = static_cast<bool>(content);
    }
    if(content)
    {
        if(m_defaultEarthContent)
        {
            m_terrainSwitch = vsg::Switch::create();
            m_terrainSwitch->addChild(true, content);
            m_worldGroup->addChild(m_terrainSwitch);
        }
        else
        {
            m_worldGroup->addChild(content);
        }
    }
    m_worldDraw->children.front().mask = m_defaultEarthContent ? kColorOnlyMask : vsg::MASK_ALL;
    m_worldInitNeeded = static_cast<bool>(m_worldNode);
}

void MapRenderer::UpdateLocalTerrain()
{
    const auto frame=m_viewer?m_viewer->getFrameStamp():nullptr;
    if(m_tiandituTiles && frame && frame->frameCount>0) m_tiandituTiles->Start();
    const auto hide=[&]
    {
        if(m_terrainAttempted && m_localTerrainWorker) m_localTerrainWorker->Cancel();
        m_terrainAttempted=false;m_localTerrainRequestedNative.reset();m_tiandituGround.reset();
        m_localTerrainPrefetch=-1;
        if(m_localTerrainRender) m_localTerrainRender->pending.reset();
        SetLocalTerrainActive(false);
        if(m_terrainSwitch) m_terrainSwitch->setSingleChildOn(0);
    };
    if(!m_terrainSwitch || !m_defaultEarthVisible || !frame || frame->frameCount==0 || !m_camera->viewMatrix
        || m_camera->projectionMatrix.cast<vsg::Orthographic>()) {hide();return;}
    const auto inverseView=vsg::inverse(m_camera->viewMatrix->transform());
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
    if(auto result=m_localTerrainWorker->TakeReady())
    {
        const bool keepRefined=result->base && !result->native && m_localTerrainApplied && m_appliedTiandituGround
            && m_localTerrainApplied->base->tileX==result->base->tileX
            && m_localTerrainApplied->base->tileY==result->base->tileY;
        if(result->generation==m_localTerrainGeneration && result->base
            && result->base->tileX==m_terrainTileX && result->base->tileY==m_terrainTileY
            && result->base->Covers(longitude,latitude,height)
            && (!result->native || result->native==m_tiandituGround) && !keepRefined)
            BeginTerrainSubmission(render,result);
        else if(m_testCamera) qInfo()<<"Tianditu terrain drop:"<<"generation"<<result->generation<<"current"<<m_localTerrainGeneration;
    }
    const auto perspective=m_camera->projectionMatrix.cast<vsg::Perspective>();
    const auto viewport=m_camera->getViewport();
    const int pixels=std::max(1,static_cast<int>(viewport.height));
    const double vfov=perspective?vsg::radians(perspective->fieldOfViewY):vsg::radians(30.0);
    if(m_tiandituEnabled)
    {
        const auto levels=TiandituGround::Levels(clearance,latitude,vfov,pixels,m_imageLod,m_heightLod);
        const bool changed=levels.first!=m_imageLod || levels.second!=m_heightLod;
        const double imageDegrees=360.0/(1<<levels.first);
        const double dx=std::remainder(longitude-m_localPreviousLon,360.0),dy=latitude-m_localPreviousLat;
        const double leadX=std::abs(dx)<imageDegrees?std::clamp(dx*3.0,-imageDegrees*0.25,imageDegrees*0.25):0.0;
        const double leadY=std::abs(dy)<imageDegrees?std::clamp(dy*3.0,-imageDegrees*0.25,imageDegrees*0.25):0.0;
        if(changed || !m_tiandituGround || !m_tiandituGround->Covers(longitude+leadX,latitude+leadY))
        {
            m_imageLod=levels.first;m_heightLod=levels.second;
            m_tiandituGround=TiandituGround::Request(m_tiandituTiles,std::remainder(longitude+leadX,360.0),latitude+leadY,
                m_appliedImagery,m_imageLod,m_heightLod);
            qInfo()<<"Tianditu LOD:"<<"frame"<<frame->frameCount<<"selected image"<<m_imageLod<<"terrain"<<m_heightLod
                   <<"clearance"<<clearance<<"view"<<longitude<<latitude<<"viewport"<<viewport.width<<viewport.height;
        }
    }
    m_localPreviousLon=longitude;m_localPreviousLat=latitude;
    const auto native=m_tiandituGround && m_tiandituGround->Ready()?m_tiandituGround:nullptr;
    const bool baseChanged=!m_terrainAttempted || previousTileX!=m_terrainTileX || previousTileY!=m_terrainTileY;
    if(baseChanged || (native && native!=m_localTerrainRequestedNative))
    {
        m_terrainAttempted=true;m_localTerrainRequestedNative=native;
        const bool data=native && (native->TerrainCount()>0 || native->ImageryCount()>0);
        if(baseChanged || data)
            m_localTerrainGeneration=m_localTerrainWorker->Request(m_defaultImageryDir,m_appliedImagery,
                m_terrainTileX,m_terrainTileY,data?native:nullptr);
        else
            qInfo()<<"Tianditu terrain:"<<"view"<<longitude<<latitude<<"tiles 0 imagery tiles 0; retaining local fallback";
    }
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
        || (render.pending->native && render.pending->native!=m_tiandituGround))) render.pending.reset();
    if(render.pending && render.submittedFrame!=frame->frameCount && m_viewer && m_viewer->compileManager)
    {
        render.submittedFrame=frame->frameCount;
        auto delta=vsg::Group::create();
        std::vector<const LocalTerrainChunk*> fresh;
        size_t vertices=0,newChunks=0;
        while(render.next<render.pending->chunks.size())
        {
            const auto& cpu=render.pending->chunks[render.next];
            auto found=render.chunks.find(cpu.get());
            if(found==render.chunks.end())
            {
                if(newChunks && (vertices+cpu->geometry->vertices.size()>80000 || newChunks>=16)) break;
                auto chunk=CreateLocalTerrainChunk(render,cpu);
                delta->addChild(chunk.node);fresh.push_back(cpu.get());vertices+=cpu->geometry->vertices.size();++newChunks;
                found=render.chunks.emplace(cpu.get(),std::move(chunk)).first;
            }
            render.nodes.push_back(found->second.node);render.surfaces.push_back(found->second.surface);++render.next;
        }
        bool compiled=true;
        if(!fresh.empty())
        {
            ColorOnlyStages colorStages(kColorOnlyMask);
            delta->accept(colorStages);
            const auto result=m_viewer->compileManager->compile(delta,[&](vsg::Context& context)
            {
                const auto view=context.view.ref_ptr();
                return !m_lightingView || !view || view==m_lightingView;
            });
            compiled=result.result==VK_SUCCESS;
            if(compiled) vsg::updateViewer(*m_viewer,result);
            else qWarning()<<"Local terrain GPU submission failed:"<<result.result<<QString::fromStdString(result.message);
        }
        if(!compiled)
        {
            for(const auto* key:fresh) render.chunks.erase(key);
            render.pending.reset();
        }
        else if(render.next==render.pending->chunks.size())
        {
            const auto result=render.pending;
            auto group=vsg::Group::create();group->children.assign(render.nodes.begin(),render.nodes.end());
            auto surface=std::make_shared<TerrainSurfaceGrid>();surface->patches=render.surfaces;
            const double newGround=surface->HeightAt(longitude,latitude);
            if(std::isfinite(newGround) && result->base->Covers(longitude,latitude,height))
            {
                if(m_terrainSwitch->children.size()>1) m_terrainSwitch->children[1].node=group;
                else m_terrainSwitch->addChild(true,group);
                // Mesh and collision surface become visible together, after
                // every changed subtree has compiled successfully.
                m_terrainSurface=surface;m_localTerrainApplied=result;m_appliedTiandituGround=result->native;
                if(m_groundClearanceAnchor && sameAnchor && newGround<oldGround-0.05)
                {
                    if(auto look=m_camera->viewMatrix.cast<vsg::LookAt>())
                    {
                        // Preserve small zoom increments already applied by
                        // the manipulator against the previous displayed mesh.
                        const double correctedHeight=newGround+std::max(2.0001,height-oldGround);
                        const auto lifted=GeoMath::GeodeticToEcef(longitude,latitude,correctedHeight);
                        look->center+=lifted-look->eye;look->eye=lifted;height=correctedHeight;
                    }
                }
                const auto ground=result->native;
                qInfo()<<"Tianditu terrain apply:"<<"frame"<<frame->frameCount<<"generation"<<result->generation
                       <<"view"<<longitude<<latitude<<"request image"<<(ground?ground->ImageLevel():0)<<"terrain"<<(ground?ground->TerrainLevel():0)
                       <<"effective image"<<(ground?ground->EffectiveImageLevel():0)<<"terrain"<<(ground?ground->EffectiveTerrainLevel():0)
                       <<"base cache"<<static_cast<int>(result->baseCacheHit)<<"geometry cache"<<static_cast<int>(result->geometryCacheHit)
                       <<"changed chunks"<<result->rebuiltChunks<<"vertices"<<result->totalVertices;
                if(ground)
                {
                    uint32_t changed=0;double maximum=0;
                    for(const auto& chunk:result->chunks) {changed+=chunk->geometry->changedSamples;maximum=std::max(maximum,chunk->geometry->maxHeightChange);}
                    qInfo()<<"Tianditu terrain:"<<"view"<<ground->Longitude()<<ground->Latitude()<<"tiles"<<ground->TerrainCount()
                           <<"samples"<<changed<<"max height change"<<maximum<<"imagery tiles"<<ground->ImageryCount();
                }
                PruneTerrainCache(render, *result);
            }
            render.pending.reset();
        }
    }
    const bool usable=m_localTerrainApplied && m_terrainSurface && m_terrainSwitch->children.size()>1
        && m_localTerrainApplied->base->Covers(longitude,latitude,height);
    SetLocalTerrainActive(usable);m_terrainSwitch->setSingleChildOn(usable?1:0);
}
void MapRenderer::SetLocalTerrainActive(bool active)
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

double MapRenderer::GroundHeightAt(double longitude, double latitude) const
{
    if(m_localTerrainActive && m_terrainSurface)
    {
        const double height = m_terrainSurface->HeightAt(longitude, latitude);
        if(std::isfinite(height)) return height;
    }
    return m_globalTerrainSurface ? EarthSurfaceHeightAt(longitude, latitude) : 0.0;
}

vsg::ref_ptr<vsg::Node> MapRenderer::BuildDefaultWorld(const std::string& imageryDir, bool imagery)
{
    m_globalTerrainSurface = false;
    if(m_tiandituEnabled) m_tiandituTiles = TiandituTiles::Acquire();
    EnsureTmsDescriptor(imageryDir);
    const std::string ellipsoidDir = GetDataPath() + "Earth/ellipsoid";
    if(!WriteEllipsoidTileset(ellipsoidDir))
    {
        qWarning() << "Earth surface cache could not be written";
        return CreateTexturedGlobe(imagery ? imageryDir : std::string());
    }

    try
    {
        auto env = vsgCs::RuntimeEnvironment::get();
        auto world = vsgCs::WorldNode::create();
        vsgCs::TilesetSource source;
        source.url = ToFileUrl(ellipsoidDir + "/tileset.json");
        Cesium3DTilesSelection::TilesetOptions tileOptions;
        tileOptions.enableOcclusionCulling = false;
        tileOptions.ellipsoid = CesiumGeospatial::Ellipsoid(
            GeoMath::SemiMajorAxis(), GeoMath::SemiMajorAxis(), GeoMath::SemiMinorAxis());
        vsg::ref_ptr<vsgCs::TilesetNode> tileset;
        if(m_tiandituEnabled) tileset = ReadyEarthTileset::create(env->features, source, tileOptions, env->options, m_testCamera);
        else tileset = vsgCs::TilesetNode::create(env->features, source, tileOptions, env->options);
        if(imagery)
        {
            auto overlay = vsgCs::CsTileMapServiceRasterOverlay::create();
            overlay->url = ToFileUrl(imageryDir + "/tilemapresource.xml");
            overlay->bSpecifyZoomLevels = true;
            overlay->minimumLevel = 0;
            overlay->maximumLevel = std::max(0, HighestImageryZoom(imageryDir));
            if(m_tiandituEnabled) overlay->layerNumber = 1;
            overlay->addToTileset(tileset);
            if(m_tiandituEnabled) AddTiandituOverlay(tileset,m_tiandituTiles);
        }
        world->tilesetNodes().push_back(tileset);
        m_worldNode = world;
        m_globalTerrainSurface = true;
        return world;
    }
    catch(const std::exception& ex)
    {
        qWarning() << "Cesium world failed" << ex.what();
        return CreateTexturedGlobe(imagery ? imageryDir : std::string());
    }
    catch(...)
    {
        qWarning() << "Cesium world failed";
        return CreateTexturedGlobe(imagery ? imageryDir : std::string());
    }
}

vsg::ref_ptr<vsg::Node> MapRenderer::BuildUserWorld(const std::string& path)
{
    try
    {
        auto world = vsgCs::WorldNode::create();
        if(path.find(".json") != std::string::npos)
        {
            auto env = vsgCs::RuntimeEnvironment::get();
            vsgCs::TilesetSource source;
            source.url = ToFileUrl(path);
            Cesium3DTilesSelection::TilesetOptions tileOptions;
            tileOptions.ellipsoid = CesiumGeospatial::Ellipsoid(
                GeoMath::SemiMajorAxis(), GeoMath::SemiMajorAxis(), GeoMath::SemiMinorAxis());
            auto tileset = vsgCs::TilesetNode::create(env->features, source, tileOptions, env->options);
            world->tilesetNodes().push_back(tileset);
            m_worldNode = world;
            return world;
        }
    }
    catch(...)
    {
    }

    const auto searchOptions = SceneOptions();
    const auto resolved = vsg::findFile(path, searchOptions);
    const QString source = QString::fromStdString(resolved ? resolved.string() : path);
    auto loaded = vsg::read_cast<vsg::Node>(path, SceneOptions(QFileInfo(source).absolutePath()));
    if(loaded)
    {
        ModelSupport::LogMaterials(*loaded, QString::fromStdString(path), source);
        if(auto instance = ModelSupport::Instantiate(loaded))
        {
            BindModelEnvironment(*instance);
            loaded = instance;
        }
        else
        {
            loaded->setValue(kModelFlags, kModelLoaded);
        }
    }
    return loaded;
}

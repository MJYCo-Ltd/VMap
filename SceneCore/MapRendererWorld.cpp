#include "MapRendererInternal.h"
#include "SceneRuntime.h"
#include "SharedGpuBudget.h"
#include "SceneTileset.h"
#include "ProductIoPolicy.h"
#include "ResourcePaths.h"
#include "RenderPipeline.h"
#include "RenderData.h"
#include "TiandituTiles.h"
#include "TiandituGround.h"
#include "TiandituOverlay.h"
#include "LocalTerrain.h"
#include "TerrainView.h"
#include "TerrainShaderPrepare.h"
#include "ProjectTerrain.h"
#include <Cesium3DTilesSelection/RasterOverlayCollection.h>
#include <CesiumRasterOverlays/RasterOverlay.h>
#include <vsgCs/CesiumGltfBuilder.h>
#include <vsgCs/LoadGltfResult.h>

namespace MapRendererDetail
{
// The installed TilesetNode records the selection without checking whether a
// newly upsampled tile has finished prepareInMainThread/attachTileData. Multiple
// raster projections can leave its tile StateGroup empty for an update. Keep
// Cesium's full LOD selection, but never record a model without tile set 2.
class ReadyEarthTileset : public vsg::Inherit<SceneTileset, ReadyEarthTileset>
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
    QByteArray contents;
    QTextStream out(&contents, QIODevice::WriteOnly);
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
    out.flush();
    QFile existing(tilemap);
    if(existing.open(QIODevice::ReadOnly | QIODevice::Text) && existing.readAll() == contents) return;
    existing.close();
    // The other scene may already be loading the same TMS descriptor.
    ProductIoPolicy::save(tilemap, contents);
}

vsg::ref_ptr<vsg::ShaderSet> EarthShader()
{
    auto& shader = SceneRuntime::Current().earth;
    if(!shader) shader = ModelIbl::EarthSurfaceShaderSet();
    return shader;
}

vsg::ref_ptr<vsg::Node> CreateTexturedGlobe(vsg::ref_ptr<vsg::Data> image = {})
{
    if(!image)
    {
        QImage canvas(1, 1, QImage::Format_RGBA8888);
        canvas.fill(QColor(20, 60, 120));
        image = ConvertRgbaImage(canvas, VK_FORMAT_R8G8B8A8_UNORM, false, true);
    }
    auto builder = CreatePbrBuilder();
    builder->shaderSet = EarthShader();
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

vsg::ref_ptr<vsg::Node> CreateProjectSurface(const ProjectTerrain& terrain)
{
    // All subtraction was performed in double precision by ProjectTerrain.
    // VSG composes this double origin with the view before uploading matrices.
    auto transform = vsg::MatrixTransform::create(vsg::translate(terrain.Origin()));
    const auto& source = terrain.Vertices();
    const auto& triangles = terrain.Indices();
    if(triangles.empty()) return transform;
    auto vertices = vsg::vec3Array::create(source.size());
    auto normals = vsg::vec3Array::create(source.size());
    auto texcoords = vsg::vec2Array::create(source.size());
    auto colors = vsg::vec4Array::create(source.size());
    for(std::size_t i = 0; i < source.size(); ++i)
    {
        (*vertices)[i] = source[i];
        (*normals)[i] = vsg::vec3(0.0f, 0.0f, 0.0f);
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        (*colors)[i] = vsg::vec4(0.52f, 0.57f, 0.44f, 1.0f);
    }
    auto indices = vsg::uintArray::create(triangles.size());
    for(std::size_t i = 0; i < triangles.size(); ++i) (*indices)[i] = triangles[i];
    for(std::size_t i = 0; i < triangles.size(); i += 3)
    {
        const auto a = triangles[i], b = triangles[i + 1], c = triangles[i + 2];
        const auto normal = vsg::cross(source[b] - source[a], source[c] - source[a]);
        (*normals)[a] += normal; (*normals)[b] += normal; (*normals)[c] += normal;
    }
    for(auto& normal : *normals)
        if(vsg::length2(normal) > 0.0f) normal = vsg::normalize(normal);
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    auto group = CreatePbrStateGroup(builder, state);
    if(!group) return transform;
    ApplyPbrMaterial(group, SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.0f, 0.92f, false);
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);
    transform->addChild(group);
    return transform;
}
}

using namespace MapRendererDetail;

void WorldRenderer::Setup()
{
    m_worldGroup = vsg::Group::create();
    m_worldDraw = vsg::Switch::create();
    // The default Earth receives model shadows in the main pass, but is not a
    // shadow caster: redrawing its global/local meshes adds no useful model detail.
    m_worldDraw->addChild(kColorOnlyMask, m_worldGroup);
}

bool WorldRenderer::TakeWorldInitRequest()
{
    const bool needed = m_worldInitNeeded;
    m_worldInitNeeded = false;
    return needed;
}

bool WorldRenderer::Match(const MapBusinessState& state, ModelLoader* models, unsigned& modelBudget)
{
    bool fallbackChanged = false;
    if(m_fallbackWorld && m_appliedImagery && models)
    {
        auto ticket = models->RequestImage(QString::fromStdString(m_defaultImageryDir), ModelLoader::Source::Mosaic);
        const auto status = ticket ? ticket->status.load(std::memory_order_acquire) : ModelLoader::Status::Queued;
        if(ticket != m_fallbackImageTicket || status != m_fallbackImageStatus)
        {
            m_fallbackImageTicket = ticket;
            m_fallbackImageStatus = status;
            if(status == ModelLoader::Status::Ready && m_terrainSwitch)
            {
                m_terrainSwitch->children.clear();
                m_terrainSwitch->addChild(true, CreateTexturedGlobe(ConvertRgbaImage(ticket->image, VK_FORMAT_R8G8B8A8_UNORM, false, true)));
                fallbackChanged = true;
            }
        }
    }
    bool imagery = true;
    for(const auto& layer : state.layers)
    {
        if(layer.name == "earth-image")
        {
            imagery = layer.visible;
        }
    }
    bool changed = fallbackChanged;
    const bool candidateReady = m_candidateRevision == state.worldRevision &&
        m_completedRequestRevision == state.worldRevision && bool(m_candidate);
    const auto& imageryDir = state.imageryDir.empty() ? ResourcePaths::ImageryTemplate() : state.imageryDir;
    const bool defaultImageryChanged = state.source == MapSource::Default && imageryDir != m_defaultImageryDir;
    const bool projectChanged = state.projectTerrain != m_projectTerrain;
    if((!m_worldReady || projectChanged || state.worldRevision != m_appliedWorldRevision ||
        (!state.projectTerrain && state.source == MapSource::Default && (imagery != m_appliedImagery || defaultImageryChanged))) &&
        (state.source != MapSource::User || candidateReady))
    {
        // A dimension-only default-map request changes camera/projection, not
        // resources. Keep ready tiles and the local-terrain switch; 2D selects
        // its global child, and 3D can restore the retained local mesh.
        const bool reuseDefault = !projectChanged && !state.projectTerrain && m_worldReady && m_defaultEarthContent && state.source == MapSource::Default &&
            imagery == m_appliedImagery && !defaultImageryChanged;
        if(!reuseDefault) RebuildWorld(state, imagery, modelBudget);
        else if(m_candidateRevision == state.worldRevision) DiscardCandidate();
        m_appliedWorldRevision = state.worldRevision;
        m_appliedImagery = imagery;
        m_worldReady = true;
        changed = true;
    }
    if(models)
    {
        if(state.pendingWorld) PrepareWorld(*state.pendingWorld, *models, modelBudget);
        else if(!m_worldReady && state.source == MapSource::User)
        {
            PrepareWorld({MapSource::User, state.dimension, state.userMapPath, state.worldRevision, false}, *models, modelBudget);
            // Restoring an already accepted source initializes this renderer;
            // it must not announce another business transition.
            m_worldResult.reset();
        }
        else if(m_candidateRevision && m_candidateRevision != state.worldRevision) DiscardCandidate();
    }
    return changed;
}

void WorldRenderer::DiscardCandidate()
{
    if(m_candidateTileset) SceneRuntime::Current().RetireTileset(m_candidateTileset.get());
    m_candidateTileset = {};
    m_candidateTileFailed.reset();
    m_candidate = {};
    m_userModelTicket = {};
    m_userModelInstance = {};
    m_candidateRevision = 0;
}

void WorldRenderer::PrepareWorld(const MapWorldRequest& request, ModelLoader& models, unsigned& modelBudget)
{
    if(m_completedRequestRevision == request.revision) return;
    const bool tileset = QFileInfo(QString::fromStdString(request.path)).suffix().compare("json", Qt::CaseInsensitive) == 0;
    if(m_candidateRevision != request.revision)
    {
        DiscardCandidate();
        m_candidateRevision = request.revision;
        m_candidateStarted = std::chrono::steady_clock::now();
        if(request.source == MapSource::User)
        {
            m_userModelTicket = models.Request(QString::fromStdString(request.path),
                tileset ? ModelLoader::Source::Tileset : ModelLoader::Source::SearchPaths, request.refresh);
            if(qEnvironmentVariableIsSet("VMAP_TEST_SCENE_DIAGNOSTICS"))
                qInfo() << "Map request started:" << request.revision;
        }
    }
    const auto finish = [&](bool success, std::string error = {})
    {
        m_completedRequestRevision = request.revision;
        m_worldResult = MapWorldResult{request.revision, success, std::move(error)};
        if(success) qInfo() << "Map candidate ready:" << request.revision;
        if(!success)
        {
            qWarning() << "Map request failed:" << request.revision << QString::fromStdString(m_worldResult->error);
            DiscardCandidate();
        }
    };
    if(request.source != MapSource::User) { finish(true); return; }
    if(std::chrono::steady_clock::now() - m_candidateStarted > std::chrono::seconds(30))
    {
        finish(false, "map load timed out");
        return;
    }
    // Refresh=true is consumed only once. Repeated normal requests keep this
    // worker ticket alive without reloading or reviving a failed generation.
    if(!m_userModelTicket)
        m_userModelTicket = models.Request(QString::fromStdString(request.path),
            tileset ? ModelLoader::Source::Tileset : ModelLoader::Source::SearchPaths, request.refresh);
    else models.Use(m_userModelTicket);
    const auto status = m_userModelTicket ? m_userModelTicket->status.load(std::memory_order_acquire) : ModelLoader::Status::Queued;
    if(status == ModelLoader::Status::Failed || status == ModelLoader::Status::Cancelled)
    {
        finish(false, "resource could not be decoded or changed during loading");
        return;
    }
    if(status != ModelLoader::Status::Ready) return;
    if(!m_candidate) m_candidate = BuildUserWorld(request.path, modelBudget);
    if(m_candidateTileFailed && m_candidateTileFailed->load(std::memory_order_acquire))
    {
        finish(false, "tileset root load failed");
        return;
    }
    if(!m_candidate) return;
    if(m_candidateTileset)
    {
        if(!m_candidateTileset->getTileset()->getRootTile()) return;
    }
    finish(true);
}

void WorldRenderer::RebuildWorld(const MapBusinessState& state, bool imagery, unsigned& modelBudget)
{
    if(!m_worldGroup)
    {
        m_worldGroup = vsg::Group::create();
    }
    // The prepared candidate remains tracked while only the old world's
    // native resources are retired. Stale candidates never replace this world.
    SceneRuntime::Current().RetireWorld(m_candidateTileset.get());
    m_worldGroup->children.clear();
    m_worldNode = {};
    m_defaultEarthContent = false;
    m_projectTerrain = state.projectTerrain;
    m_fallbackWorld = false;
    m_fallbackImageTicket = {};
    m_fallbackImageStatus = ModelLoader::Status::Queued;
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
    m_terrainView.reset();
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
    if(m_projectTerrain)
    {
        // Local engineering mode deliberately has no ellipsoid, sea surface,
        // background DEM or fallback behind its NoData holes.
        content = CreateProjectSurface(*m_projectTerrain);
        m_tiandituEnabled = false;
    }
    else if(state.source == MapSource::User)
    {
        content = m_candidate;
        m_worldNode = content.cast<vsgCs::WorldNode>();
    }
    else if(state.source == MapSource::Default)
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
    if(m_candidateRevision == state.worldRevision)
    {
        // Ownership has moved into the active world. An imagery-only rebuild
        // of the old default world must retain a different pending candidate.
        m_candidateTileset = {};
        m_candidate = {};
        m_candidateRevision = 0;
        m_userModelTicket = {};
        m_userModelInstance = {};
    }
}

vsg::ref_ptr<vsg::Node> WorldRenderer::BuildDefaultWorld(const std::string& imageryDir, bool imagery)
{
    m_globalTerrainSurface = false;
    if(m_tiandituEnabled) m_tiandituTiles = TiandituTiles::Acquire();
    EnsureTmsDescriptor(imageryDir);
    const std::string ellipsoidDir = GetDataPath() + "Earth/ellipsoid";
    if(!WriteEllipsoidTileset(ellipsoidDir))
    {
        qWarning() << "Earth surface cache could not be written";
        m_fallbackWorld = true;
        return CreateTexturedGlobe();
    }

    try
    {
        auto& runtime = SceneRuntime::Current();
        auto env = runtime.Environment();
        auto world = vsgCs::WorldNode::create();
        vsgCs::TilesetSource source;
        source.url = ToFileUrl(ellipsoidDir + "/tileset.json");
        Cesium3DTilesSelection::TilesetOptions tileOptions;
        tileOptions.enableOcclusionCulling = false;
        tileOptions.ellipsoid = CesiumGeospatial::Ellipsoid(
            GeoMath::SemiMajorAxis(), GeoMath::SemiMajorAxis(), GeoMath::SemiMinorAxis());
        vsg::ref_ptr<SceneTileset> tileset;
        if(m_tiandituEnabled) tileset = ReadyEarthTileset::create(env->features, source, tileOptions, env->options, m_view.diagnostics);
        else tileset = SceneTileset::create(env->features, source, tileOptions, env->options);
        runtime.Track(tileset);
        if(imagery)
        {
            auto overlay = vsgCs::CsTileMapServiceRasterOverlay::create();
            overlay->url = ToFileUrl(imageryDir + "/tilemapresource.xml");
            overlay->bSpecifyZoomLevels = true;
            overlay->minimumLevel = 0;
            overlay->maximumLevel = std::max(0, HighestImageryZoom(imageryDir));
            if(m_tiandituEnabled) overlay->layerNumber = 1;
            overlay->addToTileset(tileset);
            if(m_tiandituEnabled) AddTiandituOverlay(tileset,m_tiandituTiles,tileset->Lifetime());
        }
        world->tilesetNodes().push_back(tileset);
        m_worldNode = world;
        m_globalTerrainSurface = true;
        return world;
    }
    catch(const std::exception& ex)
    {
        SceneRuntime::Current().RetireWorld(m_candidateTileset.get());
        qWarning() << "Cesium world failed" << ex.what();
        m_fallbackWorld = true;
        return CreateTexturedGlobe();
    }
    catch(...)
    {
        SceneRuntime::Current().RetireWorld(m_candidateTileset.get());
        qWarning() << "Cesium world failed";
        m_fallbackWorld = true;
        return CreateTexturedGlobe();
    }
}

vsg::ref_ptr<vsg::Node> WorldRenderer::BuildUserWorld(const std::string& path, unsigned& modelBudget)
{
    try
    {
        auto world = vsgCs::WorldNode::create();
        if(QFileInfo(QString::fromStdString(path)).suffix().compare("json", Qt::CaseInsensitive) == 0)
        {
            auto& runtime = SceneRuntime::Current();
            auto env = runtime.Environment();
            vsgCs::TilesetSource source;
            source.url = ToFileUrl(path);
            Cesium3DTilesSelection::TilesetOptions tileOptions;
            tileOptions.ellipsoid = CesiumGeospatial::Ellipsoid(
                GeoMath::SemiMajorAxis(), GeoMath::SemiMajorAxis(), GeoMath::SemiMinorAxis());
            auto tileset = SceneTileset::create(env->features, source, tileOptions, env->options);
            runtime.Track(tileset);
            m_candidateTileset = tileset;
            m_candidateTileFailed = std::make_shared<std::atomic_bool>(false);
            tileset->getTileset()->getOptions().loadErrorCallback = [failed = m_candidateTileFailed](const auto&)
            {
                failed->store(true, std::memory_order_release);
            };
            world->tilesetNodes().push_back(tileset);
            return world;
        }
    }
    catch(...)
    {
        if(m_candidateTileset) SceneRuntime::Current().RetireTileset(m_candidateTileset.get());
        m_candidateTileFailed = std::make_shared<std::atomic_bool>(true);
        return {};
    }

    if(m_userModelInstance) return m_userModelInstance;
    if(!m_userModelTicket || m_userModelTicket->status.load(std::memory_order_acquire) != ModelLoader::Status::Ready ||
        modelBudget == 0) return {};
    --modelBudget;
    auto loaded = m_userModelTicket->model;
    if(auto instance = ModelSupport::Instantiate(loaded))
    {
        m_lighting.BindModelEnvironment(*instance);
        m_userModelInstance = instance;
    }
    else
    {
        // Preserve the historical uninstantiable-node fallback without writing
        // renderer facts onto the immutable shared prototype.
        auto wrapper = vsg::Group::create();
        wrapper->addChild(loaded);
        wrapper->setValue(kModelFlags, kModelLoaded);
        m_userModelInstance = wrapper;
    }
    return m_userModelInstance;
}

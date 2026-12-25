#include "MapRendererInternal.h"

namespace MapRendererDetail
{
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

vsg::ref_ptr<vsg::Data> MosaicImagery(const std::string& imageryDir, int centerX = -1, int centerY = -1)
{
    const QString root = QString::fromStdString(imageryDir);
    QImage canvas;
    const int zoom = centerX >= 0 ? 5 : HighestCompleteZoom(root, 3);
    if(centerX >= 0)
    {
        canvas = QImage(6 * 256, 6 * 256, QImage::Format_RGBA8888);
        canvas.fill(QColor(20, 60, 120));
        QPainter painter(&canvas);
        for(int y = 0; y < 6; ++y)
        {
            const int tileY = centerY + 2 - y;
            for(int x = 0; x < 6; ++x)
            {
                const int tileX = (centerX - 3 + x + 64) % 64;
                // Missing level-5 imagery uses the matching parent-tile region.
                for(int level = 5; level >= 0; --level)
                {
                    const int divisions = 1 << (5 - level);
                    QImage tile;
                    if(!tile.load(root + QString("/%1/%2/%3.jpg").arg(level).arg(tileX / divisions).arg(tileY / divisions)))
                    {
                        continue;
                    }
                    const double w = static_cast<double>(tile.width()) / divisions;
                    const double h = static_cast<double>(tile.height()) / divisions;
                    const QRectF source((tileX % divisions) * w, (divisions - 1 - tileY % divisions) * h, w, h);
                    painter.drawImage(QRectF(x * 256, y * 256, 256, 256), tile, source);
                    break;
                }
            }
        }
        painter.end();
    }
    else if(zoom >= 0)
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

    auto image = vsg::ubvec4Array2D::create(static_cast<uint32_t>(canvas.width()),
                                           static_cast<uint32_t>(canvas.height()));
    image->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
    image->properties.dataVariance = vsg::STATIC_DATA;
    for(int y = 0; y < canvas.height(); ++y)
    {
        const auto* line = reinterpret_cast<const uchar*>(canvas.constScanLine(y));
        for(int x = 0; x < canvas.width(); ++x)
        {
            (*image)(x, y) = vsg::ubvec4(line[x * 4], line[x * 4 + 1], line[x * 4 + 2], 255);
        }
    }
    return image;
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

vsg::ref_ptr<vsg::Node> CreateLocalTerrain(const std::string& imageryDir, bool imagery, int tileX, int tileY)
{
    constexpr double tileDegrees = 5.625;
    constexpr double step = 1.0 / 60.0;
    constexpr int intervals = 2025; // Six level-5 tiles, including fractional DEM origins.
    constexpr int samples = intervals + 1;
    const double west = -180.0 + (tileX - 3) * tileDegrees;
    const double north = -90.0 + (tileY + 3) * tileDegrees;
    std::vector<float> meters;
    if(!ReadTerrainWindow(west, north, step, samples, samples, meters))
    {
        qWarning() << "Local terrain unavailable:" << west << north << "; keeping global surface";
        return {};
    }
    // A shared, nonuniform rectangular grid has no T-junctions. Keep every DEM
    // sample within 4.5 degrees; thin the outer rings to 4, 10 and 20 arcminutes.
    std::vector<int> axis;
    for(int i = 0; i <= intervals; ++i)
    {
        const double offset = std::abs(i - intervals * 0.5);
        const int stride = offset <= 270.0 ? 1 : offset <= 360.0 ? 4 : offset <= 600.0 ? 10 : 20;
        if(i == 0 || i == intervals || i % stride == 0)
        {
            axis.push_back(i);
        }
    }
    const uint32_t size = static_cast<uint32_t>(axis.size());
    const uint32_t count = size * size;
    auto vertices = vsg::vec3Array::create(count);
    auto normals = vsg::vec3Array::create(count);
    auto texcoords = vsg::vec2Array::create(count);
    auto colors = vsg::vec4Array::create(count, vsg::vec4(1.0f, 1.0f, 1.0f, 1.0f));
    for(uint32_t y = 0; y < size; ++y)
    {
        const double latitude = north - axis[y] * step;
        for(uint32_t x = 0; x < size; ++x)
        {
            const auto cursor = y * size + x;
            const float height = std::max(0.0f, meters[static_cast<size_t>(axis[y]) * samples + axis[x]]);
            const double longitude = std::remainder(west + axis[x] * step, 360.0);
            (*vertices)[cursor] = vsg::vec3(GeoMath::GeodeticToEcef(longitude, latitude, height));
            (*texcoords)[cursor].set(static_cast<float>(axis[x]) / intervals, static_cast<float>(axis[y]) / intervals);
        }
    }
    for(uint32_t y = 0; y < size; ++y)
    {
        for(uint32_t x = 0; x < size; ++x)
        {
            const auto northPoint = vsg::dvec3((*vertices)[(y > 0 ? y - 1 : y) * size + x]);
            const auto southPoint = vsg::dvec3((*vertices)[(y + 1 < size ? y + 1 : y) * size + x]);
            const auto westPoint = vsg::dvec3((*vertices)[y * size + (x > 0 ? x - 1 : x)]);
            const auto eastPoint = vsg::dvec3((*vertices)[y * size + (x + 1 < size ? x + 1 : x)]);
            (*normals)[y * size + x] = vsg::vec3(vsg::normalize(vsg::cross(southPoint - northPoint, eastPoint - westPoint)));
        }
    }
    const uint32_t indexCount = (size - 1) * (size - 1) * 6;
    auto indices = vsg::uintArray::create(indexCount);
    uint32_t waterCount = 0;
    struct TerrainChunk
    {
        uint32_t first[2]{}, count[2]{};
        vsg::dsphere bound;
    };
    std::vector<TerrainChunk> chunks;
    uint32_t indexCursor = 0;
    constexpr uint32_t chunkCells = 64;
    std::vector<uint32_t> chunkIndices[2];
    for(auto& values : chunkIndices) values.reserve(chunkCells * chunkCells * 6);
    for(uint32_t by = 0; by + 1 < size; by += chunkCells)
    {
        for(uint32_t bx = 0; bx + 1 < size; bx += chunkCells)
        {
            const uint32_t endX = std::min(bx + chunkCells,size - 1);
            const uint32_t endY = std::min(by + chunkCells,size - 1);
            vsg::dbox box;
            for(uint32_t y = by; y <= endY; ++y)
                for(uint32_t x = bx; x <= endX; ++x) box.add(vsg::dvec3((*vertices)[y * size + x]));
            TerrainChunk chunk;
            chunk.bound.center = (box.min + box.max) * 0.5;
            double radiusSquared = 0.0;
            for(uint32_t y = by; y <= endY; ++y)
                for(uint32_t x = bx; x <= endX; ++x)
                    radiusSquared = std::max(radiusSquared,vsg::length2(vsg::dvec3((*vertices)[y * size + x])-chunk.bound.center));
            chunk.bound.radius = std::sqrt(radiusSquared) + 1.0;
            for(auto& values : chunkIndices) values.clear();
            for(uint32_t y = by; y < endY; ++y)
            {
                for(uint32_t x = bx; x < endX; ++x)
                {
                    // Preserve the original DEM classification and every triangle.
                    const int demX = (axis[x] + axis[x + 1]) / 2;
                    const int demY = (axis[y] + axis[y + 1]) / 2;
                    const bool water = meters[static_cast<size_t>(demY) * samples + demX] <= 0.0f;
                    auto& values = chunkIndices[water ? 0 : 1];
                    const uint32_t a = y * size + x, b = a + 1, c = a + size, d = c + 1;
                    values.insert(values.end(),{a,c,b,b,c,d});
                }
            }
            for(int surface = 0; surface < 2; ++surface)
            {
                chunk.first[surface] = indexCursor;
                chunk.count[surface] = static_cast<uint32_t>(chunkIndices[surface].size());
                for(auto index : chunkIndices[surface]) (*indices)[indexCursor++] = index;
            }
            waterCount += chunk.count[0];
            chunks.push_back(chunk);
        }
    }
    auto builder = CreatePbrBuilder();
    builder->shaderSet = ModelIbl::EarthSurfaceShaderSet();
    vsg::StateInfo state;
    InitPbrState(state);
    if(imagery) state.image = MosaicImagery(imageryDir, tileX, tileY);
    auto base = builder->createStateGroup(state);
    const auto& materialBinding = builder->shaderSet->getDescriptorBinding("material");
    vsg::ref_ptr<vsg::VertexIndexDraw> geometry;
    auto group = vsg::Group::create();
    for(int surface = 0; surface < 2; ++surface)
    {
        const uint32_t drawCount = surface == 0 ? waterCount : indexCount - waterCount;
        if(drawCount == 0) continue;
        auto material = MakePbrMaterial(SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.0f, surface == 0 ? 0.26f : 0.91f, false);
        // Builder may share descriptor sets. Clone only the material set and its
        // uniform descriptor; pipeline, image descriptors and geometry stay shared.
        auto cloneMaterialSet = [&](const vsg::ref_ptr<vsg::DescriptorSet>& source)
        {
            auto descriptors = source->descriptors;
            for(auto& descriptor : descriptors)
            {
                if(descriptor->dstBinding == materialBinding.binding)
                {
                    descriptor = vsg::DescriptorBuffer::create(material, descriptor->dstBinding,
                        descriptor->dstArrayElement, descriptor->descriptorType);
                }
            }
            return vsg::DescriptorSet::create(source->setLayout, descriptors);
        };
        auto stateGroup = vsg::StateGroup::create();
        stateGroup->stateCommands = base->stateCommands;
        stateGroup->prototypeArrayState = base->prototypeArrayState;
        for(auto& command : stateGroup->stateCommands)
        {
            if(auto binding = command.cast<vsg::BindDescriptorSet>(); binding && binding->firstSet == materialBinding.set)
            {
                command = vsg::BindDescriptorSet::create(binding->pipelineBindPoint, binding->layout, binding->firstSet,
                    cloneMaterialSet(binding->descriptorSet));
            }
            else if(auto bindings = command.cast<vsg::BindDescriptorSets>(); bindings && materialBinding.set >= bindings->firstSet
                && materialBinding.set - bindings->firstSet < bindings->descriptorSets.size())
            {
                auto cloned = vsg::BindDescriptorSets::create(*bindings);
                const auto set = materialBinding.set - bindings->firstSet;
                cloned->descriptorSets[set] = cloneMaterialSet(bindings->descriptorSets[set]);
                command = cloned;
            }
        }
        for(const auto& chunk : chunks)
        {
            if(chunk.count[surface] == 0) continue;
            auto draw = vsg::VertexIndexDraw::create();
            draw->assignIndices(indices); // Establish UINT32 for every draw.
            if(geometry)
            {
                draw->arrays = geometry->arrays;
                draw->indices = geometry->indices;
            }
            else
            {
                draw->assignArrays({vertices, normals, texcoords, colors});
                geometry = draw;
            }
            draw->firstIndex = chunk.first[surface];
            draw->indexCount = chunk.count[surface];
            draw->instanceCount = 1;
            auto cull = vsg::CullNode::create();
            cull->bound = chunk.bound;
            cull->child = draw;
            stateGroup->addChild(cull);
        }
        group->addChild(stateGroup);
    }
    qInfo() << "Local terrain patch:" << "west/north" << west << north << "degrees" << 6.0 * tileDegrees
            << "DEM" << samples << "x" << samples << "mesh" << size << "x" << size
            << "vertices" << count << "imagery" << imagery << "water indices" << waterCount
            << "land indices" << indexCount - waterCount << "cull chunks" << chunks.size();
    return group;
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
    m_terrainAttempted = false;
    m_failedTerrainPatches.clear();

    vsg::ref_ptr<vsg::Node> content;
    if(!state.userMapPath.empty())
    {
        content = BuildUserWorld(state.userMapPath);
    }
    if(!content)
    {
        m_defaultImageryDir = state.imageryDir.empty() ? ResolveImageryTemplate() : state.imageryDir;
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
    if(!m_terrainSwitch)
    {
        return;
    }
    const auto frame = m_viewer ? m_viewer->getFrameStamp() : nullptr;
    if(!m_defaultEarthVisible || !frame || frame->frameCount == 0 || !m_camera->viewMatrix
        || m_camera->projectionMatrix.cast<vsg::Orthographic>())
    {
        m_terrainSwitch->setSingleChildOn(0);
        return;
    }
    const auto inverseView = vsg::inverse(m_camera->viewMatrix->transform());
    const vsg::dvec3 eye(inverseView[3][0], inverseView[3][1], inverseView[3][2]);
    double longitude = 0.0;
    double latitude = 0.0;
    double height = 0.0;
    GeoMath::EcefToGeodetic(eye, longitude, latitude, height);
    if(height < 0.0 || height > 35000.0 || std::abs(latitude) >= 48.0)
    {
        m_terrainSwitch->setSingleChildOn(0);
        return;
    }

    constexpr double tileDegrees = 5.625;
    // A small hysteresis avoids rebuilding while hovering on a nearest-grid
    // boundary, while retaining at least 14 degrees of coverage on every side.
    const bool cached = m_terrainAttempted
        && std::abs(std::remainder(longitude - (-180.0 + m_terrainTileX * tileDegrees), 360.0)) <= tileDegrees * 0.5 + 0.05
        && std::abs(latitude - (-90.0 + m_terrainTileY * tileDegrees)) <= tileDegrees * 0.5 + 0.05;
    if(!cached)
    {
        m_terrainTileX = (static_cast<int>(std::floor((longitude + 180.0) / tileDegrees + 0.5)) + 64) % 64;
        m_terrainTileY = static_cast<int>(std::floor((latitude + 90.0) / tileDegrees + 0.5));
        m_terrainAttempted = true;
        m_terrainSwitch->children.resize(1);
        const int key = m_terrainTileY * 64 + m_terrainTileX;
        if(!m_failedTerrainPatches.contains(key))
        {
            auto patch = CreateLocalTerrain(m_defaultImageryDir, m_appliedImagery, m_terrainTileX, m_terrainTileY);
            if(patch)
            {
                m_terrainSwitch->addChild(true, patch);
                m_compileNeeded = true;
            }
            else
            {
                m_failedTerrainPatches.insert(key);
            }
        }
    }
    m_terrainSwitch->setSingleChildOn(m_terrainSwitch->children.size() > 1 ? 1 : 0);
}

vsg::ref_ptr<vsg::Node> MapRenderer::BuildDefaultWorld(const std::string& imageryDir, bool imagery)
{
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
        auto tileset = vsgCs::TilesetNode::create(env->features, source, tileOptions, env->options);
        if(imagery)
        {
            auto overlay = vsgCs::CsTileMapServiceRasterOverlay::create();
            overlay->url = ToFileUrl(imageryDir + "/tilemapresource.xml");
            overlay->bSpecifyZoomLevels = true;
            overlay->minimumLevel = 0;
            overlay->maximumLevel = std::max(0, HighestImageryZoom(imageryDir));
            overlay->addToTileset(tileset);
        }
        world->tilesetNodes().push_back(tileset);
        m_worldNode = world;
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

std::string MapRenderer::ResolveImageryTemplate() const
{
    const std::string candidates[] = {
        GetDataPath() + "Earth\\earth-image",
        GetDataPath() + "Earth/earth-image"
    };
    for(const auto& path : candidates)
    {
        if(QFileInfo::exists(QString::fromStdString(path + "/tms.xml")) ||
           QFileInfo::exists(QString::fromStdString(path + "\\tms.xml")))
        {
            return path;
        }
    }
    return candidates[0];
}

#include "MapRenderer.h"
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "QtViewPort.h"
#include "MapImpl.h"
#include "SceneGroupImpl.h"
#include "PlotNodes.h"
#include "HudNodes.h"
#include "SpaceEnv.h"
#include "SatelliteNodes.h"
#include "ExtraNodes.h"
#include "SceneGroups.h"
#include "GeoMath.h"
#include "NodeAbilityStore.h"
#include "TerrainHeight.h"
#include "VisualDepth.h"
#include "FlatAbility.h"
#include <ISceneCore.h>
#include <Inner/IOsgSceneNode.h>
#include <Plot/SceneShape/ICommonSceneNode.h>
#include <SceneGraph/ISceneNode.h>
#include <Math/VecMat.h>
#include <Satellite/CoorSys.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QStringList>
#include <QIODevice>
#include <QPainter>
#include <QTextStream>
#include <QDateTime>
#include <QProcess>
#include <QStandardPaths>

#include <vsg/all.h>
#include <vsgXchange/all.h>
#include <vsgCs/RuntimeEnvironment.h>
#include <vsgCs/GraphicsEnvironment.h>
#include <vsgCs/ShaderFactory.h>
#include <vsgCs/TilesetNode.h>
#include <vsgCs/CsTileMapServiceRasterOverlay.h>
#include <vsgCs/jsonUtils.h>
#include <CesiumGeospatial/Ellipsoid.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
#include <unordered_set>
#include <vector>

namespace
{
vsg::ref_ptr<vsg::Options> SceneOptions()
{
    auto options = vsg::Options::create();
    if(auto env = vsgCs::RuntimeEnvironment::get(); env && env->options)
    {
        options->paths = env->options->paths;
        options->shaderSets = env->options->shaderSets;
        options->sharedObjects = env->options->sharedObjects;
    }
    options->add(vsgXchange::all::create());
    return options;
}

vsg::ref_ptr<vsg::ShaderSet> ScenePbrShaderSet()
{
    auto options = SceneOptions();
    if(auto env = vsgCs::RuntimeEnvironment::get(); env && env->genv && env->genv->shaderFactory)
    {
        return env->genv->shaderFactory->getShaderSet(vsgCs::MODEL, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    }
    return vsg::createPhysicsBasedRenderingShaderSet(options);
}

vsg::ref_ptr<vsg::Builder> CreatePbrBuilder()
{
    auto builder = vsg::Builder::create();
    builder->options = SceneOptions();
    builder->shaderSet = ScenePbrShaderSet();
    return builder;
}

void InitPbrState(vsg::StateInfo& state)
{
    state.lighting = true;
}

vsg::ref_ptr<vsg::StateGroup> CreatePbrStateGroup(vsg::Builder* builder, vsg::StateInfo state)
{
    if(!builder)
    {
        return {};
    }
    if(auto group = builder->createStateGroup(state))
    {
        return group;
    }
    if(state.blending)
    {
        state.blending = false;
        return builder->createStateGroup(state);
    }
    return {};
}

class DepthOriginalCommands : public vsg::Inherit<vsg::Object, DepthOriginalCommands>
{
public:
    vsg::StateCommands commands;
};

vsg::ref_ptr<vsg::GraphicsPipeline> CloneDepthOffPipeline(const vsg::GraphicsPipeline* source)
{
    if(!source)
    {
        return {};
    }
    auto states = source->pipelineStates;
    bool found = false;
    for(auto& state : states)
    {
        if(auto* depth = state ? state->cast<vsg::DepthStencilState>() : nullptr)
        {
            auto cloned = vsg::DepthStencilState::create(*depth);
            cloned->depthTestEnable = VK_TRUE;
            cloned->depthWriteEnable = VK_FALSE;
            cloned->depthCompareOp = VK_COMPARE_OP_ALWAYS;
            state = cloned;
            found = true;
        }
    }
    if(!found)
    {
        auto depth = vsg::DepthStencilState::create();
        depth->depthTestEnable = VK_TRUE;
        depth->depthWriteEnable = VK_FALSE;
        depth->depthCompareOp = VK_COMPARE_OP_ALWAYS;
        states.push_back(depth);
    }
    return vsg::GraphicsPipeline::create(source->layout, source->stages, states, source->subpass);
}

class ApplyAlwaysOnTopVisitor : public vsg::Visitor
{
public:
    explicit ApplyAlwaysOnTopVisitor(bool onTop):
        m_onTop(onTop)
    {
    }

    void apply(vsg::StateGroup& group) override
    {
        auto* original = group.getObject<DepthOriginalCommands>("vmapDepthOriginal");
        if(m_onTop)
        {
            if(!original)
            {
                auto stored = DepthOriginalCommands::create();
                stored->commands = group.stateCommands;
                group.setObject("vmapDepthOriginal", stored);
                for(auto& command : group.stateCommands)
                {
                    if(auto* bind = command ? command->cast<vsg::BindGraphicsPipeline>() : nullptr)
                    {
                        command = vsg::BindGraphicsPipeline::create(CloneDepthOffPipeline(bind->pipeline));
                        changed = true;
                        ++pipelines;
                    }
                }
            }
        }
        else if(original)
        {
            group.stateCommands = original->commands;
            group.setObject("vmapDepthOriginal", {});
            changed = true;
        }
        group.traverse(*this);
    }

    void apply(vsg::Node& node) override
    {
        node.traverse(*this);
    }

    bool changed{false};
    int pipelines{0};

private:
    bool m_onTop{false};
};

vsg::ref_ptr<vsg::Node> TakeGeometry(const vsg::ref_ptr<vsg::Node>& node)
{
    if(auto* group = node ? node->cast<vsg::StateGroup>() : nullptr; group && !group->children.empty())
    {
        return group->children.front();
    }
    return node;
}

vsg::ref_ptr<vsg::PbrMaterialValue> MakePbrMaterial(const SceneColor& color, float metallic, float roughness, bool emissive)
{
    auto material = vsg::PbrMaterialValue::create();
    material->value().baseColorFactor = vsg::vec4(1.0f, 1.0f, 1.0f, 1.0f);
    material->value().metallicFactor = metallic;
    material->value().roughnessFactor = roughness;
    const bool skyWhite = color.fR > 0.99f && color.fG > 0.99f && color.fB > 0.99f;
    material->value().emissiveFactor = emissive
        ? vsg::vec4(color.fR * 0.65f, color.fG * 0.65f, color.fB * 0.65f, 1.0f)
        : (skyWhite ? vsg::vec4(0.0f, 0.0f, 0.0f, 1.0f)
                    : vsg::vec4(color.fR * 0.18f, color.fG * 0.18f, color.fB * 0.18f, 1.0f));
    material->value().alphaMask = color.fA < 0.999f ? 0.0f : 1.0f;
    material->value().alphaMaskCutoff = 0.5f;
    return material;
}

void ReplaceDescriptorMaterial(vsg::DescriptorSet* descriptorSet, const vsg::ref_ptr<vsg::PbrMaterialValue>& material)
{
    if(!descriptorSet || !material)
    {
        return;
    }
    for(auto& descriptor : descriptorSet->descriptors)
    {
        auto* buffer = descriptor ? descriptor->cast<vsg::DescriptorBuffer>() : nullptr;
        if(!buffer)
        {
            continue;
        }
        for(auto& info : buffer->bufferInfoList)
        {
            if(info && info->data && (info->data->cast<vsg::PhongMaterialValue>() || info->data->cast<vsg::PbrMaterialValue>()))
            {
                info->data = material;
            }
        }
    }
}

class PbrMaterialVisitor : public vsg::Visitor
{
public:
    explicit PbrMaterialVisitor(vsg::ref_ptr<vsg::PbrMaterialValue> material):
        m_material(std::move(material))
    {
    }

    void apply(vsg::StateGroup& group) override
    {
        for(auto& command : group.stateCommands)
        {
            if(auto* bind = command ? command->cast<vsg::BindDescriptorSet>() : nullptr)
            {
                ReplaceDescriptorMaterial(bind->descriptorSet, m_material);
            }
            if(auto* binds = command ? command->cast<vsg::BindDescriptorSets>() : nullptr)
            {
                for(auto& descriptorSet : binds->descriptorSets)
                {
                    ReplaceDescriptorMaterial(descriptorSet, m_material);
                }
            }
        }
        group.traverse(*this);
    }

    void apply(vsg::Node& node) override
    {
        node.traverse(*this);
    }

private:
    vsg::ref_ptr<vsg::PbrMaterialValue> m_material;
};

void ApplyPbrMaterial(vsg::Node* node, const SceneColor& color, float metallic, float roughness, bool emissive)
{
    if(!node)
    {
        return;
    }
    PbrMaterialVisitor visitor(MakePbrMaterial(color, metallic, roughness, emissive));
    node->accept(visitor);
}

bool RecolorBufferInfos(vsg::BufferInfoList& arrays, const vsg::vec4& color)
{
    bool replaced = false;
    for(auto& info : arrays)
    {
        if(!info || !info->data)
        {
            continue;
        }
        auto* colors = info->data->cast<vsg::vec4Array>();
        if(!colors)
        {
            continue;
        }
        vsg::ref_ptr<vsg::vec4Array> target(colors);
        if(colors->referenceCount() > 1 || colors->properties.dataVariance < vsg::DYNAMIC_DATA)
        {
            target = vsg::vec4Array::create(colors->size());
            target->properties = colors->properties;
            target->properties.dataVariance = vsg::DYNAMIC_DATA;
            info->data = target;
            replaced = true;
        }
        bool changed = replaced;
        for(std::size_t i = 0; i < target->size(); ++i)
        {
            if((*target)[i] != color)
            {
                (*target)[i] = color;
                changed = true;
            }
        }
        if(changed)
        {
            target->dirty();
        }
    }
    return replaced;
}

class PlotVertexColorVisitor : public vsg::Visitor
{
public:
    PlotVertexColorVisitor(const vsg::vec4& color, bool& compileNeeded):
        m_color(color),
        m_compileNeeded(compileNeeded)
    {
    }

    void apply(vsg::VertexIndexDraw& draw) override
    {
        if(RecolorBufferInfos(draw.arrays, m_color))
        {
            m_compileNeeded = true;
        }
    }

    void apply(vsg::VertexDraw& draw) override
    {
        if(RecolorBufferInfos(draw.arrays, m_color))
        {
            m_compileNeeded = true;
        }
    }

    void apply(vsg::Geometry& geometry) override
    {
        if(RecolorBufferInfos(geometry.arrays, m_color))
        {
            m_compileNeeded = true;
        }
    }

    void apply(vsg::BindVertexBuffers& bind) override
    {
        if(RecolorBufferInfos(bind.arrays, m_color))
        {
            m_compileNeeded = true;
        }
    }

    void apply(vsg::Node& node) override
    {
        node.traverse(*this);
    }

private:
    vsg::vec4 m_color;
    bool& m_compileNeeded;
};

void ApplyPlotTint(vsg::Node* node, const SceneColor& color, float metallic, float roughness, bool emissive, bool& compileNeeded)
{
    if(!node)
    {
        return;
    }
    ApplyPbrMaterial(node, color, metallic, roughness, emissive);
    PlotVertexColorVisitor visitor(vsg::vec4(color.fR, color.fG, color.fB, color.fA), compileNeeded);
    node->accept(visitor);
}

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

bool WriteEllipsoidTileset(const std::string& dir)
{
    QDir().mkpath(QString::fromStdString(dir));
    const std::string tilesetPath = dir + "/tileset.json";
    const std::string glbPath = dir + "/ellipsoid.glb";
    const double semiMajor = GeoMath::SemiMajorAxis();
    const double semiMinor = GeoMath::SemiMinorAxis();

    const int stacks = 32;
    const int slices = 64;
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<uint32_t> indices;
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
            positions.insert(positions.end(), {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
            normals.insert(normals.end(), {static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)});
            uvs.insert(uvs.end(), {static_cast<float>(u), static_cast<float>(v)});
        }
    }
    for(int y = 0; y < stacks; ++y)
    {
        for(int x = 0; x < slices; ++x)
        {
            const uint32_t i0 = static_cast<uint32_t>(y * (slices + 1) + x);
            const uint32_t i1 = i0 + 1;
            const uint32_t i2 = i0 + static_cast<uint32_t>(slices + 1);
            const uint32_t i3 = i2 + 1;
            indices.insert(indices.end(), {i0, i1, i2, i1, i3, i2});
        }
    }

    const uint32_t vertexCount = static_cast<uint32_t>(positions.size() / 3);
    const uint32_t indexCount = static_cast<uint32_t>(indices.size());
    const uint32_t posBytes = static_cast<uint32_t>(positions.size() * sizeof(float));
    const uint32_t nrmBytes = static_cast<uint32_t>(normals.size() * sizeof(float));
    const uint32_t uvBytes = static_cast<uint32_t>(uvs.size() * sizeof(float));
    const uint32_t idxBytes = static_cast<uint32_t>(indices.size() * sizeof(uint32_t));
    const uint32_t binBytes = posBytes + nrmBytes + uvBytes + idxBytes;

    std::ostringstream json;
    json << "{"
         << "\"asset\":{\"version\":\"2.0\"},"
         << "\"buffers\":[{\"byteLength\":" << binBytes << "}],"
         << "\"bufferViews\":["
         << "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" << posBytes << ",\"target\":34962},"
         << "{\"buffer\":0,\"byteOffset\":" << posBytes << ",\"byteLength\":" << nrmBytes << ",\"target\":34962},"
         << "{\"buffer\":0,\"byteOffset\":" << (posBytes + nrmBytes) << ",\"byteLength\":" << uvBytes << ",\"target\":34962},"
         << "{\"buffer\":0,\"byteOffset\":" << (posBytes + nrmBytes + uvBytes) << ",\"byteLength\":" << idxBytes << ",\"target\":34963}"
         << "],"
         << "\"accessors\":["
         << "{\"bufferView\":0,\"componentType\":5126,\"count\":" << vertexCount << ",\"type\":\"VEC3\","
         << "\"max\":[" << semiMajor << "," << semiMajor << "," << semiMinor << "],"
         << "\"min\":[" << -semiMajor << "," << -semiMajor << "," << -semiMinor << "]},"
         << "{\"bufferView\":1,\"componentType\":5126,\"count\":" << vertexCount << ",\"type\":\"VEC3\"},"
         << "{\"bufferView\":2,\"componentType\":5126,\"count\":" << vertexCount << ",\"type\":\"VEC2\"},"
         << "{\"bufferView\":3,\"componentType\":5125,\"count\":" << indexCount << ",\"type\":\"SCALAR\"}"
         << "],"
         << "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.15,0.35,0.7,1],\"metallicFactor\":0,\"roughnessFactor\":1}}],"
         << "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2},\"indices\":3,\"material\":0}]}],"
         << "\"nodes\":[{\"mesh\":0}],"
         << "\"scenes\":[{\"nodes\":[0]}],"
         << "\"scene\":0"
         << "}";
    std::string jsonText = json.str();
    while(jsonText.size() % 4 != 0) jsonText.push_back(' ');

    std::vector<unsigned char> bin(binBytes);
    memcpy(bin.data(), positions.data(), posBytes);
    memcpy(bin.data() + posBytes, normals.data(), nrmBytes);
    memcpy(bin.data() + posBytes + nrmBytes, uvs.data(), uvBytes);
    memcpy(bin.data() + posBytes + nrmBytes + uvBytes, indices.data(), idxBytes);
    while(bin.size() % 4 != 0) bin.push_back(0);

    const uint32_t jsonChunkLen = static_cast<uint32_t>(jsonText.size());
    const uint32_t binChunkLen = static_cast<uint32_t>(bin.size());
    const uint32_t totalLen = 12 + 8 + jsonChunkLen + 8 + binChunkLen;
    {
        std::ofstream glb(glbPath, std::ios::binary);
        auto write32 = [&](uint32_t v) { glb.write(reinterpret_cast<const char*>(&v), 4); };
        write32(0x46546C67);
        write32(2);
        write32(totalLen);
        write32(jsonChunkLen);
        write32(0x4E4F534A);
        glb.write(jsonText.data(), jsonChunkLen);
        write32(binChunkLen);
        write32(0x004E4942);
        glb.write(reinterpret_cast<const char*>(bin.data()), binChunkLen);
        glb.close();
    }

    std::ofstream tileset(tilesetPath);
    tileset << "{\n"
            << "  \"asset\": {\"version\": \"1.0\", \"gltfUpAxis\": \"Z\"},\n"
            << "  \"geometricError\": 5000000,\n"
            << "  \"root\": {\n"
            << "    \"boundingVolume\": {\"sphere\": [0,0,0," << semiMajor << "]},\n"
            << "    \"geometricError\": 0,\n"
            << "    \"refine\": \"ADD\",\n"
            << "    \"content\": {\"uri\": \"ellipsoid.glb\"}\n"
            << "  }\n"
            << "}\n";
    return true;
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
    const int zoom = HighestCompleteZoom(root, 3);
    QImage canvas;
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

vsg::ref_ptr<vsg::Node> CreateAtmosphereShell()
{
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = true;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    const SceneColor color(0.35f, 0.62f, 1.0f, 0.28f);
    ApplyPbrMaterial(group, color, 0.0f, 1.0f, true);

    constexpr uint32_t kColumns = 256;
    constexpr uint32_t kRows = 128;
    const double radius = GeoMath::SemiMajorAxis() * 1.025;
    const uint32_t vertexCount = (kColumns + 1) * (kRows + 1);
    auto vertices = vsg::vec3Array::create(vertexCount);
    auto normals = vsg::vec3Array::create(vertexCount);
    auto texcoords = vsg::vec2Array::create(vertexCount);
    auto colors = vsg::vec4Array::create(vertexCount);
    colors->properties.dataVariance = vsg::DYNAMIC_DATA;
    const vsg::vec4 fill(color.fR, color.fG, color.fB, color.fA);
    for(uint32_t r = 0; r <= kRows; ++r)
    {
        const double lat = vsg::PI * (static_cast<double>(r) / kRows - 0.5);
        for(uint32_t c = 0; c <= kColumns; ++c)
        {
            const double lon = 2.0 * vsg::PI * static_cast<double>(c) / kColumns;
            const vsg::dvec3 dir(std::cos(lat) * std::cos(lon), std::cos(lat) * std::sin(lon), std::sin(lat));
            const uint32_t i = r * (kColumns + 1) + c;
            (*vertices)[i] = vsg::vec3(static_cast<float>(dir.x * radius), static_cast<float>(dir.y * radius), static_cast<float>(dir.z * radius));
            (*normals)[i] = vsg::vec3(static_cast<float>(-dir.x), static_cast<float>(-dir.y), static_cast<float>(-dir.z));
            (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
            (*colors)[i] = fill;
        }
    }
    // Inward winding: back-face culling keeps only the far half of the shell,
    // which shows as a halo around the limb and stays hidden behind the globe.
    auto indices = vsg::uintArray::create(kColumns * kRows * 6);
    uint32_t cursor = 0;
    for(uint32_t r = 0; r < kRows; ++r)
    {
        for(uint32_t c = 0; c < kColumns; ++c)
        {
            const uint32_t a = r * (kColumns + 1) + c;
            const uint32_t b = a + 1;
            const uint32_t d = a + kColumns + 1;
            const uint32_t e = d + 1;
            (*indices)[cursor++] = a;
            (*indices)[cursor++] = e;
            (*indices)[cursor++] = b;
            (*indices)[cursor++] = a;
            (*indices)[cursor++] = d;
            (*indices)[cursor++] = e;
        }
    }
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);
    return group;
}

vsg::ref_ptr<vsg::GraphicsPipeline> CloneDepthWriteOffPipeline(const vsg::GraphicsPipeline* source)
{
    if(!source)
    {
        return {};
    }
    auto states = source->pipelineStates;
    bool found = false;
    for(auto& state : states)
    {
        if(auto* depth = state ? state->cast<vsg::DepthStencilState>() : nullptr)
        {
            auto cloned = vsg::DepthStencilState::create(*depth);
            cloned->depthWriteEnable = VK_FALSE;
            state = cloned;
            found = true;
        }
    }
    if(!found)
    {
        auto depth = vsg::DepthStencilState::create();
        depth->depthTestEnable = VK_TRUE;
        depth->depthWriteEnable = VK_FALSE;
        states.push_back(depth);
    }
    return vsg::GraphicsPipeline::create(source->layout, source->stages, states, source->subpass);
}

class ApplyDepthWriteOffVisitor : public vsg::Visitor
{
public:
    void apply(vsg::StateGroup& group) override
    {
        if(!group.getObject<DepthOriginalCommands>("vmapDepthWriteOff"))
        {
            auto stored = DepthOriginalCommands::create();
            stored->commands = group.stateCommands;
            group.setObject("vmapDepthWriteOff", stored);
            for(auto& command : group.stateCommands)
            {
                if(auto* bind = command ? command->cast<vsg::BindGraphicsPipeline>() : nullptr)
                {
                    command = vsg::BindGraphicsPipeline::create(CloneDepthWriteOffPipeline(bind->pipeline));
                }
            }
        }
        group.traverse(*this);
    }
    void apply(vsg::Node& node) override { node.traverse(*this); }
};

void ApplyDepthWriteOff(vsg::Node* node)
{
    if(!node)
    {
        return;
    }
    ApplyDepthWriteOffVisitor visitor;
    node->accept(visitor);
}

vsg::ref_ptr<vsg::Node> CreateTexturedEllipsoid(double equator, double polar, vsg::ref_ptr<vsg::Data> texture, const SceneColor& color)
{
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    if(texture)
    {
        state.image = texture;
    }
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, texture ? SceneColor(1.0f, 1.0f, 1.0f, color.fA) : color, 0.04f, 0.62f, false);

    constexpr uint32_t kColumns = 64;
    constexpr uint32_t kRows = 32;
    const uint32_t vertexCount = (kColumns + 1) * (kRows + 1);
    auto vertices = vsg::vec3Array::create(vertexCount);
    auto normals = vsg::vec3Array::create(vertexCount);
    auto texcoords = vsg::vec2Array::create(vertexCount);
    auto colors = vsg::vec4Array::create(vertexCount);
    const SceneColor fillColor = texture ? SceneColor(1.0f, 1.0f, 1.0f, color.fA) : color;
    const vsg::vec4 fill(fillColor.fR, fillColor.fG, fillColor.fB, fillColor.fA);
    for(uint32_t r = 0; r <= kRows; ++r)
    {
        const double v = static_cast<double>(r) / kRows;
        const double lat = vsg::PI * (v - 0.5);
        for(uint32_t c = 0; c <= kColumns; ++c)
        {
            const double u = static_cast<double>(c) / kColumns;
            const double lon = 2.0 * vsg::PI * u;
            const vsg::dvec3 dir(std::cos(lat) * std::cos(lon), std::cos(lat) * std::sin(lon), std::sin(lat));
            const uint32_t i = r * (kColumns + 1) + c;
            (*vertices)[i] = vsg::vec3(static_cast<float>(dir.x * equator), static_cast<float>(dir.y * equator), static_cast<float>(dir.z * polar));
            (*normals)[i] = vsg::vec3(static_cast<float>(dir.x), static_cast<float>(dir.y), static_cast<float>(dir.z));
            (*texcoords)[i] = vsg::vec2(static_cast<float>(u), static_cast<float>(1.0 - v));
            (*colors)[i] = fill;
        }
    }
    auto indices = vsg::uintArray::create(kColumns * kRows * 6);
    uint32_t cursor = 0;
    for(uint32_t r = 0; r < kRows; ++r)
    {
        for(uint32_t c = 0; c < kColumns; ++c)
        {
            const uint32_t a = r * (kColumns + 1) + c;
            const uint32_t b = a + 1;
            const uint32_t d = a + kColumns + 1;
            const uint32_t e = d + 1;
            (*indices)[cursor++] = a;
            (*indices)[cursor++] = b;
            (*indices)[cursor++] = d;
            (*indices)[cursor++] = b;
            (*indices)[cursor++] = e;
            (*indices)[cursor++] = d;
        }
    }
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);
    return group;
}

vsg::ref_ptr<vsg::Node> CreateCoverMesh(const CoverInfo& info, const SceneColor& minColor, const SceneColor& maxColor)
{
    if(info.nXNum < 2 || info.nYNum < 2 ||
       static_cast<std::size_t>(info.nXNum) * static_cast<std::size_t>(info.nYNum) != info.vPosInfo.size())
    {
        return {};
    }
    const bool interpolate = std::isfinite(info.dMin) && std::isfinite(info.dMax) && info.dMax > info.dMin;
    const uint32_t vertexCount = static_cast<uint32_t>(info.vPosInfo.size());
    auto vertices = vsg::vec3Array::create(vertexCount);
    auto normals = vsg::vec3Array::create(vertexCount);
    auto texcoords = vsg::vec2Array::create(vertexCount);
    auto colors = vsg::vec4Array::create(vertexCount);
    for(uint32_t i = 0; i < vertexCount; ++i)
    {
        const auto& sample = info.vPosInfo[i];
        const double height = SampleTerrainHeight(sample.dX, sample.dY);
        const auto ecef = GeoMath::GeodeticToEcef(sample.dX, sample.dY, height);
        (*vertices)[i] = vsg::vec3(static_cast<float>(ecef.x), static_cast<float>(ecef.y), static_cast<float>(ecef.z));
        const auto n = vsg::normalize(ecef);
        (*normals)[i] = vsg::vec3(static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z));
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        SceneColor color = maxColor;
        if(interpolate)
        {
            double fraction = 0.0;
            if(sample.dValue >= info.dMax) fraction = 1.0;
            else if(sample.dValue > info.dMin)
            {
                const double range = info.dMax - info.dMin;
                fraction = std::isfinite(range) ? (sample.dValue - info.dMin) / range
                                               : (sample.dValue * 0.5 - info.dMin * 0.5) / (info.dMax * 0.5 - info.dMin * 0.5);
                fraction = std::clamp(fraction, 0.0, 1.0);
            }
            color.fR = static_cast<float>((1.0 - fraction) * minColor.fR + fraction * maxColor.fR);
            color.fG = static_cast<float>((1.0 - fraction) * minColor.fG + fraction * maxColor.fG);
            color.fB = static_cast<float>((1.0 - fraction) * minColor.fB + fraction * maxColor.fB);
            color.fA = static_cast<float>((1.0 - fraction) * minColor.fA + fraction * maxColor.fA);
        }
        (*colors)[i] = vsg::vec4(color.fR, color.fG, color.fB, color.fA);
    }
    const uint32_t cols = static_cast<uint32_t>(info.nXNum);
    const uint32_t rows = static_cast<uint32_t>(info.nYNum);
    auto indices = vsg::uintArray::create((cols - 1) * (rows - 1) * 6);
    uint32_t cursor = 0;
    for(uint32_t r = 0; r + 1 < rows; ++r)
    {
        for(uint32_t c = 0; c + 1 < cols; ++c)
        {
            const uint32_t a = r * cols + c;
            const uint32_t b = a + 1;
            const uint32_t d = a + cols;
            const uint32_t e = d + 1;
            (*indices)[cursor++] = a;
            (*indices)[cursor++] = b;
            (*indices)[cursor++] = d;
            (*indices)[cursor++] = b;
            (*indices)[cursor++] = e;
            (*indices)[cursor++] = d;
        }
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = true;
    state.two_sided = true;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.0f, 0.8f, true);
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);
    return group;
}

double CurrentSkyMjd()
{
    const qint64 msecs = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
    return 40587.0 + static_cast<double>(msecs) / 86400000.0;
}

vsg::dvec3 RotateJ2000(const vsg::dvec3& j2000, const Math::CMatrix& matrix)
{
    if(matrix.Row() < 3 || matrix.Col() < 3)
    {
        return j2000;
    }
    const Math::CVector in(j2000.x, j2000.y, j2000.z);
    const Math::CVector out = matrix * in;
    if(out.Size() < 3)
    {
        return j2000;
    }
    return vsg::normalize(vsg::dvec3(out.GetX(), out.GetY(), out.GetZ()));
}

vsg::ref_ptr<vsg::Node> CreateStarQuads(const std::vector<vsg::dvec3>& dirs,
                                       const std::vector<vsg::vec4>& colors,
                                       const std::vector<float>& sizes,
                                       double radius)
{
    if(dirs.empty())
    {
        return {};
    }
    const uint32_t count = static_cast<uint32_t>(dirs.size());
    auto vertices = vsg::vec3Array::create(count * 4);
    auto normals = vsg::vec3Array::create(count * 4);
    auto texcoords = vsg::vec2Array::create(count * 4);
    auto colorsOut = vsg::vec4Array::create(count * 4);
    auto indices = vsg::uintArray::create(count * 6);
    for(uint32_t i = 0; i < count; ++i)
    {
        const auto n = vsg::normalize(dirs[i]);
        vsg::dvec3 t = vsg::cross(n, vsg::dvec3(0.0, 0.0, 1.0));
        if(vsg::length(t) < 1e-6)
        {
            t = vsg::cross(n, vsg::dvec3(1.0, 0.0, 0.0));
        }
        t = vsg::normalize(t);
        const auto b = vsg::normalize(vsg::cross(n, t));
        const double size = static_cast<double>(sizes[i]) * radius;
        const vsg::dvec3 c = n * radius;
        const vsg::dvec3 corners[4] = {
            c - t * size - b * size,
            c + t * size - b * size,
            c + t * size + b * size,
            c - t * size + b * size
        };
        const uint32_t base = i * 4;
        for(uint32_t k = 0; k < 4; ++k)
        {
            (*vertices)[base + k] = vsg::vec3(static_cast<float>(corners[k].x),
                                              static_cast<float>(corners[k].y),
                                              static_cast<float>(corners[k].z));
            (*normals)[base + k] = vsg::vec3(static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z));
            (*texcoords)[base + k] = vsg::vec2(0.0f, 0.0f);
            (*colorsOut)[base + k] = colors[i];
        }
        const uint32_t idx = i * 6;
        (*indices)[idx + 0] = base + 0;
        (*indices)[idx + 1] = base + 1;
        (*indices)[idx + 2] = base + 2;
        (*indices)[idx + 3] = base + 0;
        (*indices)[idx + 4] = base + 2;
        (*indices)[idx + 5] = base + 3;
    }

    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colorsOut});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;

    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.two_sided = true;
    auto group = builder->createStateGroup(state);
    group->addChild(draw);
    ApplyPbrMaterial(group, SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.0f, 1.0f, true);
    return group;
}

vsg::ref_ptr<vsg::Node> CreateSkyLines(const std::vector<std::pair<vsg::dvec3, vsg::dvec3>>& segments, double radius, double halfWidth, const vsg::vec4& color = vsg::vec4(0.55f, 0.78f, 1.0f, 0.85f))
{
    if(segments.empty())
    {
        return {};
    }
    const uint32_t count = static_cast<uint32_t>(segments.size());
    auto vertices = vsg::vec3Array::create(count * 4);
    auto normals = vsg::vec3Array::create(count * 4);
    auto texcoords = vsg::vec2Array::create(count * 4);
    auto colors = vsg::vec4Array::create(count * 4);
    auto indices = vsg::uintArray::create(count * 6);
    for(uint32_t i = 0; i < count; ++i)
    {
        const auto a = vsg::normalize(segments[i].first) * radius;
        const auto b = vsg::normalize(segments[i].second) * radius;
        auto dir = b - a;
        auto side = vsg::cross(vsg::normalize(a + b), dir);
        if(vsg::length(side) < 1e-8)
        {
            side = vsg::dvec3(1.0, 0.0, 0.0);
        }
        side = vsg::normalize(side) * halfWidth;
        const vsg::dvec3 corners[4] = {a - side, a + side, b + side, b - side};
        const uint32_t base = i * 4;
        for(uint32_t k = 0; k < 4; ++k)
        {
            (*vertices)[base + k] = vsg::vec3(static_cast<float>(corners[k].x),
                                              static_cast<float>(corners[k].y),
                                              static_cast<float>(corners[k].z));
            (*normals)[base + k] = vsg::vec3(0.0f, 0.0f, 1.0f);
            (*texcoords)[base + k] = vsg::vec2(0.0f, 0.0f);
            (*colors)[base + k] = color;
        }
        const uint32_t idx = i * 6;
        (*indices)[idx + 0] = base + 0;
        (*indices)[idx + 1] = base + 1;
        (*indices)[idx + 2] = base + 2;
        (*indices)[idx + 3] = base + 0;
        (*indices)[idx + 4] = base + 2;
        (*indices)[idx + 5] = base + 3;
    }
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.two_sided = true;
    auto group = builder->createStateGroup(state);
    group->addChild(draw);
    ApplyPbrMaterial(group, SceneColor(color.r, color.g, color.b, color.a), 0.0f, 1.0f, true);
    return group;
}

class EyeLockedSky : public vsg::Inherit<vsg::Group, EyeLockedSky>
{
public:
    void traverse(vsg::RecordTraversal& visitor) const override
    {
        auto* state = visitor.getState();
        if(!state)
        {
            vsg::Group::traverse(visitor);
            return;
        }
        vsg::dmat4 locked = state->modelviewMatrixStack.top();
        locked[3][0] = 0.0;
        locked[3][1] = 0.0;
        locked[3][2] = 0.0;
        state->modelviewMatrixStack.push(locked);
        vsg::Group::traverse(visitor);
        state->modelviewMatrixStack.pop();
    }
    using vsg::Group::traverse;
};

vsg::dmat4 ToVsgMatrix(const Math::CMatrix& matrix)
{
    vsg::dmat4 result(1.0);
    if(matrix.Row() < 3 || matrix.Col() < 3)
    {
        return result;
    }
    for(int row = 0; row < 3; ++row)
    {
        for(int col = 0; col < 3; ++col)
        {
            result(col, row) = matrix(static_cast<unsigned int>(row), static_cast<unsigned int>(col));
        }
    }
    return result;
}

vsg::ref_ptr<vsg::Node> CreateMilkywaySphere(double radius, const Math::CMatrix& rotation)
{
    QImage image;
    image.load(QString::fromStdString(GetDataPath()) + "Space/pixmaps/milkyway.png");
    if(image.isNull())
    {
        return {};
    }
    image = image.convertToFormat(QImage::Format_RGBA8888);
    auto tex = vsg::ubvec4Array2D::create(static_cast<uint32_t>(image.width()),
                                         static_cast<uint32_t>(image.height()));
    tex->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
    tex->properties.dataVariance = vsg::STATIC_DATA;
    for(int y = 0; y < image.height(); ++y)
    {
        const auto* line = reinterpret_cast<const uchar*>(image.constScanLine(y));
        for(int x = 0; x < image.width(); ++x)
        {
            (*tex)(x, y) = vsg::ubvec4(static_cast<uint8_t>(line[x * 4] * 0.38f),
                                       static_cast<uint8_t>(line[x * 4 + 1] * 0.38f),
                                       static_cast<uint8_t>(line[x * 4 + 2] * 0.38f),
                                       255);
        }
    }

    auto builder = CreatePbrBuilder();
    vsg::GeometryInfo geom;
    geom.dx = vsg::vec3(2.0f, 0.0f, 0.0f);
    geom.dy = vsg::vec3(0.0f, 2.0f, 0.0f);
    geom.dz = vsg::vec3(0.0f, 0.0f, 2.0f);
    vsg::StateInfo state;
    InitPbrState(state);
    state.image = tex;
    state.two_sided = true;
    auto sphere = builder->createSphere(geom, state);
    if(!sphere)
    {
        return {};
    }
    ApplyPbrMaterial(sphere, SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.0f, 1.0f, false);

    auto rotate = vsg::MatrixTransform::create(ToVsgMatrix(rotation));
    rotate->addChild(sphere);
    auto scale = vsg::MatrixTransform::create(vsg::scale(radius, radius, radius));
    scale->addChild(rotate);
    return scale;
}
}

MapRenderer::MapRenderer(QtSceneGraph* scene):
    m_scene(scene)
{
}

bool MapRenderer::Setup(vsg::ref_ptr<vsg::Window> window)
{
    if(!window)
    {
        return false;
    }
    m_window = std::move(window);
    m_sceneRoot = vsg::Group::create();
    m_worldGroup = vsg::Group::create();
    m_hudRoot = vsg::Group::create();
    m_labelRoot = vsg::Group::create();
    m_hudRoot->addChild(m_labelRoot);
    m_skyRoot = EyeLockedSky::create();
    m_skyTransform = vsg::MatrixTransform::create();
    m_skyRoot->addChild(m_skyTransform);
    m_sceneRoot->addChild(m_skyRoot);

    m_ambient = vsg::AmbientLight::create();
    m_ambient->intensity = 0.35f;
    m_sunLight = vsg::DirectionalLight::create();
    m_sunLight->intensity = 0.9f;
    m_sunLight->direction = vsg::normalize(vsg::dvec3(-0.4, -0.3, -0.8));
    m_sceneRoot->addChild(m_ambient);
    m_sceneRoot->addChild(m_sunLight);
    m_planetRoot = vsg::Group::create();
    m_flatRoot = vsg::Group::create();
    m_sceneRoot->addChild(m_planetRoot);
    m_sceneRoot->addChild(m_flatRoot);
    m_onTopRoot = vsg::Group::create();
    m_sceneRoot->addChild(m_onTopRoot);

    const auto extent = m_window->extent2D();
    auto lookAt = vsg::LookAt::create(vsg::dvec3(0.0, -20000000.0, 0.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 0.0, 1.0));
    auto perspective = vsg::Perspective::create(30.0, 1280.0 / 720.0, 100.0, 2.0e11);
    m_camera = vsg::Camera::create(perspective, lookAt, vsg::ViewportState::create(extent));
    auto skyLookAt = vsg::LookAt::create(vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, -1.0, 0.0), vsg::dvec3(0.0, 0.0, 1.0));
    auto skyPerspective = vsg::Perspective::create(30.0, 1280.0 / 720.0, 0.05, 2.0);
    m_skyCamera = vsg::Camera::create(skyPerspective, skyLookAt, vsg::ViewportState::create(extent));
    auto hudLookAt = vsg::LookAt::create(vsg::dvec3(0.0, 0.0, 1.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 1.0, 0.0));
    auto hudOrtho = vsg::Orthographic::create(0.0, static_cast<double>(extent.width), 0.0, static_cast<double>(extent.height), 0.1, 10.0);
    m_hudCamera = vsg::Camera::create(hudOrtho, hudLookAt, vsg::ViewportState::create(extent));
    return true;
}

void MapRenderer::BindViewer(vsg::ref_ptr<vsg::Viewer> viewer)
{
    m_viewer = std::move(viewer);
}

bool MapRenderer::SetupVisualDepth()
{
    auto scene = m_worldGroup ? vsg::ref_ptr<vsg::Node>(m_worldGroup) : vsg::ref_ptr<vsg::Node>(m_sceneRoot);
    return m_window && scene && m_visualDepth.Setup(m_window, scene);
}

bool MapRenderer::CompileVisualDepth()
{
    return m_viewer && m_visualDepth.Compile(m_viewer.get());
}

void MapRenderer::CaptureVisualDepths()
{
    if(!m_scene)
    {
        return;
    }
    std::function<void(ISceneNode*)> collect = [&](ISceneNode* current)
    {
        if(!current)
        {
            return;
        }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current))
        {
            const auto view = visual->ViewPoint();
            const auto eye = visual->PosIsGeo()
                ? GeoMath::GeodeticToEcef(view.stPos.dX, view.stPos.dY, view.stPos.dZ)
                : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
            const double distance = std::max(1000.0, static_cast<double>(view.fDistance));
            constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
            vsg::dvec3 look = eye;
            vsg::dvec3 up(0.0, 0.0, 1.0);
            auto polar = Math::CVecMat::VecPolar((90.0 - view.fAzimuth) * kDeg2Rad, view.fElev * kDeg2Rad, distance);
            if(!polar)
            {
                polar = Math::CVector(0.0, 0.0, distance);
            }
            if(visual->PosIsGeo())
            {
                const auto local = GeoMath::LocalToWorldMatrix(view.stPos.dX, view.stPos.dY, eye);
                const vsg::dvec3 offset(
                    local[0][0] * polar.GetX() + local[1][0] * polar.GetY() + local[2][0] * polar.GetZ(),
                    local[0][1] * polar.GetX() + local[1][1] * polar.GetY() + local[2][1] * polar.GetZ(),
                    local[0][2] * polar.GetX() + local[1][2] * polar.GetY() + local[2][2] * polar.GetZ());
                look = eye + offset;
                up = vsg::dvec3(local[2][0], local[2][1], local[2][2]);
            }
            else
            {
                look = eye + vsg::dvec3(polar.GetX(), polar.GetY(), polar.GetZ());
            }
            m_visualDepth.SetLook(eye, look, up, visual->Fovy(), visual->Aspect(),
                                  std::max(1.0, distance * 1.0e-4),
                                  distance + 2.0 * GeoMath::SemiMajorAxis());
            if(m_visualDepth.Capture())
            {
                m_visualDepthMaps[visual] = m_visualDepth.Depth();
            }
        }
        if(auto* mapNode = dynamic_cast<CMapImpl*>(current)) { for(auto* child : mapNode->Snapshot().children) collect(child); }
        if(auto* group = dynamic_cast<CSceneGroupImpl*>(current)) { for(auto* child : group->Children()) collect(child); }
        if(auto* flash = dynamic_cast<CFlashGroupImpl*>(current)) { for(auto* child : flash->Children()) collect(child); }
        if(auto* scale = dynamic_cast<CScaleGroupImpl*>(current)) { for(auto* child : scale->Children()) collect(child); }
        if(auto* lod = dynamic_cast<CLodGroupImpl*>(current)) { for(auto* child : lod->Children()) collect(child); }
        if(auto* camera = dynamic_cast<CCameraGroupImpl*>(current)) { for(auto* child : camera->Children()) collect(child); }
        if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(current)) { for(auto* child : attitude->Children()) collect(child); }
        if(auto* screen = dynamic_cast<CScreenGroupImpl*>(current)) { for(auto* child : screen->Children()) collect(child); }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current)) { for(auto* child : visual->Children()) collect(child); }
        if(auto* satellite = dynamic_cast<CSatelliteImpl*>(current)) { for(auto* child : satellite->Children()) collect(child); }
        if(auto* env = dynamic_cast<CSpaceEnvImpl*>(current)) { for(auto* child : env->Children()) collect(child); }
        if(auto* location = dynamic_cast<CMapLocationImpl*>(current)) { collect(location->SceneNode()); }
    };
    if(m_scene->userRoot())
    {
        collect(m_scene->userRoot());
    }
    if(m_scene->mapImpl())
    {
        collect(m_scene->mapImpl());
    }
}

bool MapRenderer::TakeCompileRequest()
{
    const bool needed = m_compileNeeded;
    m_compileNeeded = false;
    return needed;
}

bool MapRenderer::TakeWorldInitRequest()
{
    const bool needed = m_worldInitNeeded;
    m_worldInitNeeded = false;
    return needed;
}

void MapRenderer::Match()
{
    MatchScene();
    if(m_scene && m_scene->mapImpl())
    {
        const auto map = m_scene->mapImpl()->Snapshot();
        MatchMap(map);
        if(m_scene->mainQtWindow() && m_scene->mainQtWindow()->mainView())
        {
            MatchView(map, m_scene->mainQtWindow()->mainView()->Snapshot());
        }
        MatchSky(map);
        MatchPlanets(map);
        MatchLighting(map);
        MatchAtmosphereShading();
        MatchFlatRegions();
        MatchPlots();
        if(m_scene->userRoot())
        {
            double nearest = 1.0e30;
            double farthest = 0.0;
            MatchCameraClip(m_scene->userRoot(), nearest, farthest);
            if(nearest < 1.0e29 && m_camera)
            {
                if(auto* perspective = dynamic_cast<vsg::Perspective*>(m_camera->projectionMatrix.get()))
                {
                    perspective->nearDistance = std::min(perspective->nearDistance, std::max(1.0, nearest * 0.5));
                    perspective->farDistance = std::max(perspective->farDistance, farthest * 1.5);
                }
            }
            MatchAlwaysOnTop(m_scene->userRoot(), false);
        }
        if(m_scene->mapImpl())
        {
            const bool mapOnTop = m_scene->mapImpl()->IsAlwasOnTop();
            for(auto* child : m_scene->mapImpl()->Snapshot().children)
            {
                MatchAlwaysOnTop(child, mapOnTop);
            }
        }
        SyncAlwaysOnTopOverlay();
        if(m_scene->userRoot())
        {
            MatchNodeAbilities(m_scene->userRoot());
            MatchVisualGroups(m_scene->userRoot());
        }
    }
    else if(m_scene && m_scene->mainQtWindow() && m_scene->mainQtWindow()->mainView())
    {
        MatchView(MapBusinessState{}, m_scene->mainQtWindow()->mainView()->Snapshot());
    }
    MatchHud();
    MatchScreenLabels();
}

void MapRenderer::MatchScene()
{
    if(!m_scene || !m_sceneRoot)
    {
        return;
    }
    if(auto* root = m_scene->userRoot())
    {
        root->Init();
        if(auto* osg = root->AsOsgSceneNode())
        {
            auto node = vsg::ref_ptr<vsg::Node>(osg->GetRealNode());
            const auto& children = m_sceneRoot->children;
            const bool attached = std::find(children.begin(), children.end(), node) != children.end();
            if(!attached)
            {
                m_sceneRoot->addChild(node);
            }
        }
        SyncGroup(dynamic_cast<vsg::Group*>(root->GetRealNode()), root->Children(), nullptr);
    }
}

void MapRenderer::MatchMap(const MapBusinessState& state)
{
    if(!m_scene || !m_scene->mapImpl())
    {
        return;
    }
    auto* map = m_scene->mapImpl();
    map->Init();
    auto* mapGroup = dynamic_cast<vsg::Group*>(map->GetRealNode());
    if(!mapGroup)
    {
        return;
    }

    bool imagery = true;
    for(const auto& layer : state.layers)
    {
        if(layer.name == "earth-image")
        {
            imagery = layer.visible;
        }
    }
    if(!m_worldReady || state.worldRevision != m_appliedWorldRevision || imagery != m_appliedImagery)
    {
        RebuildWorld(state, imagery);
        m_appliedWorldRevision = state.worldRevision;
        m_appliedImagery = imagery;
        m_worldReady = true;
        m_compileNeeded = true;
        m_appliedAtmosphere = false;
    }
    MatchAtmosphere(state.atmosphere && state.type != MAP_2D);
    if(m_appliedAtmosphere)
    {
        m_appliedSunDir = vsg::dvec3(0.0, 0.0, 0.0);
    }

    SyncGroup(mapGroup, state.children, m_worldGroup.get());
}

void MapRenderer::MatchAtmosphere(bool visible)
{
    if(!m_worldGroup || visible == m_appliedAtmosphere)
    {
        return;
    }
    m_appliedAtmosphere = visible;
    auto& children = m_worldGroup->children;
    if(!visible)
    {
        children.erase(std::remove(children.begin(), children.end(), m_atmosphere), children.end());
        return;
    }
    if(!m_atmosphere)
    {
        m_atmosphere = CreateAtmosphereShell();
        m_atmosphereColors = {};
        m_atmosphereVertices = {};
        class CaptureAtmosphere : public vsg::Visitor
        {
        public:
            vsg::ref_ptr<vsg::vec4Array> colors;
            vsg::ref_ptr<vsg::vec3Array> vertices;
            void apply(vsg::VertexIndexDraw& draw) override
            {
                if(draw.arrays.size() >= 4)
                {
                    vertices = draw.arrays[0]->data->cast<vsg::vec3Array>();
                    colors = draw.arrays[3]->data->cast<vsg::vec4Array>();
                }
            }
        } capture;
        if(m_atmosphere)
        {
            m_atmosphere->accept(capture);
            m_atmosphereColors = capture.colors;
            m_atmosphereVertices = capture.vertices;
        }
    }
    if(m_atmosphere)
    {
        children.push_back(m_atmosphere);
        m_compileNeeded = true;
        ApplyDepthWriteOff(m_atmosphere);
    }
}

void MapRenderer::MatchView(const MapBusinessState& map, const ViewBusinessState& view)
{
    const bool map2d = map.type == MAP_2D;
    const bool typeChanged = m_appliedType != map.type;
    int width = view.width;
    int height = view.height;
    if(m_window)
    {
        const auto extent = m_window->extent2D();
        if(extent.width > 0 && extent.height > 0)
        {
            width = static_cast<int>(extent.width);
            height = static_cast<int>(extent.height);
        }
    }
    const bool sizeChanged = m_appliedWidth != width || m_appliedHeight != height;
    if(typeChanged || sizeChanged || m_appliedWidth == 0)
    {
        ApplyProjection(map2d, width, height);
        ApplyHudProjection(width, height);
        m_appliedWidth = width;
        m_appliedHeight = height;
    }
    if(typeChanged || view.homeRevision != m_appliedHomeRevision || m_appliedHomeRevision == 0)
    {
        LookAt(view.viewPoint, map2d);
        m_appliedHomeRevision = view.homeRevision;
    }
    m_appliedType = map.type;
}

void MapRenderer::RebuildWorld(const MapBusinessState& state, bool imagery)
{
    if(!m_worldGroup)
    {
        m_worldGroup = vsg::Group::create();
    }
    m_worldGroup->children.clear();
    m_worldNode = {};

    vsg::ref_ptr<vsg::Node> content;
    if(!state.userMapPath.empty())
    {
        content = BuildUserWorld(state.userMapPath);
    }
    if(!content)
    {
        content = BuildDefaultWorld(state.imageryDir.empty() ? ResolveImageryTemplate() : state.imageryDir, imagery);
    }
    if(content)
    {
        m_worldGroup->addChild(content);
    }
    m_worldInitNeeded = static_cast<bool>(m_worldNode);
}

void MapRenderer::ApplyProjection(bool map2d, int width, int height)
{
    if(!m_camera)
    {
        return;
    }
    width = std::max(1, width);
    height = std::max(1, height);
    const double aspect = static_cast<double>(width) / static_cast<double>(height);
    if(map2d)
    {
        const double halfH = 12000000.0;
        const double halfW = halfH * aspect;
        m_camera->projectionMatrix = vsg::Orthographic::create(-halfW, halfW, -halfH, halfH, 1.0, 80000000.0);
    }
    else
    {
        m_camera->projectionMatrix = vsg::Perspective::create(30.0, aspect, 100.0, 2.0e11);
    }
    if(m_camera->viewportState)
    {
        m_camera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
    if(m_skyCamera)
    {
        m_skyCamera->projectionMatrix = vsg::Perspective::create(30.0, aspect, 0.05, 2.0);
        if(m_skyCamera->viewportState)
        {
            m_skyCamera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
        }
    }
}

void MapRenderer::LookAt(const SceneViewPoint& point, bool map2d)
{
    if(!m_camera)
    {
        return;
    }
    const auto target = GeoMath::GeodeticToEcef(point.stPos.dX, point.stPos.dY, 0.0);
    const auto local = GeoMath::LocalToWorldMatrix(point.stPos.dX, point.stPos.dY, target);
    const vsg::dvec3 east(local[0][0], local[0][1], local[0][2]);
    const vsg::dvec3 north(local[1][0], local[1][1], local[1][2]);
    const vsg::dvec3 up(local[2][0], local[2][1], local[2][2]);
    constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
    const double elev = map2d ? 90.0 : std::clamp(static_cast<double>(point.fElev), -89.9, 90.0);
    const double az = static_cast<double>(point.fAzimuth) * kDeg2Rad;
    const double distance = std::max(1.0, static_cast<double>(point.fDistance));
    const vsg::dvec3 heading = east * std::sin(az) + north * std::cos(az);
    const vsg::dvec3 toEye = -heading * std::cos(elev * kDeg2Rad) + up * std::sin(elev * kDeg2Rad);
    auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>();
    if(!lookAt)
    {
        lookAt = vsg::LookAt::create();
        m_camera->viewMatrix = lookAt;
    }
    lookAt->eye = target + toEye * distance;
    lookAt->center = target;
    lookAt->up = elev > 89.0 ? heading : up;
}

double MapRenderer::MetersPerPixel(const vsg::dvec3& ecef) const
{
    const double height = std::max(1, m_appliedHeight);
    if(!m_camera)
    {
        return 1.0;
    }
    if(auto ortho = m_camera->projectionMatrix.cast<vsg::Orthographic>())
    {
        return (ortho->top - ortho->bottom) / height;
    }
    if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
    {
        constexpr double kTanHalfFov = 0.2679491924311228;
        return vsg::length(lookAt->eye - ecef) * 2.0 * kTanHalfFov / height;
    }
    return 1.0;
}

void MapRenderer::UpdateViewDependent(double distance)
{
    if(!m_camera)
    {
        return;
    }
    if(distance <= 0.0)
    {
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            distance = vsg::length(lookAt->eye - lookAt->center);
        }
    }
    distance = std::max(1.0, distance);
    if(auto ortho = m_camera->projectionMatrix.cast<vsg::Orthographic>())
    {
        constexpr double kTanHalfFov = 0.2679491924311228;
        const double aspect = static_cast<double>(std::max(1, m_appliedWidth)) / std::max(1, m_appliedHeight);
        const double halfH = distance * kTanHalfFov;
        ortho->left = -halfH * aspect;
        ortho->right = halfH * aspect;
        ortho->bottom = -halfH;
        ortho->top = halfH;
        ortho->nearDistance = 1.0;
        ortho->farDistance = distance + 4.0 * GeoMath::SemiMajorAxis();
    }

    for(auto& [node, sized] : m_screenSized)
    {
        const double radius = sized.pixels * MetersPerPixel(sized.ecef);
        vsg::dmat4 billboard;
        if(m_camera)
        {
            if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
            {
                auto zAxis = lookAt->eye - sized.ecef;
                if(vsg::length(zAxis) < 1.0e-6)
                {
                    zAxis = vsg::dvec3(0.0, 0.0, 1.0);
                }
                zAxis = vsg::normalize(zAxis);
                auto xAxis = vsg::cross(lookAt->up, zAxis);
                if(vsg::length(xAxis) < 1.0e-6)
                {
                    xAxis = vsg::dvec3(1.0, 0.0, 0.0);
                }
                xAxis = vsg::normalize(xAxis);
                const auto yAxis = vsg::normalize(vsg::cross(zAxis, xAxis));
                billboard = vsg::dmat4(
                    xAxis.x, xAxis.y, xAxis.z, 0.0,
                    yAxis.x, yAxis.y, yAxis.z, 0.0,
                    zAxis.x, zAxis.y, zAxis.z, 0.0,
                    0.0, 0.0, 0.0, 1.0);
            }
        }
        sized.transform->matrix = vsg::translate(sized.ecef) * billboard * vsg::scale(radius, radius, radius);
    }
    for(auto& sized : m_planetStars)
    {
        if(!sized.transform)
        {
            continue;
        }
        const double radius = sized.pixels * MetersPerPixel(sized.ecef);
        vsg::dmat4 billboard;
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            auto zAxis = lookAt->eye - sized.ecef;
            if(vsg::length(zAxis) < 1.0e-6)
            {
                zAxis = vsg::dvec3(0.0, 0.0, 1.0);
            }
            zAxis = vsg::normalize(zAxis);
            auto xAxis = vsg::cross(lookAt->up, zAxis);
            if(vsg::length(xAxis) < 1.0e-6)
            {
                xAxis = vsg::dvec3(1.0, 0.0, 0.0);
            }
            xAxis = vsg::normalize(xAxis);
            const auto yAxis = vsg::normalize(vsg::cross(zAxis, xAxis));
            billboard = vsg::dmat4(
                xAxis.x, xAxis.y, xAxis.z, 0.0,
                yAxis.x, yAxis.y, yAxis.z, 0.0,
                zAxis.x, zAxis.y, zAxis.z, 0.0,
                0.0, 0.0, 0.0, 1.0);
        }
        sized.transform->matrix = vsg::translate(sized.ecef) * billboard * vsg::scale(radius, radius, radius);
    }

    constexpr double kTanHalfFov = 0.2679491924311228;
    const double centerMeters = distance * 2.0 * kTanHalfFov / std::max(1, m_appliedHeight);
    const int bucket = static_cast<int>(std::floor(std::log2(centerMeters) * 2.0));
    if(bucket != m_lineBucket)
    {
        m_lineBucket = bucket;
        m_linePixelMeters = std::pow(2.0, bucket * 0.5);
        for(auto it = m_appliedPlotRevision.begin(); it != m_appliedPlotRevision.end();)
        {
            if(dynamic_cast<CLineImpl*>(it->first) || dynamic_cast<CPolygonImpl*>(it->first)
               || dynamic_cast<CSatelliteImpl*>(it->first) || dynamic_cast<COribitImpl*>(it->first))
            {
                it = m_appliedPlotRevision.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
}

void MapRenderer::SyncGroup(vsg::Group* parent, const std::vector<ISceneNode*>& children, vsg::Node* keepFirst)
{
    if(!parent)
    {
        return;
    }
    vsg::Group::Children desired;
    if(keepFirst)
    {
        desired.push_back(vsg::ref_ptr<vsg::Node>(keepFirst));
    }
    for(auto* child : children)
    {
        if(!child)
        {
            continue;
        }
        if(auto* osg = child->AsOsgSceneNode())
        {
            osg->Init();
            if(auto* node = osg->GetRealNode())
            {
                desired.push_back(vsg::ref_ptr<vsg::Node>(node));
            }
        }
    }
    if(parent->children != desired)
    {
        parent->children = std::move(desired);
        m_compileNeeded = true;
    }
}

vsg::ref_ptr<vsg::Node> MapRenderer::BuildDefaultWorld(const std::string& imageryDir, bool imagery)
{
    EnsureTmsDescriptor(imageryDir);
    const std::string ellipsoidDir = GetDataPath() + "Earth/ellipsoid";
    WriteEllipsoidTileset(ellipsoidDir);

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

    return vsg::read_cast<vsg::Node>(path, SceneOptions());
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

namespace
{
vsg::dvec3 ToEcef(const ScenePos& pos)
{
    return GeoMath::GeodeticToEcef(pos.dX, pos.dY, pos.dZ);
}

vsg::vec4 ToColor(const SceneColor& color)
{
    return vsg::vec4(color.fR, color.fG, color.fB, color.fA);
}

vsg::ref_ptr<vsg::Node> CreateColorSphere(const vsg::dvec3& center, float radius, const SceneColor& color)
{
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    vsg::GeometryInfo geom;
    geom.position = vsg::vec3(static_cast<float>(center.x), static_cast<float>(center.y), static_cast<float>(center.z));
    geom.dx.set(radius * 2.0f, 0.0f, 0.0f);
    geom.dy.set(0.0f, radius * 2.0f, 0.0f);
    geom.dz.set(0.0f, 0.0f, radius * 2.0f);
    geom.color = ToColor(color);
    auto sphere = builder->createSphere(geom, state);
    ApplyPbrMaterial(sphere, color, 0.10f, 0.42f, false);
    return sphere;
}

vsg::ref_ptr<vsg::Node> CreateEcefRibbon(const std::vector<vsg::dvec3>& points, float width, const SceneColor& color)
{
    if(points.size() < 2)
    {
        return {};
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, color, 0.18f, 0.38f, true);
    for(size_t i = 0; i + 1 < points.size(); ++i)
    {
        const auto& a = points[i];
        const auto& b = points[i + 1];
        const auto delta = b - a;
        const double length = vsg::length(delta);
        if(length < 1.0)
        {
            continue;
        }
        const auto center = (a + b) * 0.5;
        auto side = vsg::cross(vsg::normalize(delta), vsg::normalize(center));
        if(vsg::length(side) < 1.0e-6)
        {
            side = vsg::dvec3(1.0, 0.0, 0.0);
        }
        side = vsg::normalize(side);
        vsg::GeometryInfo geom;
        geom.position = vsg::vec3(static_cast<float>(center.x), static_cast<float>(center.y), static_cast<float>(center.z));
        geom.dx = vsg::vec3(static_cast<float>(side.x * width), static_cast<float>(side.y * width), static_cast<float>(side.z * width));
        geom.dy = geom.dx;
        geom.dz = vsg::vec3(static_cast<float>(delta.x), static_cast<float>(delta.y), static_cast<float>(delta.z));
        geom.color = ToColor(color);
        if(auto cylinder = builder->createCylinder(geom, state))
        {
            group->addChild(TakeGeometry(cylinder));
        }
    }
    return group->children.empty() ? vsg::ref_ptr<vsg::Node>{} : vsg::ref_ptr<vsg::Node>(group);
}

vsg::ref_ptr<vsg::Node> CreateRibbon(const std::vector<ScenePos>& points, float width, const SceneColor& color)
{
    if(points.size() < 2)
    {
        return {};
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, color, 0.08f, 0.46f, false);
    for(size_t i = 0; i + 1 < points.size(); ++i)
    {
        const auto a = ToEcef(points[i]);
        const auto b = ToEcef(points[i + 1]);
        const auto delta = b - a;
        const double length = vsg::length(delta);
        if(length < 1.0)
        {
            continue;
        }
        const auto center = (a + b) * 0.5;
        auto side = vsg::cross(vsg::normalize(delta), vsg::normalize(center));
        if(vsg::length(side) < 1.0e-6)
        {
            side = vsg::dvec3(1.0, 0.0, 0.0);
        }
        side = vsg::normalize(side);
        vsg::GeometryInfo geom;
        geom.position = vsg::vec3(static_cast<float>(center.x), static_cast<float>(center.y), static_cast<float>(center.z));
        geom.dx = vsg::vec3(static_cast<float>(side.x * width), static_cast<float>(side.y * width), static_cast<float>(side.z * width));
        geom.dy = geom.dx;
        geom.dz = vsg::vec3(static_cast<float>(delta.x), static_cast<float>(delta.y), static_cast<float>(delta.z));
        geom.color = ToColor(color);
        if(auto cylinder = builder->createCylinder(geom, state))
        {
            group->addChild(TakeGeometry(cylinder));
        }
    }
    return group->children.empty() ? vsg::ref_ptr<vsg::Node>{} : vsg::ref_ptr<vsg::Node>(group);
}

vsg::ref_ptr<vsg::Data> CreateRgbaTexture(const QImage& picture)
{
    if(picture.isNull())
    {
        return {};
    }
    const QImage image = picture.convertToFormat(QImage::Format_RGBA8888);
    auto data = vsg::ubvec4Array2D::create(static_cast<uint32_t>(image.width()),
                                          static_cast<uint32_t>(image.height()));
    data->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
    data->properties.dataVariance = vsg::STATIC_DATA;
    for(int y = 0; y < image.height(); ++y)
    {
        const auto* line = reinterpret_cast<const uchar*>(image.constScanLine(y));
        for(int x = 0; x < image.width(); ++x)
        {
            (*data)(static_cast<uint32_t>(x), static_cast<uint32_t>(y)) =
                vsg::ubvec4(line[x * 4], line[x * 4 + 1], line[x * 4 + 2], line[x * 4 + 3]);
        }
    }
    return data;
}

QImage LoadPicture(const std::string& path)
{
    QImage picture;
    if(path.empty())
    {
        return picture;
    }
    QString file = QString::fromStdString(path);
    if(!QFileInfo(file).isAbsolute())
    {
        file = QString::fromStdString(GetDataPath()) + file;
    }
    picture.load(file);
    return picture;
}

vsg::ref_ptr<vsg::Node> CreatePbrTexturedQuad(const vsg::dvec3& origin,
                                             const vsg::dvec3& dx,
                                             const vsg::dvec3& dy,
                                             vsg::ref_ptr<vsg::Data> texture,
                                             const SceneColor& tint,
                                             bool emissive = false)
{
    if(!texture)
    {
        return {};
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = true;
    state.two_sided = true;
    state.image = texture;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, tint, 0.0f, 0.85f, emissive);
    vsg::GeometryInfo geom;
    geom.position = vsg::vec3(static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z));
    geom.dx = vsg::vec3(static_cast<float>(dx.x), static_cast<float>(dx.y), static_cast<float>(dx.z));
    geom.dy = vsg::vec3(static_cast<float>(dy.x), static_cast<float>(dy.y), static_cast<float>(dy.z));
    geom.color = ToColor(tint);
    if(auto quad = builder->createQuad(geom, state))
    {
        group->addChild(TakeGeometry(quad));
    }
    return group->children.empty() ? vsg::ref_ptr<vsg::Node>{} : vsg::ref_ptr<vsg::Node>(group);
}

bool UnsupportedModelExtension(const QString& path)
{
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == "ive" || suffix == "flt";
}

QString FindOsgConv()
{
    const QStringList candidates{
        QString::fromStdString(GetExePath()) + "osgconv.exe",
        QString::fromStdString(GetExePath()) + "tools/osgconv.exe",
        "E:/Code/Git/MJY/NewGL3/bin/osgconv.exe"
    };
    for(const auto& candidate : candidates)
    {
        if(QFileInfo::exists(candidate))
        {
            return candidate;
        }
    }
    return {};
}

bool ConvertModelWithOsgConv(const QString& source, const QString& dest)
{
    const QString tool = FindOsgConv();
    if(tool.isEmpty() || !QFileInfo::exists(source))
    {
        return false;
    }
    QDir().mkpath(QFileInfo(dest).absolutePath());
    QProcess process;
    process.start(tool, {source, dest});
    return process.waitForFinished(30000) && process.exitCode() == 0 && QFileInfo::exists(dest);
}

vsg::ref_ptr<vsg::Data> MakeTextValue(const std::string& utf8)
{
    const auto wide = QString::fromUtf8(utf8.data(), static_cast<int>(utf8.size())).toStdWString();
    return vsg::wstringValue::create(wide);
}

vsg::dmat4 SatelliteLocalToWorld(const vsg::dvec3& ecef)
{
    auto nadir = -vsg::normalize(ecef);
    if(vsg::length(nadir) < 1.0e-6)
    {
        nadir = vsg::dvec3(0.0, 0.0, -1.0);
    }
    auto xAxis = vsg::cross(vsg::dvec3(0.0, 0.0, 1.0), nadir);
    if(vsg::length(xAxis) < 1.0e-6)
    {
        xAxis = vsg::dvec3(1.0, 0.0, 0.0);
    }
    else
    {
        xAxis = vsg::normalize(xAxis);
    }
    const auto yAxis = vsg::normalize(vsg::cross(nadir, xAxis));
    const vsg::dmat4 rotation(
        xAxis.x, xAxis.y, xAxis.z, 0.0,
        yAxis.x, yAxis.y, yAxis.z, 0.0,
        nadir.x, nadir.y, nadir.z, 0.0,
        0.0, 0.0, 0.0, 1.0);
    return vsg::translate(ecef) * rotation;
}

vsg::ref_ptr<vsg::Node> LoadReadableModel(const std::string& path)
{
    if(path.empty())
    {
        return {};
    }
    static std::unordered_map<std::string, vsg::ref_ptr<vsg::Node>> cache;
    if(auto found = cache.find(path); found != cache.end())
    {
        return found->second;
    }
    auto options = SceneOptions();
    const QFileInfo info(QString::fromStdString(path));
    vsg::ref_ptr<vsg::Node> loaded;
    if(!UnsupportedModelExtension(info.filePath()))
    {
        loaded = vsg::read_cast<vsg::Node>(path, options);
    }
    if(!loaded)
    {
        const QString stem = info.absolutePath() + "/" + info.completeBaseName();
        QStringList converted{stem + ".vsgt", stem + ".vsgb", stem + ".gltf", stem + ".glb", stem + ".obj"};
        const QString cacheObj = QString::fromStdString(GetExePath()) + "Cache/models/" + info.completeBaseName() + ".obj";
        if(UnsupportedModelExtension(info.filePath()) || info.suffix().toLower() == "osg" ||
           info.suffix().toLower() == "osgb" || info.suffix().toLower() == "osgt")
        {
            if(!QFileInfo::exists(cacheObj))
            {
                ConvertModelWithOsgConv(info.absoluteFilePath(), cacheObj);
            }
            converted.prepend(cacheObj);
        }
        for(const auto& candidate : converted)
        {
            if(!QFileInfo::exists(candidate) || UnsupportedModelExtension(candidate))
            {
                continue;
            }
            loaded = vsg::read_cast<vsg::Node>(candidate.toStdString(), options);
            if(loaded)
            {
                break;
            }
        }
        if(!loaded)
        {
            qWarning() << "VMap cannot read model" << info.filePath();
        }
    }
    if(loaded)
    {
        ApplyPbrMaterial(loaded, SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.08f, 0.55f, false);
    }
    cache[path] = loaded;
    return loaded;
}

vsg::ref_ptr<vsg::Node> CreateFill(const std::vector<ScenePos>& points, const SceneColor& color)
{
    if(points.size() < 3)
    {
        return {};
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = true;
    state.two_sided = true;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, color, 0.02f, 0.70f, false);

    std::vector<vsg::dvec3> ecef;
    ecef.reserve(points.size());
    for(const auto& point : points)
    {
        ecef.push_back(ToEcef(point));
    }
    const auto origin = ecef.front();
    const uint32_t vertexCount = static_cast<uint32_t>(ecef.size());
    auto vertices = vsg::vec3Array::create(vertexCount);
    auto normals = vsg::vec3Array::create(vertexCount);
    auto texcoords = vsg::vec2Array::create(vertexCount);
    auto colors = vsg::vec4Array::create(vertexCount);
    const auto fill = ToColor(color);
    for(uint32_t i = 0; i < vertexCount; ++i)
    {
        const auto local = ecef[i] - origin;
        (*vertices)[i] = vsg::vec3(static_cast<float>(local.x), static_cast<float>(local.y), static_cast<float>(local.z));
        const auto n = vsg::normalize(ecef[i]);
        (*normals)[i] = vsg::vec3(static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z));
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        (*colors)[i] = fill;
    }
    auto indices = vsg::uintArray::create((vertexCount - 2) * 3);
    uint32_t cursor = 0;
    for(uint32_t i = 1; i + 1 < vertexCount; ++i)
    {
        (*indices)[cursor++] = 0;
        (*indices)[cursor++] = i;
        (*indices)[cursor++] = i + 1;
    }
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);

    auto transform = vsg::MatrixTransform::create();
    transform->matrix = vsg::translate(origin);
    transform->addChild(group);
    return transform;
}

class DistanceLod : public vsg::Inherit<vsg::Group, DistanceLod>
{
public:
    vsg::dvec3 center;
    std::vector<float> levels;
    bool screenPixel{false};
    double boundRadius{1.0};
    double viewportHeight{720.0};
    double fovY{30.0};

    void traverse(vsg::RecordTraversal& visitor) const override
    {
        if(children.empty())
        {
            return;
        }
        const vsg::dmat4& modelview = visitor.getState()->modelviewMatrixStack.top();
        const double distance = std::max(1.0, vsg::length(modelview * center));
        size_t index = 0;
        if(screenPixel)
        {
            const double halfFov = std::max(1.0e-4, fovY * 0.5 * 3.14159265358979323846 / 180.0);
            const double pixels = boundRadius / distance * viewportHeight / std::tan(halfFov);
            for(size_t i = 0; i < levels.size() && i + 1 < children.size(); ++i)
            {
                if(pixels < levels[i])
                {
                    index = i + 1;
                }
            }
        }
        else
        {
            for(size_t i = 0; i < levels.size() && i + 1 < children.size(); ++i)
            {
                if(distance > levels[i])
                {
                    index = i + 1;
                }
            }
        }
        children[std::min(index, children.size() - 1)]->accept(visitor);
    }
    using vsg::Group::traverse;
};

vsg::ref_ptr<vsg::Node> CreateSensorFrustum(const std::vector<vsg::vec3>& base, const SceneColor& color)
{
    if(base.size() < 3)
    {
        return {};
    }
    auto builder = CreatePbrBuilder();
    vsg::StateInfo state;
    InitPbrState(state);
    state.blending = color.fA < 0.999f;
    state.two_sided = true;
    auto group = CreatePbrStateGroup(builder, state);
    if(!group)
    {
        return {};
    }
    ApplyPbrMaterial(group, color, 0.12f, 0.40f, true);

    const uint32_t count = static_cast<uint32_t>(base.size());
    const uint32_t apex = count;
    const uint32_t capCenter = count + 1;
    auto vertices = vsg::vec3Array::create(count + 2);
    auto normals = vsg::vec3Array::create(count + 2);
    auto texcoords = vsg::vec2Array::create(count + 2);
    auto colors = vsg::vec4Array::create(count + 2);
    vsg::vec3 center(0.0f, 0.0f, 0.0f);
    for(uint32_t i = 0; i < count; ++i)
    {
        center += base[i];
    }
    center = center / static_cast<float>(count);
    const auto fill = ToColor(color);
    for(uint32_t i = 0; i < count; ++i)
    {
        (*vertices)[i] = base[i];
        (*normals)[i] = vsg::normalize(base[i] - center + vsg::vec3(0.0f, 0.0f, 1.0e-3f));
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        (*colors)[i] = fill;
    }
    (*vertices)[apex] = vsg::vec3(0.0f, 0.0f, 0.0f);
    (*normals)[apex] = vsg::vec3(0.0f, 0.0f, -1.0f);
    (*vertices)[capCenter] = center;
    (*normals)[capCenter] = vsg::vec3(0.0f, 0.0f, 1.0f);
    for(uint32_t i : {apex, capCenter})
    {
        (*texcoords)[i] = vsg::vec2(0.0f, 0.0f);
        (*colors)[i] = fill;
    }

    auto indices = vsg::uintArray::create(count * 6);
    uint32_t cursor = 0;
    for(uint32_t i = 0; i < count; ++i)
    {
        const uint32_t next = (i + 1) % count;
        (*indices)[cursor++] = apex;
        (*indices)[cursor++] = i;
        (*indices)[cursor++] = next;
        (*indices)[cursor++] = capCenter;
        (*indices)[cursor++] = next;
        (*indices)[cursor++] = i;
    }
    auto draw = vsg::VertexIndexDraw::create();
    draw->assignArrays({vertices, normals, texcoords, colors});
    draw->assignIndices(indices);
    draw->indexCount = static_cast<uint32_t>(indices->size());
    draw->instanceCount = 1;
    group->addChild(draw);
    return group;
}

void AttachChild(vsg::Group* parent, ISceneNode* child)
{
    if(!parent || !child)
    {
        return;
    }
    if(auto* osg = child->AsOsgSceneNode())
    {
        osg->Init();
        if(auto* node = osg->GetRealNode())
        {
            parent->addChild(vsg::ref_ptr<vsg::Node>(node));
        }
    }
}
}

void MapRenderer::MatchPlots()
{
    if(!m_scene)
    {
        return;
    }
    if(m_scene->mapImpl())
    {
        for(auto* child : m_scene->mapImpl()->Snapshot().children)
        {
            MatchPlotNode(child);
        }
    }
    if(m_scene->userRoot())
    {
        MatchPlotNode(m_scene->userRoot());
    }
}

void MapRenderer::MatchPlotNode(ISceneNode* node)
{
    if(!node)
    {
        return;
    }
    auto matchGroup = [this](ISceneNode* groupNode, const std::vector<ISceneNode*>& children)
    {
        if(auto* osg = groupNode ? groupNode->AsOsgSceneNode() : nullptr)
        {
            osg->Init();
            SyncGroup(dynamic_cast<vsg::Group*>(osg->GetRealNode()), children, nullptr);
        }
        for(auto* child : children)
        {
            MatchPlotNode(child);
        }
    };
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        matchGroup(group, group->Children());
    }
    else if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        const double hz = std::max(0.1f, flash->GetFlashFreq());
        const auto tick = static_cast<long long>(QDateTime::currentMSecsSinceEpoch() * hz / 500.0);
        const bool on = !flash->IsFlash() || (tick % 2 == 0);
        matchGroup(flash, on ? flash->Children() : std::vector<ISceneNode*>{});
        const int state = on ? 1 : 0;
        if(m_appliedGroupState[flash] != state)
        {
            m_appliedGroupState[flash] = state;
            m_compileNeeded = true;
        }
    }
    else if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        scale->Init();
        double factor = std::max(0.01, scale->Scal());
        if(scale->AutoScal() && m_camera)
        {
            if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
            {
                factor *= std::max(1.0, vsg::length(lookAt->eye) / 20000000.0);
            }
        }
        if(scale->MinScal() > 0.0)
        {
            factor = std::max(factor, scale->MinScal());
        }
        if(scale->MaxScal() > 0.0 && scale->MaxScal() < 1.0e12)
        {
            factor = std::min(factor, scale->MaxScal());
        }
        if(auto* group = dynamic_cast<vsg::Group*>(scale->GetRealNode()))
        {
            vsg::MatrixTransform* transform = nullptr;
            if(!group->children.empty())
            {
                transform = group->children.front()->cast<vsg::MatrixTransform>();
            }
            if(!transform)
            {
                auto created = vsg::MatrixTransform::create();
                group->children.clear();
                group->addChild(created);
                transform = created.get();
                m_compileNeeded = true;
            }
            transform->matrix = vsg::scale(factor, factor, factor);
            const auto children = scale->Children();
            if(transform->children.size() != children.size())
            {
                transform->children.clear();
                for(auto* child : children)
                {
                    AttachChild(transform, child);
                }
                m_compileNeeded = true;
            }
        }
        for(auto* child : scale->Children())
        {
            MatchPlotNode(child);
        }
    }
    else if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        lod->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(lod->GetRealNode()))
        {
            DistanceLod* switcher = nullptr;
            if(!group->children.empty())
            {
                switcher = group->children.front()->cast<DistanceLod>();
            }
            if(!switcher)
            {
                auto created = DistanceLod::create();
                group->children.clear();
                group->addChild(created);
                switcher = created.get();
                m_compileNeeded = true;
            }
            switcher->levels = lod->LevelsInfo();
            switcher->screenPixel = lod->NodeChangeType() == ISceneLodGroup::NODE_SCREEN_PIXEL;
            switcher->viewportHeight = static_cast<double>(std::max(1, m_appliedHeight));
            switcher->fovY = 30.0;
            const bool compileBefore = m_compileNeeded;
            m_compileNeeded = false;
            SyncGroup(switcher, lod->Children(), nullptr);
            for(auto* child : lod->Children())
            {
                MatchPlotNode(child);
            }
            vsg::dvec3 sum;
            int count = 0;
            std::vector<vsg::dvec3> centers;
            for(auto* child : lod->Children())
            {
                vsg::dvec3 center;
                if(TrackCenter(child, center))
                {
                    centers.push_back(center);
                    sum += center;
                    ++count;
                }
            }
            if(count > 0)
            {
                switcher->center = sum / static_cast<double>(count);
                double radius = 1000.0;
                for(const auto& center : centers)
                {
                    radius = std::max(radius, vsg::length(center - switcher->center));
                }
                switcher->boundRadius = radius;
            }
            else
            {
                vsg::ComputeBounds bounds;
                switcher->accept(bounds);
                switcher->center = bounds.bounds.valid() ? (bounds.bounds.min + bounds.bounds.max) * 0.5 : vsg::dvec3();
                if(bounds.bounds.valid())
                {
                    switcher->boundRadius = std::max(1.0, vsg::length(bounds.bounds.max - bounds.bounds.min) * 0.5);
                }
            }
            m_compileNeeded = m_compileNeeded || compileBefore;
        }
    }
    else if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        camera->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(camera->GetRealNode()))
        {
            vsg::Layer* layer = nullptr;
            vsg::Group* content = nullptr;
            if(!group->children.empty())
            {
                layer = group->children.front()->cast<vsg::Layer>();
                if(layer)
                {
                    content = layer->child ? layer->child->cast<vsg::Group>() : nullptr;
                }
            }
            if(!layer || !content || layer->binNumber != camera->RenderIndex())
            {
                auto contentRef = vsg::Group::create();
                content = contentRef.get();
                auto created = vsg::Layer::create(camera->RenderIndex(), 0.0, contentRef);
                group->children.clear();
                group->addChild(created);
                layer = created.get();
                m_compileNeeded = true;
            }
            SyncGroup(content, camera->Children(), nullptr);
        }
        for(auto* child : camera->Children())
        {
            MatchPlotNode(child);
        }
        m_appliedGroupState[camera] = camera->RenderIndex();
    }
    else if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        attitude->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(attitude->GetRealNode()))
        {
            vsg::MatrixTransform* transform = nullptr;
            if(!group->children.empty())
            {
                transform = group->children.front()->cast<vsg::MatrixTransform>();
            }
            if(!transform)
            {
                auto created = vsg::MatrixTransform::create();
                group->children.clear();
                group->addChild(created);
                transform = created.get();
                m_compileNeeded = true;
            }
            const auto pos = attitude->GetPos();
            vsg::dmat4 local(1.0);
            if(!(pos.dX == 0.0 && pos.dY == 0.0 && pos.dZ == 0.0))
            {
                const auto ecef = ToEcef(pos);
                local = GeoMath::LocalToWorldMatrix(pos.dX, pos.dY, ecef);
            }
            const auto pivotPos = attitude->PivotPos();
            const vsg::dvec3 pivot(pivotPos.dX, pivotPos.dY, pivotPos.dZ);
            transform->matrix = local * vsg::translate(pivot) * ToVsgMatrix(attitude->Attitude()) * vsg::translate(-pivot);
            const auto children = attitude->Children();
            if(transform->children.size() != children.size())
            {
                transform->children.clear();
                for(auto* child : children)
                {
                    AttachChild(transform, child);
                }
                m_compileNeeded = true;
            }
        }
        for(auto* child : attitude->Children())
        {
            MatchPlotNode(child);
        }
    }
    else if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        screen->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(screen->GetRealNode()))
        {
            vsg::MatrixTransform* transform = nullptr;
            if(!group->children.empty())
            {
                transform = group->children.front()->cast<vsg::MatrixTransform>();
            }
            if(!transform)
            {
                auto created = vsg::MatrixTransform::create();
                group->children.clear();
                group->addChild(created);
                transform = created.get();
                m_compileNeeded = true;
            }
            if(m_camera)
            {
                if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
                {
                    const auto eye = lookAt->eye;
                    auto zAxis = vsg::normalize(eye);
                    auto xAxis = vsg::normalize(vsg::cross(lookAt->up, zAxis));
                    if(vsg::length(xAxis) < 1.0e-6)
                    {
                        xAxis = vsg::dvec3(1.0, 0.0, 0.0);
                    }
                    const auto yAxis = vsg::normalize(vsg::cross(zAxis, xAxis));
                    transform->matrix = vsg::dmat4(
                        xAxis.x, xAxis.y, xAxis.z, 0.0,
                        yAxis.x, yAxis.y, yAxis.z, 0.0,
                        zAxis.x, zAxis.y, zAxis.z, 0.0,
                        0.0, 0.0, 0.0, 1.0);
                }
            }
            const auto children = screen->Children();
            if(transform->children.size() != children.size())
            {
                transform->children.clear();
                for(auto* child : children)
                {
                    AttachChild(transform, child);
                }
                m_compileNeeded = true;
            }
        }
        for(auto* child : screen->Children())
        {
            MatchPlotNode(child);
        }
    }
    else if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        visual->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(visual->GetRealNode()))
        {
            const auto view = visual->ViewPoint();
            const int signature = static_cast<int>(view.stPos.dX * 1000.0) ^
                                  static_cast<int>(view.stPos.dY * 1000.0) ^
                                  static_cast<int>(view.fDistance) ^
                                  static_cast<int>(visual->Fovy() * 10.0) ^
                                  (visual->PosIsGeo() ? 1 : 0);
            vsg::Node* keep = nullptr;
            if(!group->children.empty() && m_appliedGroupState[visual] == signature)
            {
                keep = group->children.front().get();
            }
            else
            {
                group->children.clear();
                const bool geo = visual->PosIsGeo();
                const auto eye = geo ? ToEcef(view.stPos) : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
                const double distance = std::max(1000.0, static_cast<double>(view.fDistance));
                constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
                vsg::dvec3 look = eye;
                vsg::dvec3 up(0.0, 0.0, 1.0);
                auto polar = Math::CVecMat::VecPolar((90.0 - view.fAzimuth) * kDeg2Rad, view.fElev * kDeg2Rad, distance);
                if(!polar)
                {
                    polar = Math::CVector(0.0, 0.0, distance);
                }
                if(geo)
                {
                    const auto local = GeoMath::LocalToWorldMatrix(view.stPos.dX, view.stPos.dY, eye);
                    const vsg::dvec3 offset(
                        local[0][0] * polar.GetX() + local[1][0] * polar.GetY() + local[2][0] * polar.GetZ(),
                        local[0][1] * polar.GetX() + local[1][1] * polar.GetY() + local[2][1] * polar.GetZ(),
                        local[0][2] * polar.GetX() + local[1][2] * polar.GetY() + local[2][2] * polar.GetZ());
                    look = eye + offset;
                    up = vsg::dvec3(local[2][0], local[2][1], local[2][2]);
                }
                else
                {
                    look = eye + vsg::dvec3(polar.GetX(), polar.GetY(), polar.GetZ());
                }
                auto forward = look - eye;
                if(vsg::length(forward) < 1.0)
                {
                    forward = vsg::dvec3(0.0, 0.0, 1.0);
                }
                forward = vsg::normalize(forward);
                auto right = vsg::cross(forward, up);
                if(vsg::length(right) < 1.0e-6)
                {
                    right = vsg::dvec3(1.0, 0.0, 0.0);
                }
                right = vsg::normalize(right);
                up = vsg::normalize(vsg::cross(right, forward));
                const double halfH = distance * std::tan(std::max(1.0, visual->Fovy()) * 0.5 * kDeg2Rad);
                const double halfW = halfH * std::max(0.1, visual->Aspect());
                const vsg::dvec3 c0 = look - right * halfW + up * halfH;
                const vsg::dvec3 c1 = look + right * halfW + up * halfH;
                const vsg::dvec3 c2 = look + right * halfW - up * halfH;
                const vsg::dvec3 c3 = look - right * halfW - up * halfH;
                const SceneColor frustumColor(1.0f, 0.85f, 0.1f, 0.9f);
                auto frustum = vsg::Group::create();
                const float width = static_cast<float>(std::max(2000.0, distance * 0.01));
                if(auto edge = CreateEcefRibbon({eye, c0}, width, frustumColor)) frustum->addChild(edge);
                if(auto edge = CreateEcefRibbon({eye, c1}, width, frustumColor)) frustum->addChild(edge);
                if(auto edge = CreateEcefRibbon({eye, c2}, width, frustumColor)) frustum->addChild(edge);
                if(auto edge = CreateEcefRibbon({eye, c3}, width, frustumColor)) frustum->addChild(edge);
                if(auto edge = CreateEcefRibbon({c0, c1, c2, c3, c0}, width, frustumColor)) frustum->addChild(edge);
                group->addChild(frustum);
                keep = frustum.get();
                m_appliedGroupState[visual] = signature;
                m_compileNeeded = true;
            }
            SyncGroup(group, visual->Children(), keep);
        }
        for(auto* child : visual->Children())
        {
            MatchPlotNode(child);
        }
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        env->EnsureBackground();
        env->Init();
        SyncGroup(dynamic_cast<vsg::Group*>(env->GetRealNode()), env->Children(), nullptr);
        for(auto* child : env->Children())
        {
            MatchPlotNode(child);
        }
    }
    if(auto* plot = dynamic_cast<CPlotNodeBase*>(node))
    {
        plot->Init();
        const auto revision = plot->Revision();
        auto applied = m_appliedPlotRevision.find(plot);
        if(applied == m_appliedPlotRevision.end() || applied->second != revision)
        {
            RebuildPlot(plot);
            m_appliedPlotRevision[plot] = revision;
            m_compileNeeded = true;
        }
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        satellite->Init();
        if(auto* group = dynamic_cast<vsg::Group*>(satellite->GetRealNode()))
        {
            vsg::Group* attach = nullptr;
            if(!group->children.empty())
            {
                if(auto* transform = group->children.back()->cast<vsg::MatrixTransform>())
                {
                    if(!transform->children.empty())
                    {
                        attach = transform->children.back()->cast<vsg::Group>();
                    }
                }
            }
            if(attach)
            {
                SyncGroup(attach, satellite->Children(), nullptr);
            }
        }
        for(auto* child : satellite->Children())
        {
            MatchPlotNode(child);
        }
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        MatchPlotNode(location->SceneNode());
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        MatchPlotNode(point->DrawPoint());
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        MatchPlotNode(line->DrawLine());
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        MatchPlotNode(polygon->DrawPolygon());
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        MatchPlotNode(mapPolygon3d->DrawPolygon());
    }
}

void MapRenderer::ApplyAlwaysOnTop(vsg::Node* node, bool onTop)
{
    if(!node)
    {
        return;
    }
    ApplyAlwaysOnTopVisitor visitor(onTop);
    node->accept(visitor);
    if(visitor.changed)
    {
        m_compileNeeded = true;
    }
}

void MapRenderer::MatchNodeAbilities(ISceneNode* node)
{
    if(!node)
    {
        return;
    }
    auto restorePlot = [this](ISceneNode* target)
    {
        if(auto* plot = dynamic_cast<CPlotNodeBase*>(target))
        {
            m_appliedPlotRevision.erase(plot);
            RebuildPlot(plot);
            m_appliedPlotRevision[plot] = plot->Revision();
            m_compileNeeded = true;
        }
        else if(auto* osg = target ? target->AsOsgSceneNode() : nullptr)
        {
            ApplyPbrMaterial(osg->GetRealNode(), SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.08f, 0.55f, false);
            m_compileNeeded = true;
        }
    };
    if(auto* common = node->AsCommonSceneNode())
    {
        if(auto* store = NodeAbilityStore::Of(common))
        {
            if(auto* flash = store->Flash())
            {
                const bool active = flash->IsFlash();
                const int frequency = flash->GetFlashFreq();
                bool flashOn = false;
                if(active)
                {
                    if(frequency <= 0)
                    {
                        flashOn = true;
                    }
                    else
                    {
                        auto start = m_flashStartTime.find(node);
                        const float now = std::chrono::duration<float>(std::chrono::steady_clock::now().time_since_epoch()).count();
                        if(start == m_flashStartTime.end())
                        {
                            start = m_flashStartTime.emplace(node, now).first;
                        }
                        const float interval = 1.0f / static_cast<float>(std::min(60, frequency));
                        const float duration = 0.5f * interval;
                        flashOn = std::fmod(now - start->second, interval) < duration;
                    }
                }
                const int phase = flashOn ? 1 : 0;
                const auto applied = m_appliedFlashPhase.find(node);
                if(applied == m_appliedFlashPhase.end() || applied->second != phase)
                {
                    if(flashOn)
                    {
                        if(auto* osg = node->AsOsgSceneNode())
                        {
                            ApplyPlotTint(osg->GetRealNode(), flash->GetFlashColor(), 0.05f, 0.45f, true, m_compileNeeded);
                            m_compileNeeded = true;
                        }
                    }
                    else if(applied != m_appliedFlashPhase.end())
                    {
                        restorePlot(node);
                    }
                    m_appliedFlashPhase[node] = phase;
                }
                else if(flashOn)
                {
                    if(auto* osg = node->AsOsgSceneNode())
                    {
                        ApplyPlotTint(osg->GetRealNode(), flash->GetFlashColor(), 0.05f, 0.45f, true, m_compileNeeded);
                    }
                }
            }
            else if(m_appliedFlashPhase.erase(node) > 0)
            {
                restorePlot(node);
                m_flashStartTime.erase(node);
            }
        }
    }
    auto matchChildren = [this](const std::vector<ISceneNode*>& children)
    {
        for(auto* child : children)
        {
            MatchNodeAbilities(child);
        }
    };
    if(auto* mapNode = dynamic_cast<CMapImpl*>(node)) { matchChildren(mapNode->Snapshot().children); return; }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node)) { matchChildren(group->Children()); return; }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node)) { matchChildren(flash->Children()); return; }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node)) { matchChildren(scale->Children()); return; }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node)) { matchChildren(lod->Children()); return; }
    if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node)) { matchChildren(camera->Children()); return; }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node)) { matchChildren(attitude->Children()); return; }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node)) { matchChildren(screen->Children()); return; }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node)) { matchChildren(visual->Children()); return; }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node)) { matchChildren(satellite->Children()); return; }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node)) { matchChildren(env->Children()); return; }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node)) { MatchNodeAbilities(location->SceneNode()); }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node)) { MatchNodeAbilities(point->DrawPoint()); }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node)) { MatchNodeAbilities(line->DrawLine()); }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node)) { MatchNodeAbilities(polygon->DrawPolygon()); }
    if(auto* polygon3d = dynamic_cast<CMapPolygon3DImpl*>(node)) { MatchNodeAbilities(polygon3d->DrawPolygon()); }
}

void MapRenderer::MatchVisualGroups(ISceneNode* node)
{
    if(!node)
    {
        return;
    }
    std::unordered_set<ISceneNode*> tinted;
    std::function<void(ISceneNode*)> collect = [&](ISceneNode* current)
    {
        if(!current)
        {
            return;
        }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current))
        {
            const auto view = visual->ViewPoint();
            const auto eye = visual->PosIsGeo() ? ToEcef(view.stPos) : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
            const double distance = std::max(1000.0, static_cast<double>(view.fDistance));
            constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
            vsg::dvec3 look = eye;
            vsg::dvec3 up(0.0, 0.0, 1.0);
            auto polar = Math::CVecMat::VecPolar((90.0 - view.fAzimuth) * kDeg2Rad, view.fElev * kDeg2Rad, distance);
            if(!polar)
            {
                polar = Math::CVector(0.0, 0.0, distance);
            }
            if(visual->PosIsGeo())
            {
                const auto local = GeoMath::LocalToWorldMatrix(view.stPos.dX, view.stPos.dY, eye);
                const vsg::dvec3 offset(
                    local[0][0] * polar.GetX() + local[1][0] * polar.GetY() + local[2][0] * polar.GetZ(),
                    local[0][1] * polar.GetX() + local[1][1] * polar.GetY() + local[2][1] * polar.GetZ(),
                    local[0][2] * polar.GetX() + local[1][2] * polar.GetY() + local[2][2] * polar.GetZ());
                look = eye + offset;
                up = vsg::dvec3(local[2][0], local[2][1], local[2][2]);
            }
            else
            {
                look = eye + vsg::dvec3(polar.GetX(), polar.GetY(), polar.GetZ());
            }
            m_visualDepth.SetLook(eye, look, up, visual->Fovy(), visual->Aspect(),
                                  std::max(1.0, distance * 1.0e-4),
                                  distance + 2.0 * GeoMath::SemiMajorAxis());
            for(auto* child : visual->Children())
            {
                vsg::dvec3 target;
                bool haveTarget = false;
                if(auto* point = dynamic_cast<CMapPointImpl*>(child); point && point->DrawPoint() && point->DrawPoint()->GetCount() > 0)
                {
                    target = ToEcef(point->DrawPoint()->Position());
                    haveTarget = true;
                }
                else if(auto* drawPoint = dynamic_cast<CPointImpl*>(child); drawPoint && drawPoint->GetCount() > 0)
                {
                    target = ToEcef(drawPoint->Position());
                    haveTarget = true;
                }
                else if(auto* location = dynamic_cast<CMapLocationImpl*>(child))
                {
                    target = ToEcef(location->GeoPos());
                    haveTarget = true;
                }
                else
                {
                    haveTarget = TrackCenter(child, target);
                }
                if(!haveTarget)
                {
                    continue;
                }
                const auto delta = target - eye;
                const double range = vsg::length(delta);
                bool visible = range > 1.0;
                if(visible)
                {
                    const auto found = m_visualDepthMaps.find(visual);
                    if(found != m_visualDepthMaps.end() && found->second.size() == VisualDepthPass::kSize * VisualDepthPass::kSize)
                    {
                        float depth = 0.0f;
                        float u = 0.0f;
                        float v = 0.0f;
                        if(!m_visualDepth.Sample(target, depth, u, v))
                        {
                            visible = false;
                        }
                        else
                        {
                            const int px = std::clamp(static_cast<int>(u * VisualDepthPass::kSize), 0, static_cast<int>(VisualDepthPass::kSize) - 1);
                            const int py = std::clamp(static_cast<int>(v * VisualDepthPass::kSize), 0, static_cast<int>(VisualDepthPass::kSize) - 1);
                            const float sceneDepth = found->second[static_cast<std::size_t>(py) * VisualDepthPass::kSize + static_cast<std::size_t>(px)];
                            visible = depth + std::max(1.0e-7f, sceneDepth * 0.02f) >= sceneDepth;
                        }
                    }
                    else
                    {
                        auto hit = GeoMath::IntersectEllipsoid(eye, vsg::normalize(delta));
                        visible = !hit || range <= vsg::length(*hit - eye) + 25.0;
                    }
                }
                const SceneColor color = visible ? SceneColor(0.1f, 0.95f, 0.2f, 1.0f) : SceneColor(0.95f, 0.15f, 0.1f, 1.0f);
                if(auto* osg = child->AsOsgSceneNode())
                {
                    ApplyPlotTint(osg->GetRealNode(), color, 0.05f, 0.45f, true, m_compileNeeded);
                    tinted.insert(child);
                }
                if(auto* point = dynamic_cast<CMapPointImpl*>(child); point && point->DrawPoint())
                {
                    if(auto* osg = point->DrawPoint()->AsOsgSceneNode())
                    {
                        ApplyPlotTint(osg->GetRealNode(), color, 0.05f, 0.45f, true, m_compileNeeded);
                        tinted.insert(point->DrawPoint());
                    }
                }
                m_appliedVisualTint[child] = visible ? 1 : 0;
            }
        }
        if(auto* mapNode = dynamic_cast<CMapImpl*>(current)) { for(auto* child : mapNode->Snapshot().children) collect(child); }
        if(auto* group = dynamic_cast<CSceneGroupImpl*>(current)) { for(auto* child : group->Children()) collect(child); }
        if(auto* flash = dynamic_cast<CFlashGroupImpl*>(current)) { for(auto* child : flash->Children()) collect(child); }
        if(auto* scale = dynamic_cast<CScaleGroupImpl*>(current)) { for(auto* child : scale->Children()) collect(child); }
        if(auto* lod = dynamic_cast<CLodGroupImpl*>(current)) { for(auto* child : lod->Children()) collect(child); }
        if(auto* camera = dynamic_cast<CCameraGroupImpl*>(current)) { for(auto* child : camera->Children()) collect(child); }
        if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(current)) { for(auto* child : attitude->Children()) collect(child); }
        if(auto* screen = dynamic_cast<CScreenGroupImpl*>(current)) { for(auto* child : screen->Children()) collect(child); }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(current)) { for(auto* child : visual->Children()) collect(child); }
        if(auto* satellite = dynamic_cast<CSatelliteImpl*>(current)) { for(auto* child : satellite->Children()) collect(child); }
        if(auto* env = dynamic_cast<CSpaceEnvImpl*>(current)) { for(auto* child : env->Children()) collect(child); }
        if(auto* location = dynamic_cast<CMapLocationImpl*>(current)) { collect(location->SceneNode()); }
    };
    collect(node);
    for(auto it = m_appliedVisualTint.begin(); it != m_appliedVisualTint.end();)
    {
        if(tinted.find(it->first) == tinted.end())
        {
            if(auto* point = dynamic_cast<CMapPointImpl*>(it->first); point && point->DrawPoint())
            {
                auto* plot = point->DrawPoint();
                m_appliedPlotRevision.erase(plot);
                RebuildPlot(plot);
                m_appliedPlotRevision[plot] = plot->Revision();
                m_compileNeeded = true;
            }
            else if(auto* plot = dynamic_cast<CPlotNodeBase*>(it->first))
            {
                m_appliedPlotRevision.erase(plot);
                RebuildPlot(plot);
                m_appliedPlotRevision[plot] = plot->Revision();
                m_compileNeeded = true;
            }
            it = m_appliedVisualTint.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void MapRenderer::MatchCameraClip(ISceneNode* node, double& nearest, double& farthest)
{
    if(!node || !m_camera)
    {
        return;
    }
    if(auto* cameraGroup = dynamic_cast<CCameraGroupImpl*>(node))
    {
        cameraGroup->Init();
        if(auto* real = cameraGroup->GetRealNode())
        {
            vsg::ComputeBounds bounds;
            real->accept(bounds);
            if(bounds.bounds.valid())
            {
                if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
                {
                    const auto eye = lookAt->eye;
                    const vsg::dvec3 corners[8] = {
                        {bounds.bounds.min.x, bounds.bounds.min.y, bounds.bounds.min.z},
                        {bounds.bounds.min.x, bounds.bounds.min.y, bounds.bounds.max.z},
                        {bounds.bounds.min.x, bounds.bounds.max.y, bounds.bounds.min.z},
                        {bounds.bounds.min.x, bounds.bounds.max.y, bounds.bounds.max.z},
                        {bounds.bounds.max.x, bounds.bounds.min.y, bounds.bounds.min.z},
                        {bounds.bounds.max.x, bounds.bounds.min.y, bounds.bounds.max.z},
                        {bounds.bounds.max.x, bounds.bounds.max.y, bounds.bounds.min.z},
                        {bounds.bounds.max.x, bounds.bounds.max.y, bounds.bounds.max.z}
                    };
                    for(const auto& corner : corners)
                    {
                        const double distance = vsg::length(corner - eye);
                        nearest = std::min(nearest, distance);
                        farthest = std::max(farthest, distance);
                    }
                }
            }
        }
        for(auto* child : cameraGroup->Children())
        {
            MatchCameraClip(child, nearest, farthest);
        }
        return;
    }
    if(auto* mapNode = dynamic_cast<CMapImpl*>(node)) { for(auto* child : mapNode->Snapshot().children) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node)) { for(auto* child : group->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node)) { for(auto* child : flash->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node)) { for(auto* child : scale->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node)) { for(auto* child : lod->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node)) { for(auto* child : attitude->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node)) { for(auto* child : screen->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node)) { for(auto* child : visual->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node)) { for(auto* child : satellite->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node)) { for(auto* child : env->Children()) MatchCameraClip(child, nearest, farthest); return; }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node)) { MatchCameraClip(location->SceneNode(), nearest, farthest); }
}

void MapRenderer::MatchAlwaysOnTop(ISceneNode* node, bool inherited)
{
    if(!node)
    {
        return;
    }
    bool onTop = inherited;
    if(auto* common = node->AsCommonSceneNode())
    {
        onTop = onTop || common->IsAlwasOnTop();
    }
    if(auto* osg = node->AsOsgSceneNode())
    {
        osg->Init();
        ApplyAlwaysOnTop(osg->GetRealNode(), onTop);
    }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        for(auto* child : group->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        for(auto* child : flash->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        for(auto* child : scale->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        for(auto* child : lod->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        for(auto* child : camera->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        for(auto* child : attitude->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        for(auto* child : screen->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        for(auto* child : visual->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        for(auto* child : satellite->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        for(auto* child : env->Children())
        {
            MatchAlwaysOnTop(child, onTop);
        }
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        MatchAlwaysOnTop(location->SceneNode(), onTop);
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        MatchAlwaysOnTop(point->DrawPoint(), onTop);
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        MatchAlwaysOnTop(line->DrawLine(), onTop);
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        MatchAlwaysOnTop(polygon->DrawPolygon(), onTop);
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        MatchAlwaysOnTop(mapPolygon3d->DrawPolygon(), onTop);
    }
}

void MapRenderer::CollectAlwaysOnTop(ISceneNode* node, bool inherited)
{
    if(!node || !m_onTopRoot)
    {
        return;
    }
    bool onTop = inherited;
    if(auto* common = node->AsCommonSceneNode())
    {
        onTop = onTop || common->IsAlwasOnTop();
    }
    if(onTop && !inherited)
    {
        if(auto* osg = node->AsOsgSceneNode())
        {
            osg->Init();
            if(auto* real = osg->GetRealNode())
            {
                m_onTopRoot->addChild(vsg::ref_ptr<vsg::Node>(real));
            }
        }
        return;
    }
    auto collectChildren = [this, onTop](const std::vector<ISceneNode*>& children)
    {
        for(auto* child : children)
        {
            CollectAlwaysOnTop(child, onTop);
        }
    };
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        collectChildren(group->Children());
        return;
    }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        collectChildren(flash->Children());
        return;
    }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        collectChildren(scale->Children());
        return;
    }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        collectChildren(lod->Children());
        return;
    }
    if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        collectChildren(camera->Children());
        return;
    }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        collectChildren(attitude->Children());
        return;
    }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        collectChildren(screen->Children());
        return;
    }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        collectChildren(visual->Children());
        return;
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        collectChildren(satellite->Children());
        return;
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        collectChildren(env->Children());
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        CollectAlwaysOnTop(location->SceneNode(), onTop);
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        CollectAlwaysOnTop(point->DrawPoint(), onTop);
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        CollectAlwaysOnTop(line->DrawLine(), onTop);
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        CollectAlwaysOnTop(polygon->DrawPolygon(), onTop);
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        CollectAlwaysOnTop(mapPolygon3d->DrawPolygon(), onTop);
    }
}

void MapRenderer::SyncAlwaysOnTopOverlay()
{
    if(!m_sceneRoot || !m_onTopRoot)
    {
        return;
    }
    vsg::Group::Children previous = m_onTopRoot->children;
    m_onTopRoot->children.clear();
    if(m_scene && m_scene->mapImpl())
    {
        for(auto* child : m_scene->mapImpl()->Snapshot().children)
        {
            CollectAlwaysOnTop(child, false);
        }
    }
    if(m_scene && m_scene->userRoot())
    {
        CollectAlwaysOnTop(m_scene->userRoot(), false);
    }
    auto& roots = m_sceneRoot->children;
    if(roots.empty() || roots.back() != m_onTopRoot)
    {
        roots.erase(std::remove(roots.begin(), roots.end(), m_onTopRoot), roots.end());
        roots.push_back(m_onTopRoot);
        m_compileNeeded = true;
    }
    if(previous != m_onTopRoot->children)
    {
        m_compileNeeded = true;
    }
}

bool MapRenderer::TrackCenter(ISceneNode* node, vsg::dvec3& center) const
{
    if(!node)
    {
        return false;
    }
    auto boundsOf = [](ISceneNode* target, vsg::dvec3& out) -> bool
    {
        auto* osg = target ? target->AsOsgSceneNode() : nullptr;
        if(!osg)
        {
            return false;
        }
        osg->Init();
        auto* real = osg->GetRealNode();
        if(!real)
        {
            return false;
        }
        vsg::ComputeBounds bounds;
        real->accept(bounds);
        if(!bounds.bounds.valid())
        {
            return false;
        }
        out = (bounds.bounds.min + bounds.bounds.max) * 0.5;
        return true;
    };
    if(boundsOf(node, center))
    {
        return true;
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        return boundsOf(point->DrawPoint(), center);
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        return boundsOf(line->DrawLine(), center);
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        return boundsOf(polygon->DrawPolygon(), center);
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        return TrackCenter(location->SceneNode(), center);
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        if(satellite->HasPosition())
        {
            const auto pos = satellite->CurrentPosition();
            center = vsg::dvec3(pos.x, pos.y, pos.z);
            return true;
        }
    }
    return false;
}

void MapRenderer::RebuildPlot(CPlotNodeBase* node)
{
    auto* group = node ? dynamic_cast<vsg::Group*>(node->GetRealNode()) : nullptr;
    if(!group)
    {
        return;
    }
    group->children.clear();
    m_screenSized.erase(node);

    if(auto* point = dynamic_cast<CPointImpl*>(node))
    {
        if(point->GetCount() > 0)
        {
            vsg::ref_ptr<vsg::Node> geom;
            if(auto texture = CreateRgbaTexture(LoadPicture(point->Image())))
            {
                geom = CreatePbrTexturedQuad(vsg::dvec3(-1.0, -1.0, 0.0), vsg::dvec3(2.0, 0.0, 0.0), vsg::dvec3(0.0, 2.0, 0.0), texture, point->DrawColor(), true);
            }
            if(!geom)
            {
                geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), 1.0f, point->DrawColor());
            }
            if(geom)
            {
                ScreenSizedNode sized;
                sized.transform = vsg::MatrixTransform::create();
                sized.ecef = ToEcef(point->Position());
                sized.pixels = std::max(2.0, 0.5 * static_cast<double>(point->DrawSize()));
                const double radius = sized.pixels * MetersPerPixel(sized.ecef);
                sized.transform->matrix = vsg::translate(sized.ecef) * vsg::scale(radius, radius, radius);
                sized.transform->addChild(geom);
                group->addChild(sized.transform);
                m_screenSized[node] = sized;
            }
        }
        return;
    }
    if(auto* line = dynamic_cast<CLineImpl*>(node))
    {
        const float width = static_cast<float>(std::max(1u, line->GetLineWidth()) * m_linePixelMeters);
        if(auto geom = CreateRibbon(line->GetMulPos(), width, line->DrawColor()))
        {
            group->addChild(geom);
        }
        return;
    }
    if(auto* polygon = dynamic_cast<CPolygonImpl*>(node))
    {
        if(polygon->IsFill())
        {
            if(auto geom = CreateFill(polygon->GetMulPos(), polygon->DrawColor()))
            {
                group->addChild(geom);
            }
        }
        if(polygon->IsShowOutLine() || !polygon->IsFill())
        {
            auto outline = polygon->GetMulPos();
            if(outline.size() >= 2)
            {
                outline.push_back(outline.front());
                if(auto geom = CreateRibbon(outline, static_cast<float>(1.5 * m_linePixelMeters), polygon->DrawColor()))
                {
                    group->addChild(geom);
                }
            }
        }
        return;
    }
    if(dynamic_cast<CLabelImpl*>(node))
    {
        return;
    }
    if(auto* image = dynamic_cast<CImageImpl*>(node))
    {
        QImage picture = image->Image();
        if(picture.isNull())
        {
            picture = LoadPicture(image->Path());
        }
        if(auto texture = CreateRgbaTexture(picture))
        {
            const auto size = image->DrawSize();
            const float width = size.unWidth > 0 ? static_cast<float>(size.unWidth) * 2000.0f : 180000.0f;
            const float height = size.unHeight > 0 ? static_cast<float>(size.unHeight) * 2000.0f : 180000.0f;
            if(auto quad = CreatePbrTexturedQuad(vsg::dvec3(-width * 0.5, -height * 0.5, 0.0),
                                                vsg::dvec3(width, 0.0, 0.0),
                                                vsg::dvec3(0.0, height, 0.0),
                                                texture,
                                                image->Color()))
            {
                group->addChild(quad);
            }
        }
        return;
    }
    if(auto* cover = dynamic_cast<CMapCoverImageImpl*>(node))
    {
        ScenePos left = cover->LeftUp();
        ScenePos right = cover->RightDown();
        const auto info = cover->Cover();
        if((left.dX == 0.0 && left.dY == 0.0 && right.dX == 0.0 && right.dY == 0.0) && !info.vPosInfo.empty())
        {
            left.dX = right.dX = info.vPosInfo.front().dX;
            left.dY = right.dY = info.vPosInfo.front().dY;
            for(const auto& sample : info.vPosInfo)
            {
                left.dX = std::min(left.dX, sample.dX);
                left.dY = std::max(left.dY, sample.dY);
                right.dX = std::max(right.dX, sample.dX);
                right.dY = std::min(right.dY, sample.dY);
            }
        }
        if(auto mesh = CreateCoverMesh(info, cover->MinColor(), cover->MaxColor()))
        {
            group->addChild(mesh);
            return;
        }
        ScenePos rightUp = right; rightUp.dX = right.dX; rightUp.dY = left.dY; rightUp.dZ = left.dZ;
        ScenePos leftDown = left; leftDown.dX = left.dX; leftDown.dY = right.dY; leftDown.dZ = right.dZ;
        const auto origin = ToEcef(left);
        const auto dx = ToEcef(rightUp) - origin;
        const auto dy = ToEcef(leftDown) - origin;
        if(auto texture = CreateRgbaTexture(LoadPicture(cover->BoundImage())))
        {
            if(auto geom = CreatePbrTexturedQuad(origin, dx, dy, texture, cover->MaxColor()))
            {
                group->addChild(geom);
            }
        }
        else
        {
            std::vector<ScenePos> quad{left, rightUp, right, leftDown};
            if(auto geom = CreateFill(quad, cover->MaxColor()))
            {
                group->addChild(geom);
            }
        }
        return;
    }
    if(auto* polygon3d = dynamic_cast<CPolygon3DImpl*>(node))
    {
        const auto points = polygon3d->GetMulPos();
        if(points.size() >= 3)
        {
            if(auto geom = CreateFill(points, polygon3d->DrawColor()))
            {
                group->addChild(geom);
            }
            std::vector<ScenePos> top = points;
            for(auto& point : top)
            {
                point.dZ += polygon3d->Height();
            }
            if(auto geom = CreateFill(top, polygon3d->DrawColor()))
            {
                group->addChild(geom);
            }
            for(size_t i = 0; i < points.size(); ++i)
            {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % points.size()];
                ScenePos aTop = a; aTop.dZ += polygon3d->Height();
                ScenePos bTop = b; bTop.dZ += polygon3d->Height();
                std::vector<ScenePos> wall{a, b, bTop, aTop};
                if(auto geom = CreateFill(wall, polygon3d->DrawColor()))
                {
                    group->addChild(geom);
                }
            }
        }
        return;
    }
    if(auto* model = dynamic_cast<CSceneModelImpl*>(node))
    {
        if(auto loaded = LoadReadableModel(model->Path()))
        {
            group->addChild(loaded);
        }
        return;
    }
    if(auto* sensor = dynamic_cast<CSensorImpl*>(node))
    {
        const float distance = static_cast<float>(std::max(1.0, sensor->DrawDistance()));
        const SceneColor color = sensor->DrawColor();
        constexpr double kDeg2Rad = 3.14159265358979323846 / 180.0;
        auto* cone = dynamic_cast<CConeSensorImpl*>(node);
        if(cone || dynamic_cast<CBeamSensorImpl*>(node) || dynamic_cast<CRadarSensorImpl*>(node))
        {
            const double angle = std::clamp(cone ? cone->Angle() : 5.0, 0.01, 89.0);
            const float radius = static_cast<float>(distance * std::tan(angle * kDeg2Rad));
            std::vector<vsg::vec3> base;
            for(int i = 0; i < 120; ++i)
            {
                const float a = static_cast<float>(i) * 3.14159265f / 60.0f;
                base.emplace_back(radius * std::cos(a), radius * std::sin(a), distance);
            }
            if(auto geom = CreateSensorFrustum(base, color))
            {
                group->addChild(geom);
            }
        }
        else if(auto* scone = dynamic_cast<CSConeSensorImpl*>(node))
        {
            const float h = static_cast<float>(distance * std::tan(std::clamp(scone->HAngle(), 0.01, 89.0) * kDeg2Rad));
            const float v = static_cast<float>(distance * std::tan(std::clamp(scone->VAngle(), 0.01, 89.0) * kDeg2Rad));
            const std::vector<vsg::vec3> base{{-h, -v, distance}, {h, -v, distance}, {h, v, distance}, {-h, v, distance}};
            if(auto geom = CreateSensorFrustum(base, color))
            {
                group->addChild(geom);
            }
        }
        else if(auto* box = dynamic_cast<CBoxSensorImpl*>(node))
        {
            auto builder = CreatePbrBuilder();
            vsg::StateInfo state;
            InitPbrState(state);
            state.blending = color.fA < 0.999f;
            vsg::GeometryInfo geom;
            geom.dx.set(distance * 2.0f, 0.0f, 0.0f);
            geom.dy.set(0.0f, static_cast<float>(distance * 2.0 * box->YXRadio()), 0.0f);
            geom.dz.set(0.0f, 0.0f, static_cast<float>(distance * 2.0 * box->ZXRadio()));
            geom.color = ToColor(color);
            if(auto shape = builder->createBox(geom, state))
            {
                ApplyPbrMaterial(shape, color, 0.12f, 0.40f, true);
                group->addChild(shape);
            }
        }
        else
        {
            if(auto* ellipsoid = dynamic_cast<CEllipsoidSensorImpl*>(node))
            {
                const double equator = std::max(1.0, ellipsoid->Equator());
                const double polar = std::max(1.0, ellipsoid->Polar() > 0.0 ? ellipsoid->Polar() : equator);
                if(auto geom = CreateTexturedEllipsoid(equator, polar, CreateRgbaTexture(LoadPicture(ellipsoid->Image())), color))
                {
                    group->addChild(geom);
                }
            }
            else if(auto geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), distance, color))
            {
                group->addChild(geom);
            }
        }
        return;
    }
    if(auto* mapPoint = dynamic_cast<CMapPointImpl*>(node))
    {
        AttachChild(group, mapPoint->DrawPoint());
        return;
    }
    if(auto* mapLine = dynamic_cast<CMapLineImpl*>(node))
    {
        AttachChild(group, mapLine->DrawLine());
        return;
    }
    if(auto* mapPolygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        AttachChild(group, mapPolygon->DrawPolygon());
        return;
    }
    if(auto* mapPolygon3d = dynamic_cast<CMapPolygon3DImpl*>(node))
    {
        AttachChild(group, mapPolygon3d->DrawPolygon());
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        const auto geo = location->GeoPos();
        const auto ecef = ToEcef(geo);
        auto transform = vsg::MatrixTransform::create();
        transform->matrix = GeoMath::LocalToWorldMatrix(geo.dX, geo.dY, ecef);
        AttachChild(transform, location->SceneNode());
        group->addChild(transform);
        return;
    }
    auto addOrbitAndMarker = [&](const std::vector<SatelliteEcefPoint>& orbit, const SceneColor& color, int width, bool hasPos, const SatelliteEcefPoint& pos, const std::string& name, const std::string& modelPath, double scale)
    {
        std::vector<vsg::dvec3> points;
        points.reserve(orbit.size());
        for(const auto& point : orbit)
        {
            points.emplace_back(point.x, point.y, point.z);
        }
        const float ribbon = static_cast<float>(std::max(1, width) * m_linePixelMeters);
        if(auto geom = CreateEcefRibbon(points, ribbon, color))
        {
            group->addChild(geom);
        }
        if(!hasPos)
        {
            return;
        }
        const vsg::dvec3 ecef(pos.x, pos.y, pos.z);
        auto transform = vsg::MatrixTransform::create();
        transform->matrix = SatelliteLocalToWorld(ecef);
        if(!modelPath.empty())
        {
            std::string resolved = modelPath;
            if(QFileInfo(QString::fromStdString(resolved)).isRelative())
            {
                resolved = GetDataPath() + modelPath;
            }
            if(auto model = LoadReadableModel(resolved))
            {
                const double modelScale = std::max(1.0e-6, scale);
                auto modelTransform = vsg::MatrixTransform::create();
                modelTransform->matrix = vsg::scale(modelScale, modelScale, modelScale);
                modelTransform->addChild(model);
                transform->addChild(modelTransform);
            }
        }
        if(transform->children.empty())
        {
            if(auto geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), 1.0f, color))
            {
                ScreenSizedNode sized;
                sized.transform = vsg::MatrixTransform::create();
                sized.ecef = ecef;
                sized.pixels = 6.0;
                const double radius = sized.pixels * MetersPerPixel(ecef);
                sized.transform->matrix = vsg::translate(ecef) * vsg::scale(radius, radius, radius);
                sized.transform->addChild(geom);
                group->addChild(sized.transform);
                m_screenSized[node] = sized;
            }
        }
        transform->addChild(vsg::Group::create());
        group->addChild(transform);
        (void)name;
    };
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        addOrbitAndMarker(satellite->OrbitPoints(), satellite->OrbitColor(), satellite->OrbitWidth(),
                          satellite->HasPosition(), satellite->CurrentPosition(), satellite->Name(),
                          satellite->ModelPath(), satellite->Scale());
        return;
    }
    if(auto* orbit = dynamic_cast<COribitImpl*>(node))
    {
        addOrbitAndMarker(orbit->OrbitPoints(), orbit->OrbitColor(), 3, false, {}, {}, {}, 1.0);
    }
}

void MapRenderer::ApplyHudProjection(int width, int height)
{
    if(!m_hudCamera)
    {
        return;
    }
    width = std::max(1, width);
    height = std::max(1, height);
    m_hudCamera->projectionMatrix = vsg::Orthographic::create(0.0, static_cast<double>(width), 0.0, static_cast<double>(height), 0.1, 10.0);
    if(m_hudCamera->viewportState)
    {
        m_hudCamera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    }
}

void MapRenderer::MatchSky(const MapBusinessState& map)
{
    if(!m_skyRoot || !m_skyTransform || !m_scene || !m_scene->mapImpl())
    {
        return;
    }

    auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv());
    auto* background = env ? env->BackgroundImpl() : nullptr;
    const bool visible = map.type != MAP_2D
        && m_scene->mapImpl()->IsVisible()
        && env && env->IsVisible()
        && background && background->IsVisible();

    m_skyTransform->matrix = vsg::dmat4(1.0);

    auto hasTransform = [&]()
    {
        for(const auto& child : m_skyRoot->children)
        {
            if(child == m_skyTransform)
            {
                return true;
            }
        }
        return false;
    };

    if(!visible)
    {
        if(hasTransform())
        {
            auto& children = m_skyRoot->children;
            children.erase(std::remove(children.begin(), children.end(), m_skyTransform), children.end());
            m_compileNeeded = true;
        }
        m_appliedSkyVisible = false;
        return;
    }

    if(!hasTransform())
    {
        m_skyRoot->addChild(m_skyTransform);
    }

    if(!m_starCatalog.Loaded())
    {
        m_starCatalog.Load(GetDataPath() + "Space/stars");
    }

    const int maxMag = background->MaxVisibleMagnitude();
    const bool milkyway = background->MilkywayVisible();
    const bool constellation = background->ConstellationLinesVisible();
    const bool starNames = background->StarNamesVisible() || background->ConstellationNamesVisible();
    const bool boundaries = background->BoundariesVisible();
    const double mjd = m_scene->mapImpl()->getSimulationTime() > 1.0
        ? m_scene->mapImpl()->getSimulationTime()
        : CurrentSkyMjd();
    const bool rebuild = !m_appliedSkyVisible
        || m_appliedSkyMagnitude != maxMag
        || m_appliedSkyMilkyway != milkyway
        || m_appliedSkyConstellation != constellation
        || m_appliedSkyNames != starNames
        || m_appliedSkyBoundaries != boundaries
        || std::abs(m_appliedSkyMjd - mjd) > 1.0 / 1440.0
        || m_appliedSkyHeight != m_appliedHeight
        || m_skyTransform->children.empty();
    if(rebuild)
    {
        RebuildSky(maxMag, milkyway, constellation, starNames, boundaries, mjd);
        m_appliedSkyMagnitude = maxMag;
        m_appliedSkyMilkyway = milkyway;
        m_appliedSkyConstellation = constellation;
        m_appliedSkyNames = starNames;
        m_appliedSkyBoundaries = boundaries;
        m_appliedSkyMjd = mjd;
        m_appliedSkyHeight = m_appliedHeight;
        m_compileNeeded = true;
    }
    m_appliedSkyVisible = true;
}

void MapRenderer::RebuildSky(int maxMagnitude, bool milkyway, bool constellationLines, bool starNames, bool boundaries, double mjd)
{
    if(!m_skyTransform)
    {
        return;
    }
    m_skyTransform->children.clear();
    if(!m_starCatalog.Loaded())
    {
        return;
    }

    Math::CMatrix rotation = Aerospace::CCoorSys::J20002ECF(mjd);
    if(m_scene && m_scene->mapImpl())
    {
        if(auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv()))
        {
            if(auto* background = env->BackgroundImpl())
            {
                const Math::CMatrix custom = background->BackgroundMatrix();
                if(custom.Row() >= 3 && custom.Col() >= 3 && !custom.IsId())
                {
                    rotation = custom;
                }
            }
        }
    }

    constexpr double kSkyRadius = 4.0e8;
    const double pixelAngle = 2.0 * 0.2679491924311228 / static_cast<double>(std::max(1, m_appliedHeight));
    if(milkyway)
    {
        if(auto node = CreateMilkywaySphere(kSkyRadius * 0.995, rotation))
        {
            m_skyTransform->addChild(node);
        }
    }

    std::vector<vsg::dvec3> dirs;
    std::vector<vsg::vec4> colors;
    std::vector<float> sizes;
    dirs.reserve(m_starCatalog.Stars().size());
    for(const auto& star : m_starCatalog.Stars())
    {
        if(star.mag > static_cast<float>(maxMagnitude))
        {
            continue;
        }
        dirs.push_back(RotateJ2000(star.j2000, rotation));
        const float brightness = std::clamp((static_cast<float>(maxMagnitude) + 1.5f - star.mag) / (static_cast<float>(maxMagnitude) + 2.5f), 0.25f, 1.0f);
        colors.push_back(vsg::vec4(star.color.r * brightness, star.color.g * brightness, star.color.b * brightness, 1.0f));
        const float halfPixels = 0.7f + 1.4f * brightness;
        sizes.push_back(static_cast<float>(static_cast<double>(halfPixels) * pixelAngle));
    }
    if(auto stars = CreateStarQuads(dirs, colors, sizes, kSkyRadius * 0.98))
    {
        m_skyTransform->addChild(stars);
    }

    if(constellationLines)
    {
        std::vector<std::pair<vsg::dvec3, vsg::dvec3>> segments;
        const auto& hips = m_starCatalog.HipPositions();
        for(const auto& line : m_starCatalog.Constellations())
        {
            auto a = hips.find(line.hip0);
            auto b = hips.find(line.hip1);
            if(a == hips.end() || b == hips.end())
            {
                continue;
            }
            segments.emplace_back(RotateJ2000(a->second, rotation), RotateJ2000(b->second, rotation));
        }
        const double lineHalfWidth = kSkyRadius * 0.0016 * (757.0 / static_cast<double>(std::max(1, m_appliedHeight)));
        if(auto lines = CreateSkyLines(segments, kSkyRadius * 0.985, lineHalfWidth))
        {
            m_skyTransform->addChild(lines);
        }
    }

    if(boundaries)
    {
        std::vector<std::pair<vsg::dvec3, vsg::dvec3>> segments;
        for(const auto& strip : m_starCatalog.Boundaries())
        {
            for(std::size_t i = 1; i < strip.j2000.size(); ++i)
            {
                segments.emplace_back(RotateJ2000(strip.j2000[i - 1], rotation), RotateJ2000(strip.j2000[i], rotation));
            }
        }
        const double lineHalfWidth = kSkyRadius * 0.0011 * (757.0 / static_cast<double>(std::max(1, m_appliedHeight)));
        if(auto lines = CreateSkyLines(segments, kSkyRadius * 0.982, lineHalfWidth, vsg::vec4(0.8f, 0.3f, 0.3f, 0.8f)))
        {
            m_skyTransform->addChild(lines);
        }
    }
    (void)starNames;
    ApplyDepthWriteOff(m_skyTransform);
}

bool MapRenderer::ProjectSkyToHud(const vsg::dvec3& ecefDir, float& hudX, float& hudY) const
{
    if(!m_camera || !m_camera->viewMatrix.cast<vsg::LookAt>())
    {
        return false;
    }
    const auto eye = m_camera->viewMatrix.cast<vsg::LookAt>()->eye;
    const auto dir = vsg::normalize(ecefDir);
    return ProjectEcefToHud(eye + dir * 1.0e7, hudX, hudY);
}

void MapRenderer::MatchLighting(const MapBusinessState& map)
{
    if(!m_sunLight || !m_ambient || !m_scene || !m_scene->mapImpl())
    {
        return;
    }
    const auto sun = m_scene->mapImpl()->GetSpaceEnv()->GetSunPos();
    vsg::dvec3 sunEcef(sun.GetX(), sun.GetY(), sun.GetZ());
    if(vsg::length(sunEcef) < 1.0)
    {
        sunEcef = vsg::dvec3(-0.4, -0.3, -0.8);
    }
    const auto dir = vsg::normalize(-sunEcef);
    if(vsg::length(dir - m_appliedSunDir) > 1.0e-4)
    {
        m_sunLight->direction = dir;
        m_appliedSunDir = dir;
    }
    const auto night = map.nightColor;
    if(night.fR != m_appliedNightColor.fR || night.fG != m_appliedNightColor.fG ||
       night.fB != m_appliedNightColor.fB || night.fA != m_appliedNightColor.fA)
    {
        m_ambient->intensity = std::clamp(0.15f + 0.55f * (night.fR + night.fG + night.fB) / 3.0f, 0.08f, 0.85f);
        m_appliedNightColor = night;
    }
}

void MapRenderer::MatchAtmosphereShading()
{
    if(!m_appliedAtmosphere || !m_atmosphereColors || !m_atmosphereVertices || !m_scene || !m_scene->mapImpl())
    {
        return;
    }
    const auto sun = m_scene->mapImpl()->GetSpaceEnv()->GetSunPos();
    const auto light = vsg::normalize(vsg::dvec3(sun.GetX(), sun.GetY(), sun.GetZ()));
    vsg::dvec3 eye(0.0, -2.0e7, 0.0);
    if(m_camera)
    {
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            eye = lookAt->eye;
        }
    }
    const uint32_t count = std::min(m_atmosphereColors->size(), m_atmosphereVertices->size());
    for(uint32_t i = 0; i < count; ++i)
    {
        const auto pos = vsg::dvec3((*m_atmosphereVertices)[i].x, (*m_atmosphereVertices)[i].y, (*m_atmosphereVertices)[i].z);
        const auto normal = vsg::normalize(pos);
        const auto view = vsg::normalize(pos - eye);
        const double mu = std::clamp(vsg::dot(normal, light), -1.0, 1.0);
        const double limb = std::pow(1.0 - std::abs(vsg::dot(view, normal)), 1.6);
        const double day = std::clamp(0.18 + 0.82 * std::max(0.0, mu), 0.0, 1.0);
        const double sunset = std::clamp(1.0 - std::abs(mu) * 2.2, 0.0, 1.0);
        const float r = static_cast<float>(std::clamp(0.18 * day + 0.55 * limb + 0.45 * sunset, 0.0, 1.0));
        const float g = static_cast<float>(std::clamp(0.38 * day + 0.62 * limb + 0.22 * sunset, 0.0, 1.0));
        const float b = static_cast<float>(std::clamp(0.85 * day + 0.95 * limb + 0.12 * sunset, 0.0, 1.0));
        const float a = static_cast<float>(std::clamp(0.10 + 0.42 * limb + 0.18 * day, 0.08, 0.72));
        (*m_atmosphereColors)[i] = vsg::vec4(r, g, b, a);
    }
    m_atmosphereColors->dirty();
}

void MapRenderer::MatchPlanets(const MapBusinessState& map)
{
    if(!m_planetRoot || !m_scene || !m_scene->mapImpl())
    {
        return;
    }
    auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv());
    auto* background = env ? env->BackgroundImpl() : nullptr;
    const bool visible = map.type != MAP_2D && env && env->IsVisible() && background && background->IsVisible();
    if(!visible)
    {
        if(!m_planetRoot->children.empty())
        {
            m_planetRoot->children.clear();
            m_planetStars.clear();
            m_appliedPlanetLod = -1;
            m_compileNeeded = true;
        }
        return;
    }
    const double mjd = m_scene->mapImpl()->getSimulationTime() > 1.0
        ? m_scene->mapImpl()->getSimulationTime()
        : CurrentSkyMjd();
    const auto positions = background->PlanetPositions();
    if(positions.size() < 11)
    {
        return;
    }
    Math::CMatrix rotation = Aerospace::CCoorSys::J20002ECF(mjd);
    const Math::CMatrix custom = background->BackgroundMatrix();
    if(custom.Row() >= 3 && custom.Col() >= 3 && !custom.IsId())
    {
        rotation = custom;
    }

    struct PlanetDraw
    {
        int index;
        const char* texture;
        double equator;
        double polar;
        SceneColor color;
    };
    const PlanetDraw planets[] = {
        {0, "Space/pixmaps/mercury.png", 2439700.0, 2439700.0, SceneColor(0.90f, 0.80f, 0.80f, 1.0f)},
        {1, "Space/pixmaps/venus.png", 6051800.0, 6051800.0, SceneColor(1.00f, 1.00f, 0.80f, 1.0f)},
        {3, "Space/pixmaps/mars.png", 3396200.0, 3376200.0, SceneColor(1.00f, 0.84f, 0.68f, 1.0f)},
        {4, "Space/pixmaps/jupiter.png", 71492000.0, 66854000.0, SceneColor(0.80f, 0.90f, 1.00f, 1.0f)},
        {5, "Space/pixmaps/saturn.png", 60268000.0, 54364000.0, SceneColor(1.00f, 1.00f, 0.85f, 1.0f)},
        {6, "Space/pixmaps/uranus.png", 25559000.0, 24973000.0, SceneColor(0.75f, 0.95f, 1.00f, 1.0f)},
        {7, "Space/pixmaps/neptune.png", 24764000.0, 24341000.0, SceneColor(0.75f, 0.75f, 1.00f, 1.0f)},
        {8, "Space/pixmaps/pluto.png", 1195000.0, 1195000.0, SceneColor(1.00f, 1.00f, 1.00f, 1.0f)},
        {9, "Space/pixmaps/moon.png", 1738200.0, 1737400.0, SceneColor(1.00f, 1.00f, 1.00f, 1.0f)}
    };

    vsg::dvec3 eye;
    if(m_camera)
    {
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            eye = lookAt->eye;
        }
    }
    constexpr double kTanHalfFov = 0.2679491924311228;
    const double viewportHeight = static_cast<double>(std::max(1, m_appliedHeight));
    int lodMask = 0;
    constexpr double kDisplayCap = 8.0e8;
    for(int i = 0; i < 9; ++i)
    {
        const auto& planet = planets[i];
        const auto& j2000 = positions[static_cast<std::size_t>(planet.index)];
        const Math::CVector ecef = j2000 * rotation;
        vsg::dvec3 pos(ecef.GetX(), ecef.GetY(), ecef.GetZ());
        const double distance = vsg::length(pos);
        if(distance < 1.0)
        {
            continue;
        }
        const double display = std::min(distance, kDisplayCap);
        const double scale = display / distance;
        pos = vsg::normalize(pos) * display;
        const double range = std::max(1.0, vsg::length(pos - eye));
        const double pixels = planet.equator * scale / range * viewportHeight / kTanHalfFov;
        if(pixels >= 20.0)
        {
            lodMask |= (1 << i);
        }
    }
    if(std::abs(m_appliedPlanetMjd - mjd) < 1.0 / 1440.0 && lodMask == m_appliedPlanetLod && !m_planetRoot->children.empty())
    {
        return;
    }

    m_planetRoot->children.clear();
    m_planetStars.clear();
    auto starTexture = CreateRgbaTexture(LoadPicture("Space/pixmaps/star.png"));
    for(int i = 0; i < 9; ++i)
    {
        const auto& planet = planets[i];
        const auto& j2000 = positions[static_cast<std::size_t>(planet.index)];
        const Math::CVector ecef = j2000 * rotation;
        vsg::dvec3 pos(ecef.GetX(), ecef.GetY(), ecef.GetZ());
        const double distance = vsg::length(pos);
        if(distance < 1.0)
        {
            continue;
        }
        const double display = std::min(distance, kDisplayCap);
        const double scale = display / distance;
        pos = vsg::normalize(pos) * display;
        auto transform = vsg::MatrixTransform::create();
        transform->matrix = vsg::translate(pos);
        const bool useBody = (lodMask & (1 << i)) != 0;
        auto texture = CreateRgbaTexture(LoadPicture(planet.texture));
        if(useBody)
        {
            if(auto body = CreateTexturedEllipsoid(planet.equator * scale, planet.polar * scale, texture, planet.color))
            {
                transform->addChild(body);
            }
        }
        else if(starTexture)
        {
            if(auto geom = CreatePbrTexturedQuad(vsg::dvec3(-1.0, -1.0, 0.0), vsg::dvec3(2.0, 0.0, 0.0), vsg::dvec3(0.0, 2.0, 0.0), starTexture, planet.color, true))
            {
                ScreenSizedNode sized;
                sized.transform = vsg::MatrixTransform::create();
                sized.ecef = pos;
                sized.pixels = 20.0;
                const double radius = sized.pixels * MetersPerPixel(sized.ecef);
                sized.transform->matrix = vsg::translate(sized.ecef) * vsg::scale(radius, radius, radius);
                sized.transform->addChild(geom);
                m_planetRoot->addChild(sized.transform);
                m_planetStars.push_back(sized);
                continue;
            }
        }
        if(transform->children.empty())
        {
            if(auto body = CreateTexturedEllipsoid(planet.equator * scale, planet.polar * scale, texture, planet.color))
            {
                transform->addChild(body);
            }
        }
        m_planetRoot->addChild(transform);
    }

    const auto& sunJ2000 = positions[10];
    const Math::CVector sunEcef = sunJ2000 * rotation;
    vsg::dvec3 sunPos(sunEcef.GetX(), sunEcef.GetY(), sunEcef.GetZ());
    const double sunDistance = vsg::length(sunPos);
    if(sunDistance > 1.0)
    {
        const double display = std::min(sunDistance, kDisplayCap);
        const double scale = display / sunDistance;
        sunPos = vsg::normalize(sunPos) * display;
        auto transform = vsg::MatrixTransform::create();
        transform->matrix = vsg::translate(sunPos);
        if(auto body = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), static_cast<float>(6.96e8 * scale), SceneColor(1.0f, 0.92f, 0.55f, 1.0f)))
        {
            transform->addChild(body);
        }
        if(auto corona = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), static_cast<float>(6.96e8 * 8.0 * scale), SceneColor(1.0f, 0.75f, 0.25f, 0.22f)))
        {
            transform->addChild(corona);
        }
        m_planetRoot->addChild(transform);
    }
    ApplyDepthWriteOff(m_planetRoot);
    m_appliedPlanetMjd = mjd;
    m_appliedPlanetLod = lodMask;
    m_compileNeeded = true;
}

void MapRenderer::MatchFlatRegions()
{
    if(!m_flatRoot || !m_scene)
    {
        return;
    }
    std::string signature;
    std::vector<FlatArea> holes;
    std::function<void(ISceneNode*)> collect = [&](ISceneNode* node)
    {
        if(!node)
        {
            return;
        }
        if(auto* common = node->AsCommonSceneNode())
        {
            if(auto* store = NodeAbilityStore::Of(common))
            {
                if(auto* flat = dynamic_cast<CFlatAbility*>(store->Flat()))
                {
                    for(const auto& item : flat->Holes())
                    {
                        holes.push_back(item.second);
                        signature += std::to_string(item.first) + ":" +
                                     std::to_string(item.second.stLeftUp.dX) + "," +
                                     std::to_string(item.second.stLeftUp.dY) + ";";
                    }
                }
            }
        }
        if(auto* mapNode = dynamic_cast<CMapImpl*>(node)) { for(auto* child : mapNode->Snapshot().children) collect(child); }
        if(auto* group = dynamic_cast<CSceneGroupImpl*>(node)) { for(auto* child : group->Children()) collect(child); }
        if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node)) { for(auto* child : visual->Children()) collect(child); }
        if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node)) { for(auto* child : env->Children()) collect(child); }
    };
    if(m_scene->mapImpl())
    {
        collect(m_scene->mapImpl());
    }
    if(m_scene->userRoot())
    {
        collect(m_scene->userRoot());
    }
    if(signature == m_appliedFlatSignature)
    {
        return;
    }
    m_appliedFlatSignature = signature;
    m_flatRoot->children.clear();
    for(const auto& hole : holes)
    {
        const double height = 0.25 * (hole.stLeftUp.dZ + hole.stRightUp.dZ + hole.stRightDown.dZ + hole.stLeftDown.dZ);
        ScenePos lu = hole.stLeftUp; lu.dZ = height;
        ScenePos ru = hole.stRightUp; ru.dZ = height;
        ScenePos rd = hole.stRightDown; rd.dZ = height;
        ScenePos ld = hole.stLeftDown; ld.dZ = height;
        std::vector<ScenePos> quadPos{lu, ru, rd, ld};
        if(auto fill = CreateFill(quadPos, SceneColor(0.42f, 0.46f, 0.38f, 0.92f)))
        {
            m_flatRoot->addChild(fill);
        }
    }
    m_compileNeeded = true;
}

void MapRenderer::SyncSkyCamera()
{
    if(!m_skyCamera || !m_camera)
    {
        return;
    }
    auto mainLook = m_camera->viewMatrix.cast<vsg::LookAt>();
    auto skyLook = m_skyCamera->viewMatrix.cast<vsg::LookAt>();
    if(!mainLook || !skyLook)
    {
        return;
    }
    vsg::dvec3 dir = mainLook->center - mainLook->eye;
    if(vsg::length(dir) < 1e-9)
    {
        dir = vsg::dvec3(0.0, -1.0, 0.0);
    }
    else
    {
        dir = vsg::normalize(dir);
    }
    skyLook->eye = vsg::dvec3(0.0, 0.0, 0.0);
    skyLook->center = dir;
    skyLook->up = mainLook->up;

    if(auto skyPersp = m_skyCamera->projectionMatrix.cast<vsg::Perspective>())
    {
        if(auto mainPersp = m_camera->projectionMatrix.cast<vsg::Perspective>())
        {
            skyPersp->fieldOfViewY = mainPersp->fieldOfViewY;
            skyPersp->aspectRatio = mainPersp->aspectRatio;
        }
        else if(m_appliedHeight > 0)
        {
            skyPersp->aspectRatio = static_cast<double>(std::max(1, m_appliedWidth)) / static_cast<double>(m_appliedHeight);
        }
    }
    if(m_skyCamera->viewportState && m_camera->viewportState)
    {
        const auto& vp = m_camera->viewportState->getViewport();
        m_skyCamera->viewportState->set(static_cast<int32_t>(vp.x), static_cast<int32_t>(vp.y),
                                        static_cast<uint32_t>(vp.width), static_cast<uint32_t>(vp.height));
    }
}

void MapRenderer::MatchHud()
{
    if(!m_hudRoot || !m_scene || !m_scene->mainQtWindow() || !m_scene->mainQtWindow()->mainView())
    {
        return;
    }
    auto* view = m_scene->mainQtWindow()->mainView();
    const auto snapshot = view->Snapshot();
    int hudWidth = snapshot.width;
    int hudHeight = snapshot.height;
    if(m_window)
    {
        const auto extent = m_window->extent2D();
        if(extent.width > 0 && extent.height > 0)
        {
            hudWidth = static_cast<int>(extent.width);
            hudHeight = static_cast<int>(extent.height);
        }
    }
    ApplyHudProjection(hudWidth, hudHeight);
    auto* hud = view->hudImpl();
    if(!hud)
    {
        if(!m_hudRoot->children.empty())
        {
            m_hudRoot->children.clear();
            m_compileNeeded = true;
        }
        m_appliedHudRevision = 0;
        return;
    }
    hud->Init();
    const auto revision = hud->Revision();
    if(revision == m_appliedHudRevision && hudWidth == m_appliedHudWidth && hudHeight == m_appliedHudHeight)
    {
        bool childChanged = false;
        for(auto* child : hud->Children())
        {
            if(auto* plot = dynamic_cast<CPlotNodeBase*>(child))
            {
                plot->Init();
                const auto childRevision = plot->Revision();
                auto applied = m_appliedPlotRevision.find(plot);
                if(applied == m_appliedPlotRevision.end() || applied->second != childRevision)
                {
                    childChanged = true;
                    break;
                }
            }
            if(auto* layout = dynamic_cast<CHudLayoutImpl*>(child))
            {
                for(auto* nested : layout->Children())
                {
                    if(auto* plot = dynamic_cast<CPlotNodeBase*>(nested))
                    {
                        plot->Init();
                        const auto nestedRevision = plot->Revision();
                        auto applied = m_appliedPlotRevision.find(plot);
                        if(applied == m_appliedPlotRevision.end() || applied->second != nestedRevision)
                        {
                            childChanged = true;
                            break;
                        }
                    }
                }
            }
            if(childChanged)
            {
                break;
            }
        }
        if(!childChanged)
        {
            return;
        }
    }
    RebuildHud(hudWidth, hudHeight);
    m_appliedHudRevision = revision;
    m_appliedHudWidth = hudWidth;
    m_appliedHudHeight = hudHeight;
}

void MapRenderer::RebuildHud(int width, int height)
{
    if(!m_hudRoot || !m_scene || !m_scene->mainQtWindow() || !m_scene->mainQtWindow()->mainView())
    {
        return;
    }
    m_hudRoot->children.clear();
    if(m_labelRoot)
    {
        m_hudRoot->addChild(m_labelRoot);
    }
    auto* hud = m_scene->mainQtWindow()->mainView()->hudImpl();
    if(!hud || !hud->IsVisible())
    {
        m_compileNeeded = true;
        return;
    }
    if(!m_font)
    {
        auto options = vsg::Options::create();
        options->add(vsgXchange::all::create());
        m_font = vsg::read_cast<vsg::Font>("C:/Windows/Fonts/msyh.ttc", options);
        if(!m_font)
        {
            m_font = vsg::read_cast<vsg::Font>("C:/Windows/Fonts/arial.ttf", options);
        }
        if(!m_font)
        {
            m_font = vsg::read_cast<vsg::Font>("C:/Windows/Fonts/segoeui.ttf", options);
        }
    }

    auto addQuad = [](vsg::Group* parent, const HudScreenBox& box, const SceneColor& color)
    {
        if(!parent || box.w <= 0.0f || box.h <= 0.0f || color.fA <= 0.01f)
        {
            return;
        }
        auto builder = vsg::Builder::create();
        vsg::StateInfo state;
        state.lighting = false;
        state.blending = color.fA < 0.999f;
        state.two_sided = true;
        vsg::GeometryInfo geom;
        geom.position = vsg::vec3(box.x + box.w * 0.5f, box.y + box.h * 0.5f, 0.0f);
        geom.dx = vsg::vec3(box.w, 0.0f, 0.0f);
        geom.dy = vsg::vec3(0.0f, box.h, 0.0f);
        geom.color = ToColor(color);
        if(auto quad = builder->createQuad(geom, state))
        {
            parent->addChild(quad);
        }
    };

    auto addText = [this](vsg::Group* parent, const HudScreenBox& box, const std::string& text, int fontSize, const SceneColor& color)
    {
        if(!parent || !m_font || text.empty())
        {
            return;
        }
        try
        {
            auto node = vsg::Text::create();
            node->font = m_font;
            node->text = MakeTextValue(text);
            auto layout = vsg::StandardLayout::create();
            const float size = static_cast<float>(std::max(12, fontSize));
            layout->position = vsg::vec3(box.x + 4.0f, box.y + 4.0f, 0.1f);
            layout->horizontal = vsg::vec3(size, 0.0f, 0.0f);
            layout->vertical = vsg::vec3(0.0f, size, 0.0f);
            layout->color = ToColor(color);
            layout->outlineColor = vsg::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            layout->outlineWidth = 0.15f;
            layout->billboard = false;
            layout->horizontalAlignment = vsg::StandardLayout::LEFT_ALIGNMENT;
            layout->verticalAlignment = vsg::StandardLayout::BOTTOM_ALIGNMENT;
            node->layout = layout;
            auto textOptions = vsg::Options::create();
            textOptions->add(vsgXchange::all::create());
            node->setup(0, textOptions);
            parent->addChild(node);
        }
        catch(...)
        {
        }
    };

    auto addImage = [](vsg::Group* parent, const HudScreenBox& box, const std::string& path)
    {
        if(!parent || path.empty())
        {
            return;
        }
        QString file = QString::fromStdString(path);
        if(!QFileInfo(file).isAbsolute())
        {
            file = QString::fromStdString(GetDataPath()) + file;
        }
        QImage image;
        if(!image.load(file))
        {
            return;
        }
        image = image.convertToFormat(QImage::Format_RGBA8888);
        auto data = vsg::ubvec4Array2D::create(static_cast<uint32_t>(image.width()), static_cast<uint32_t>(image.height()));
        data->properties.format = VK_FORMAT_R8G8B8A8_UNORM;
        data->properties.dataVariance = vsg::STATIC_DATA;
        for(int y = 0; y < image.height(); ++y)
        {
            const auto* line = reinterpret_cast<const uchar*>(image.constScanLine(image.height() - 1 - y));
            for(int x = 0; x < image.width(); ++x)
            {
                (*data)(x, y) = vsg::ubvec4(line[x * 4], line[x * 4 + 1], line[x * 4 + 2], line[x * 4 + 3]);
            }
        }
        auto builder = vsg::Builder::create();
        vsg::StateInfo state;
        state.lighting = false;
        state.blending = true;
        state.two_sided = true;
        state.image = data;
        vsg::GeometryInfo geom;
        geom.position = vsg::vec3(box.x + box.w * 0.5f, box.y + box.h * 0.5f, 0.0f);
        geom.dx = vsg::vec3(box.w, 0.0f, 0.0f);
        geom.dy = vsg::vec3(0.0f, box.h, 0.0f);
        if(auto quad = builder->createQuad(geom, state))
        {
            parent->addChild(quad);
        }
    };

    std::function<void(IHudNode*, const HudScreenBox&)> addNode;
    addNode = [&](IHudNode* node, const HudScreenBox& box)
    {
        if(!node || !node->IsVisible())
        {
            return;
        }
        if(auto* plot = dynamic_cast<CPlotNodeBase*>(node))
        {
            plot->Init();
            m_appliedPlotRevision[plot] = plot->Revision();
        }
        if(auto* text = dynamic_cast<CHudTextImpl*>(node))
        {
            addText(m_hudRoot, box, text->Text(), text->FontSize(), text->Color());
            return;
        }
        if(auto* button = dynamic_cast<CHudButtonImpl*>(node))
        {
            addQuad(m_hudRoot, box, SceneColor(0.12f, 0.16f, 0.22f, 0.82f));
            addText(m_hudRoot, box, button->Text(), button->FontSize(), button->Color());
            return;
        }
        if(auto* image = dynamic_cast<CHudImageImpl*>(node))
        {
            addImage(m_hudRoot, box, image->Image());
            return;
        }
        if(auto* layout = dynamic_cast<CHudLayoutImpl*>(node))
        {
            addQuad(m_hudRoot, box, layout->FillColor());
            std::vector<std::pair<IHudNode*, HudScreenBox>> children;
            LayoutHudChildren(layout, box, children);
            for(const auto& child : children)
            {
                addNode(child.first, child.second);
            }
        }
    };

    for(auto* child : hud->Children())
    {
        addNode(child, PlaceHudNode(child, width, height));
    }
    m_compileNeeded = true;
}

bool MapRenderer::ProjectEcefToHud(const vsg::dvec3& ecef, float& hudX, float& hudY) const
{
    if(!m_camera || !m_camera->projectionMatrix || !m_camera->viewMatrix || !m_window)
    {
        return false;
    }
    const auto extent = m_window->extent2D();
    const double width = std::max(1u, extent.width);
    const double height = std::max(1u, extent.height);
    const auto clip = m_camera->projectionMatrix->transform() * m_camera->viewMatrix->transform() *
                      vsg::dvec4(ecef.x, ecef.y, ecef.z, 1.0);
    if(clip.w <= 1.0e-6)
    {
        return false;
    }
    const auto ndc = clip / clip.w;
    if(ndc.x < -1.2 || ndc.x > 1.2 || ndc.y < -1.2 || ndc.y > 1.2)
    {
        return false;
    }
    if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
    {
        const auto eye = lookAt->eye;
        const auto hit = GeoMath::IntersectEllipsoid(eye, ecef - eye);
        if(hit && vsg::length(*hit - eye) + 2000.0 < vsg::length(ecef - eye))
        {
            return false;
        }
    }
    const float screenX = static_cast<float>((ndc.x * 0.5 + 0.5) * width);
    const float screenY = static_cast<float>((ndc.y * 0.5 + 0.5) * height);
    hudX = screenX;
    hudY = static_cast<float>(height) - screenY;
    return true;
}

void MapRenderer::CollectScreenLabels(ISceneNode* node, std::vector<ScreenLabel>& labels) const
{
    if(!node || !node->IsVisible())
    {
        return;
    }
    if(auto* label = dynamic_cast<CLabelImpl*>(node))
    {
        if(!label->Text().empty())
        {
            labels.push_back({ToEcef(label->DrawPos()), label->Text(), label->FontFillColor(),
                              static_cast<int>(std::max(12.0f, label->FontSize()))});
        }
        return;
    }
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node))
    {
        if(satellite->HasPosition() && !satellite->Name().empty())
        {
            const auto pos = satellite->CurrentPosition();
            labels.push_back({vsg::dvec3(pos.x, pos.y, pos.z), satellite->Name(), satellite->FontFillColor(),
                              std::max(12, satellite->FontSize())});
        }
        for(auto* child : satellite->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        for(auto* child : group->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* flash = dynamic_cast<CFlashGroupImpl*>(node))
    {
        for(auto* child : flash->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* scale = dynamic_cast<CScaleGroupImpl*>(node))
    {
        for(auto* child : scale->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* lod = dynamic_cast<CLodGroupImpl*>(node))
    {
        for(auto* child : lod->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        for(auto* child : camera->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* attitude = dynamic_cast<CAttitudeGroupImpl*>(node))
    {
        for(auto* child : attitude->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* screen = dynamic_cast<CScreenGroupImpl*>(node))
    {
        for(auto* child : screen->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* visual = dynamic_cast<CVisualGroupImpl*>(node))
    {
        for(auto* child : visual->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node))
    {
        for(auto* child : env->Children())
        {
            CollectScreenLabels(child, labels);
        }
        return;
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        CollectScreenLabels(location->SceneNode(), labels);
    }
}

void MapRenderer::MatchScreenLabels()
{
    if(!m_hudRoot || !m_labelRoot)
    {
        return;
    }
    const auto attached = std::find(m_hudRoot->children.begin(), m_hudRoot->children.end(), m_labelRoot) != m_hudRoot->children.end();
    if(!attached)
    {
        m_hudRoot->addChild(m_labelRoot);
        m_compileNeeded = true;
    }
    if(!m_scene || !m_scene->mapImpl())
    {
        return;
    }
    if(!m_font)
    {
        auto options = vsg::Options::create();
        options->add(vsgXchange::all::create());
        m_font = vsg::read_cast<vsg::Font>("C:/Windows/Fonts/msyh.ttc", options);
        if(!m_font)
        {
            m_font = vsg::read_cast<vsg::Font>("C:/Windows/Fonts/arial.ttf", options);
        }
    }
    if(!m_font)
    {
        return;
    }
    std::vector<ScreenLabel> labels;
    for(auto* child : m_scene->mapImpl()->Snapshot().children)
    {
        CollectScreenLabels(child, labels);
    }
    if(m_scene->userRoot())
    {
        CollectScreenLabels(m_scene->userRoot(), labels);
    }
    if(m_appliedSkyVisible && m_appliedSkyNames && m_camera)
    {
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            const double mjd = m_appliedSkyMjd > 1.0 ? m_appliedSkyMjd : CurrentSkyMjd();
            Math::CMatrix rotation = Aerospace::CCoorSys::J20002ECF(mjd);
            if(auto* env = dynamic_cast<CSpaceEnvImpl*>(m_scene->mapImpl()->GetSpaceEnv()))
            {
                if(auto* background = env->BackgroundImpl())
                {
                    const Math::CMatrix custom = background->BackgroundMatrix();
                    if(custom.Row() >= 3 && custom.Col() >= 3 && !custom.IsId())
                    {
                        rotation = custom;
                    }
                }
            }
            const auto& hips = m_starCatalog.HipPositions();
            for(const auto& starName : m_starCatalog.Names())
            {
                auto found = hips.find(starName.hip);
                if(found == hips.end() || starName.name.empty())
                {
                    continue;
                }
                const auto dir = RotateJ2000(found->second, rotation);
                labels.push_back({lookAt->eye + vsg::normalize(dir) * 1.0e7, starName.name,
                                  SceneColor(0.85f, 0.9f, 1.0f, 1.0f), 14});
            }
        }
    }
    std::string signature;
    for(const auto& label : labels)
    {
        float hudX = 0.0f;
        float hudY = 0.0f;
        if(!ProjectEcefToHud(label.ecef, hudX, hudY))
        {
            continue;
        }
        signature += label.text + "@" + std::to_string(static_cast<int>(hudX)) + "," +
                     std::to_string(static_cast<int>(hudY)) + ";";
    }
    if(signature == m_labelSignature && !m_labelRoot->children.empty())
    {
        return;
    }
    m_labelSignature = signature;
    m_labelRoot->children.clear();
    for(const auto& label : labels)
    {
        float hudX = 0.0f;
        float hudY = 0.0f;
        if(!ProjectEcefToHud(label.ecef, hudX, hudY))
        {
            continue;
        }
        try
        {
            auto node = vsg::Text::create();
            node->font = m_font;
            node->text = MakeTextValue(label.text);
            auto layout = vsg::StandardLayout::create();
            const float size = static_cast<float>(std::max(12, label.fontSize));
            layout->position = vsg::vec3(hudX, hudY + 8.0f, 0.2f);
            layout->horizontal = vsg::vec3(size, 0.0f, 0.0f);
            layout->vertical = vsg::vec3(0.0f, size, 0.0f);
            layout->color = ToColor(label.color.fA > 0.01f ? label.color : SceneColor(1.0f, 1.0f, 1.0f, 1.0f));
            layout->outlineColor = vsg::vec4(0.0f, 0.0f, 0.0f, 1.0f);
            layout->outlineWidth = 0.18f;
            layout->billboard = false;
            layout->horizontalAlignment = vsg::StandardLayout::CENTER_ALIGNMENT;
            layout->verticalAlignment = vsg::StandardLayout::BOTTOM_ALIGNMENT;
            node->layout = layout;
            auto textOptions = vsg::Options::create();
            textOptions->add(vsgXchange::all::create());
            node->setup(0, textOptions);
            m_labelRoot->addChild(node);
        }
        catch(...)
        {
        }
    }
    m_compileNeeded = true;
}

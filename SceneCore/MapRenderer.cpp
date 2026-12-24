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
#include <ISceneCore.h>
#include <Inner/IOsgSceneNode.h>
#include <Math/VecMat.h>
#include <Satellite/CoorSys.h>

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QStringList>
#include <QIODevice>
#include <QPainter>
#include <QTextStream>
#include <QDateTime>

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
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <sstream>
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
    if(builder->options)
    {
        builder->sharedObjects = builder->options->sharedObjects;
    }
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
    ApplyPbrMaterial(group, SceneColor(1.0f, 1.0f, 1.0f, 1.0f), 0.0f, 1.0f, false);
    return group;
}

vsg::ref_ptr<vsg::Node> CreateSkyLines(const std::vector<std::pair<vsg::dvec3, vsg::dvec3>>& segments, double radius)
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
    const vsg::vec4 color(0.55f, 0.78f, 1.0f, 0.85f);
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
        side = vsg::normalize(side) * (radius * 0.0011);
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
    state.blending = true;
    auto group = builder->createStateGroup(state);
    group->addChild(draw);
    ApplyPbrMaterial(group, SceneColor(0.55f, 0.78f, 1.0f, 0.85f), 0.0f, 1.0f, false);
    return group;
}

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
    m_skyRoot = vsg::Group::create();
    m_skyTransform = vsg::MatrixTransform::create();
    m_skyRoot->addChild(m_skyTransform);
    m_sceneRoot->addChild(m_skyRoot);

    auto ambient = vsg::AmbientLight::create();
    ambient->intensity = 0.35f;
    auto sun = vsg::DirectionalLight::create();
    sun->intensity = 0.9f;
    sun->direction = vsg::normalize(vsg::dvec3(-0.4, -0.3, -0.8));
    m_sceneRoot->addChild(ambient);
    m_sceneRoot->addChild(sun);

    const auto extent = m_window->extent2D();
    auto lookAt = vsg::LookAt::create(vsg::dvec3(0.0, -20000000.0, 0.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 0.0, 1.0));
    auto perspective = vsg::Perspective::create(30.0, 1280.0 / 720.0, 100.0, 1.0e9);
    m_camera = vsg::Camera::create(perspective, lookAt, vsg::ViewportState::create(extent));
    auto hudLookAt = vsg::LookAt::create(vsg::dvec3(0.0, 0.0, 1.0), vsg::dvec3(0.0, 0.0, 0.0), vsg::dvec3(0.0, 1.0, 0.0));
    auto hudOrtho = vsg::Orthographic::create(0.0, static_cast<double>(extent.width), 0.0, static_cast<double>(extent.height), 0.1, 10.0);
    m_hudCamera = vsg::Camera::create(hudOrtho, hudLookAt, vsg::ViewportState::create(extent));
    return true;
}

void MapRenderer::BindViewer(vsg::ref_ptr<vsg::Viewer> viewer)
{
    m_viewer = std::move(viewer);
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
        MatchPlots();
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
    }
    if(m_atmosphere)
    {
        children.push_back(m_atmosphere);
        m_compileNeeded = true;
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
        m_camera->projectionMatrix = vsg::Perspective::create(30.0, aspect, 100.0, 1.0e9);
    }
    if(m_camera->viewportState)
    {
        m_camera->viewportState->set(0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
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
        sized.transform->matrix = vsg::translate(sized.ecef) * vsg::scale(radius, radius, radius);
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
                                             const SceneColor& tint)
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
    ApplyPbrMaterial(group, tint, 0.0f, 0.85f, false);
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
    return suffix == "osgt" || suffix == "osgb" || suffix == "osg" || suffix == "ive" ||
           suffix == "flt" || suffix == "gltf" || suffix == "glb";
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
        const QStringList converted{stem + ".vsgt", stem + ".vsgb", stem + ".obj"};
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

    void traverse(vsg::RecordTraversal& visitor) const override
    {
        if(children.empty())
        {
            return;
        }
        const vsg::dmat4& modelview = visitor.getState()->modelviewMatrixStack.top();
        const double distance = vsg::length(modelview * center);
        size_t index = 0;
        for(size_t i = 0; i < levels.size() && i + 1 < children.size(); ++i)
        {
            if(distance > levels[i])
            {
                index = i + 1;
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
            const bool compileBefore = m_compileNeeded;
            m_compileNeeded = false;
            SyncGroup(switcher, lod->Children(), nullptr);
            for(auto* child : lod->Children())
            {
                MatchPlotNode(child);
            }
            if(m_compileNeeded)
            {
                vsg::ComputeBounds bounds;
                switcher->accept(bounds);
                switcher->center = bounds.bounds.valid() ? (bounds.bounds.min + bounds.bounds.max) * 0.5 : vsg::dvec3();
            }
            m_compileNeeded = m_compileNeeded || compileBefore;
        }
    }
    else if(auto* camera = dynamic_cast<CCameraGroupImpl*>(node))
    {
        matchGroup(camera, camera->Children());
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
            if(group->children.empty())
            {
                const auto view = visual->ViewPoint();
                const auto ecef = visual->PosIsGeo() ? ToEcef(view.stPos) : vsg::dvec3(view.stPos.dX, view.stPos.dY, view.stPos.dZ);
                const float distance = std::max(1000.0f, view.fDistance);
                if(auto geom = CreateColorSphere(ecef, std::max(120000.0f, distance * 0.35f), SceneColor(1.0f, 0.85f, 0.1f, 0.55f)))
                {
                    group->addChild(geom);
                }
                m_compileNeeded = true;
            }
            SyncGroup(group, visual->Children(), group->children.empty() ? nullptr : group->children.front().get());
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
            if(auto geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), 1.0f, point->DrawColor()))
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
            const float radius = dynamic_cast<CEllipsoidSensorImpl*>(node) ?
                static_cast<float>(std::max(1.0, dynamic_cast<CEllipsoidSensorImpl*>(node)->Equator())) : distance;
            if(auto geom = CreateColorSphere(vsg::dvec3(0.0, 0.0, 0.0), radius, color))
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

    vsg::dvec3 eye(0.0, 0.0, 0.0);
    if(m_camera)
    {
        if(auto lookAt = m_camera->viewMatrix.cast<vsg::LookAt>())
        {
            eye = lookAt->eye;
        }
    }
    m_skyTransform->matrix = vsg::translate(eye);

    if(!visible)
    {
        if(!m_skyRoot->children.empty())
        {
            m_skyRoot->children.clear();
            m_compileNeeded = true;
        }
        m_appliedSkyVisible = false;
        return;
    }

    if(m_skyRoot->children.empty())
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
    const double mjd = m_scene->mapImpl()->getSimulationTime() > 1.0
        ? m_scene->mapImpl()->getSimulationTime()
        : CurrentSkyMjd();
    const bool rebuild = !m_appliedSkyVisible
        || m_appliedSkyMagnitude != maxMag
        || m_appliedSkyMilkyway != milkyway
        || m_appliedSkyConstellation != constellation
        || std::abs(m_appliedSkyMjd - mjd) > 1.0 / 1440.0
        || m_skyTransform->children.empty();
    if(rebuild)
    {
        RebuildSky(maxMag, milkyway, constellation, mjd);
        m_appliedSkyMagnitude = maxMag;
        m_appliedSkyMilkyway = milkyway;
        m_appliedSkyConstellation = constellation;
        m_appliedSkyMjd = mjd;
        m_compileNeeded = true;
    }
    m_appliedSkyVisible = true;
}

void MapRenderer::RebuildSky(int maxMagnitude, bool milkyway, bool constellationLines, double mjd)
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
        sizes.push_back(0.00045f + 0.00085f * brightness);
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
        if(auto lines = CreateSkyLines(segments, kSkyRadius * 0.985))
        {
            m_skyTransform->addChild(lines);
        }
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
            labels.push_back({ToEcef(label->Pos()), label->Text(), label->FontFillColor(),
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

#include "ProductIoPolicy.h"
#include "EarthSurface.h"
#include "GeoMath.h"
#include "TerrainHeight.h"
#include "TerrainMath.h"
#include "SceneConstants.h"

#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QImageWriter>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QSaveFile>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <sstream>
#include <vector>
#include <vsg/state/ShaderStage.h>
#include <vsgCs/RuntimeEnvironment.h>

namespace
{
constexpr int kTerrainStacks = 360;
constexpr int kTerrainSlices = 720;
constexpr int kPlainStacks = 128;
constexpr int kPlainSlices = 256;

vsg::vec3 GlobalSurfaceVertex(const TerrainHeightGridView& grid, int x, int y, int slices, int stacks)
{
    const double v = static_cast<double>(y) / stacks;
    const double u = static_cast<double>(x) / slices;
    const double latitude = 90.0 - v * 180.0;
    // Preserve the stored seam and polar vertices used by the GLB generator.
    const double longitude = x == slices || y == 0 || y == stacks ? -180.0 : -180.0 + u * 360.0;
    const double height = grid.samples ? std::max(0.0, SampleTerrainHeight(grid, longitude, latitude)) : 0.0;
    return vsg::vec3(GeoMath::GeodeticToEcef(longitude, latitude, height));
}

struct SurfaceHeightQuery
{
    vsg::dvec3 base, up;
    double height{-std::numeric_limits<double>::infinity()};
    double ceiling{0.0};

    SurfaceHeightQuery(double longitude, double latitude)
    {
        constexpr double radians = VMapConstants::DegToRad;
        base = GeoMath::GeodeticToEcef(longitude, latitude, 0.0);
        const double cosine = std::cos(latitude * radians);
        up.set(cosine * std::cos(longitude * radians), cosine * std::sin(longitude * radians),
            std::sin(latitude * radians));
    }

    bool AddQuad(const std::array<vsg::vec3, 4>& vertices)
    {
        bool hit = false;
        for(const auto& vertex : vertices)
            ceiling = std::max(ceiling, vsg::dot(vsg::dvec3(vertex) - base, up));
        const auto triangle = [&](int first, int second, int third)
        {
            const vsg::dvec3 a(vertices[first]), b(vertices[second]), c(vertices[third]);
            const auto edge1 = b - a, edge2 = c - a;
            const auto perpendicular = vsg::cross(up, edge2);
            const double determinant = vsg::dot(edge1, perpendicular);
            if(std::abs(determinant) < 1.0e-12) return;
            const auto offset = base - a;
            const double u = vsg::dot(offset, perpendicular) / determinant;
            const auto cross = vsg::cross(offset, edge1);
            const double v = vsg::dot(up, cross) / determinant;
            constexpr double tolerance = 1.0e-7;
            if(u >= -tolerance && v >= -tolerance && u + v <= 1.0 + tolerance)
            {
                height = std::max(height, vsg::dot(edge2, cross) / determinant);
                hit = true;
            }
        };
        triangle(0, 2, 1);
        triangle(1, 2, 3);
        return hit;
    }

    double Height() const { return std::max(0.0, std::isfinite(height) ? height : ceiling); }
};

bool EncodePng(const QImage& image, QByteArray& bytes)
{
    QBuffer buffer(&bytes);
    QImageWriter writer(&buffer, "PNG");
    writer.setCompression(0);
    writer.setQuality(100);
    return writer.write(image);
}

float WaterNoise(float u, float v, int cells, std::uint32_t seed)
{
    const float sx = u * cells;
    const float sy = v * cells;
    const int x = static_cast<int>(sx);
    const int y = static_cast<int>(sy);
    const float tx = sx - x;
    const float ty = sy - y;
    const float fx = tx * tx * (3.0f - 2.0f * tx);
    const float fy = ty * ty * (3.0f - 2.0f * ty);
    const auto lattice = [cells, seed](int ix, int iy) {
        // Wrap longitude once around the globe, without repeating a small wave tile.
        if(ix == cells) ix = 0;
        std::uint32_t hash = static_cast<std::uint32_t>(ix) * 0x8da6b343u ^
            static_cast<std::uint32_t>(iy) * 0xd8163841u ^ seed;
        hash = (hash ^ (hash >> 16)) * 0x7feb352du;
        hash = (hash ^ (hash >> 15)) * 0x846ca68bu;
        hash ^= hash >> 16;
        return static_cast<float>(hash & 0xffffu) / 32767.5f - 1.0f;
    };
    const float n00 = lattice(x, y);
    const float n01 = lattice(x, y + 1);
    const float north = n00 + fx * (lattice(x + 1, y) - n00);
    const float south = n01 + fx * (lattice(x + 1, y + 1) - n01);
    return north + fy * (south - north);
}

bool SurfaceTextures(const TerrainHeightGridView& grid, QByteArray& roughnessPng, QByteArray& normalPng)
{
    const bool haveTerrain = grid.samples != nullptr;
    const int width = haveTerrain ? 1024 : 1;
    const int height = haveTerrain ? 512 : 1;
    QImage roughness(width, height, QImage::Format_RGB888);
    QImage normals(width, height, QImage::Format_RGB888);
    if(!haveTerrain)
    {
        // Missing ETOPO: a neutral matte surface, without opening a large fallback TIFF.
        roughness.fill(qRgb(255, 230, 0));
        normals.fill(qRgb(128, 128, 255));
        return EncodePng(roughness, roughnessPng) && EncodePng(normals, normalPng);
    }

    std::vector<float> elevations(static_cast<std::size_t>(width * height));
    constexpr double pi = VMapConstants::Pi;
    for(int y = 0; y < height; ++y)
    {
        const double v = (y + 0.5) / height;
        for(int x = 0; x < width; ++x)
        {
            const double u = (x + 0.5) / width;
            elevations[y * width + x] = static_cast<float>(SampleTerrainHeight(grid,
                -180.0 + u * 360.0, 90.0 - v * 180.0));
        }
    }

    for(int y = 0; y < height; ++y)
    {
        auto* mr = roughness.scanLine(y);
        auto* normal = normals.scanLine(y);
        const double latitudeScale = std::cos(pi * ((y + 0.5) / height - 0.5));
        for(int x = 0; x < width; ++x)
        {
            const float elevation = elevations[y * width + x];
            const float coast = std::clamp((elevation + 60.0f) / 120.0f, 0.0f, 1.0f);
            const float land = coast * coast * (3.0f - 2.0f * coast);
            const float water = 1.0f - land;
            const float u = (x + 0.5f) / width;
            const float v = (y + 0.5f) / height;
            float rippleX = 0.0f;
            float rippleY = 0.0f;
            if(water > 0.0f)
            {
                rippleX = 0.7f * WaterNoise(u, v, 79, 0x7a31b48du) +
                    0.3f * WaterNoise(u, v, 211, 0xc31e725bu);
                rippleY = 0.7f * WaterNoise(u, v, 79, 0xe12a9b73u) +
                    0.3f * WaterNoise(u, v, 211, 0x9183ec45u);
            }
            const float r = (0.26f + 0.006f * rippleX) * water + 0.91f * land;
            mr[x * 3] = 255; // Reserved R; roughness G and nonmetallic B follow glTF.
            mr[x * 3 + 1] = static_cast<uchar>(r * 255.0f + 0.5f);
            mr[x * 3 + 2] = 0;

            // Land slopes now come from the displaced mesh. Only subpixel water ripples
            // remain in the tangent-space texture, so terrain shading is not counted twice.
            const double nx = 0.015 * water * rippleX * latitudeScale;
            const double ny = 0.012 * water * rippleY * latitudeScale;
            const double inverseLength = 1.0 / std::sqrt(1.0 + nx * nx + ny * ny);
            normal[x * 3] = static_cast<uchar>((nx * inverseLength * 0.5 + 0.5) * 255.0 + 0.5);
            normal[x * 3 + 1] = static_cast<uchar>((ny * inverseLength * 0.5 + 0.5) * 255.0 + 0.5);
            normal[x * 3 + 2] = static_cast<uchar>((inverseLength * 0.5 + 0.5) * 255.0 + 0.5);
        }
    }
    return EncodePng(roughness, roughnessPng) && EncodePng(normals, normalPng);
}
}

void PrepareEarthSurfaceShaders()
{
    const auto environment = vsgCs::RuntimeEnvironment::get();
    if(!environment || !environment->genv || !environment->genv->shaderFactory) return;
    auto shader = environment->genv->shaderFactory->getShaderSet(vsgCs::TILESET,
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    if(!shader || !shader->variants.empty())
    {
        qWarning() << "Earth surface normal guard: tile shader already in use; retaining original source";
        return;
    }
    const std::string anchor =
        "    vec3 N = normalize(normalDir);\n"
        "    vec3 T = normalize(q1 * st2.t - q2 * st1.t);\n"
        "    vec3 B = -normalize(cross(N, T));\n"
        "    mat3 TBN = mat3(T, B, N);\n"
        "\n"
        "    result = normalize(TBN * tangentNormal);";
    auto stages = shader->stages;
    bool patched = false;
    for(auto& stage : stages)
    {
        if(stage->stage != VK_SHADER_STAGE_FRAGMENT_BIT || !stage->module) continue;
        std::string source = stage->module->source;
        source.erase(std::remove(source.begin(), source.end(), '\r'), source.end());
        const auto position = source.find(anchor);
        if(patched || source.find("vec3 getNormal()") == std::string::npos || position == std::string::npos ||
            source.find(anchor, position + anchor.size()) != std::string::npos)
        {
            qWarning() << "Earth surface normal guard: unsupported tile PBR source; retaining original source";
            return;
        }
        source.replace(position, anchor.size(), R"glsl(    vec3 N = normalize(normalDir);
#ifdef VSGCS_TILE
    vec3 tangent = q1 * st2.t - q2 * st1.t;
    vec3 bitangent = cross(N, tangent);
    float tangentLength = dot(tangent, tangent);
    float bitangentLength = dot(bitangent, bitangent);
    vec2 uvStep = max(abs(st1), abs(st2));
    vec2 uvPrecision = 4.76837158203125e-7 * max(abs(texCoord[0]), vec2(0.001));
    vec2 uvConfidence = smoothstep(uvPrecision, 4.0 * uvPrecision, uvStep);
    float normalWeight = max(smoothstep(150.0, 300.0, length(eyePos)),
        min(uvConfidence.x, uvConfidence.y));
    result = N;
    if(normalWeight > 0.0 && tangentLength > 1.0e-30 && bitangentLength > tangentLength * 1.0e-12 &&
        !isnan(tangentLength) && !isinf(tangentLength) && !isnan(bitangentLength) && !isinf(bitangentLength))
    {
        vec3 T = normalize(q1 * st2.t - q2 * st1.t);
        vec3 B = -normalize(cross(N, T));
        mat3 TBN = mat3(T, B, N);
        vec3 mapped = TBN * tangentNormal;
        float mappedLength = dot(mapped, mapped);
        if(mappedLength > 1.0e-20 && !isnan(mappedLength) && !isinf(mappedLength))
        {
            if(normalWeight >= 1.0) result = normalize(TBN * tangentNormal);
            else
            {
                vec3 blended = mix(N, mapped * inversesqrt(mappedLength), normalWeight);
                float blendedLength = dot(blended, blended);
                if(blendedLength > 1.0e-20) result = blended * inversesqrt(blendedLength);
            }
        }
    }
#else
    vec3 T = normalize(q1 * st2.t - q2 * st1.t);
    vec3 B = -normalize(cross(N, T));
    result = normalize(mat3(T, B, N) * tangentNormal);
#endif)glsl");
        auto copy = vsg::ShaderStage::create(*stage);
        auto hints = stage->module->hints ? vsg::ShaderCompileSettings::create(*stage->module->hints) :
            vsg::ref_ptr<vsg::ShaderCompileSettings>();
        copy->module = vsg::ShaderModule::create(source, hints);
        stage = copy;
        patched = true;
    }
    if(patched)
    {
        shader->stages = std::move(stages);
        qInfo() << "Earth surface normal guard: isolated TILESET source; near UV precision and degenerate tangent fallback";
    }
    else qWarning() << "Earth surface normal guard: fragment source unavailable; retaining original source";
}

double TerrainSurfaceGrid::HeightAt(double longitude, double latitude) const
{
    if(!patches.empty())
    {
        for(const auto& patch : patches)
        {
            const double height = patch->HeightAt(longitude,latitude);
            if(std::isfinite(height)) return height;
        }
        return std::numeric_limits<double>::quiet_NaN();
    }
    const double x = std::remainder(longitude - west, 360.0);
    const double y = north - latitude;
    const double lastX = xAxis.back(), lastY = yAxis.back();
    if(x < -1.0e-7 || y < -1.0e-7 || x > lastX + 1.0e-7 || y > lastY + 1.0e-7)
        return std::numeric_limits<double>::quiet_NaN();
    const auto cell = [&](double coordinate, bool horizontal)
    {
        const auto& values = horizontal ? xAxis : yAxis;
        const auto end = std::upper_bound(values.begin(),values.end(),std::clamp(coordinate,0.0,values.back()));
        return std::min(static_cast<size_t>(end-values.begin()-1),values.size()-2);
    };
    const size_t column = cell(x,true), row = cell(y,false);
    const size_t width = xAxis.size(), height = yAxis.size();
    SurfaceHeightQuery query(longitude, latitude);
    const auto sample = [&](size_t cx, size_t cy)
    {
        const size_t first = cy * width + cx;
        return query.AddQuad({(*vertices)[first], (*vertices)[first + 1],
            (*vertices)[first + width], (*vertices)[first + width + 1]});
    };
    // ECEF rounding can move a normal across the coordinate cell boundary.
    TerrainMath::SampleNeighborhood(static_cast<int>(column),static_cast<int>(row),
        static_cast<int>(width-1),static_cast<int>(height-1),false,sample);
    return query.Height();
}

double EarthSurfaceHeightAt(double longitude, double latitude)
{
    TerrainHeightGridView terrain;
    if(!ReadEarthSurfaceTerrain(terrain)) return 0.0;
    const double normalized = std::remainder(longitude, 360.0);
    const double x = (normalized + 180.0) * kTerrainSlices / 360.0;
    const double y = (90.0 - latitude) * kTerrainStacks / 180.0;
    const int column = std::clamp(static_cast<int>(std::floor(x)), 0, kTerrainSlices - 1);
    const int row = std::clamp(static_cast<int>(std::floor(y)), 0, kTerrainStacks - 1);
    SurfaceHeightQuery query(normalized, latitude);
    const auto sample = [&](int cx, int cy)
    {
        return query.AddQuad({GlobalSurfaceVertex(terrain, cx, cy, kTerrainSlices, kTerrainStacks),
            GlobalSurfaceVertex(terrain, cx + 1, cy, kTerrainSlices, kTerrainStacks),
            GlobalSurfaceVertex(terrain, cx, cy + 1, kTerrainSlices, kTerrainStacks),
            GlobalSurfaceVertex(terrain, cx + 1, cy + 1, kTerrainSlices, kTerrainStacks)});
    };
    TerrainMath::SampleNeighborhood(column,row,kTerrainSlices,kTerrainStacks,true,sample);
    return query.Height();
}

bool WriteEllipsoidTileset(const std::string& dir)
{
    const QString root = QString::fromStdString(dir);
    if(!QDir().mkpath(root))
    {
        return false;
    }
    const double semiMajor = GeoMath::SemiMajorAxis();
    const double semiMinor = GeoMath::SemiMinorAxis();
    // The version covers topology, image layout and material constants. Metadata avoids
    // rereading 4.7 MB of DEM on a cache hit; both applications share this atomic cache.
    const QByteArray identity = QByteArray("earth-surface-v5-terrain-indexed-720x360;") +
        QByteArray::fromStdString(EarthSurfaceTerrainIdentity()) + ";" +
        QByteArray::number(semiMajor, 'g', 17) + ";" + QByteArray::number(semiMinor, 'g', 17);
    const QString glbName = "ellipsoid-" + QString::fromLatin1(
        QCryptographicHash::hash(identity, QCryptographicHash::Sha256).toHex().left(20)) + ".glb";
    const QString glbPath = root + "/" + glbName;
    const QString tilesetPath = root + "/tileset.json";
    const auto ready = [&]() {
        if(QFileInfo(glbPath).size() < 1024)
        {
            return false;
        }
        QFile existing(tilesetPath);
        if(!existing.open(QIODevice::ReadOnly))
        {
            return false;
        }
        const auto cached = QJsonDocument::fromJson(existing.readAll()).object();
        return cached.value("root").toObject().value("content").toObject().value("uri").toString() == glbName;
    };
    if(ready())
    {
        return true;
    }
    QLockFile lock(root + "/surface.lock");
    if(!lock.tryLock(1000))
    {
        return ready();
    }
    if(ready())
    {
        return true;
    }

    TerrainHeightGridView grid;
    const bool haveTerrain = ReadEarthSurfaceTerrain(grid);
    const int stacks = haveTerrain ? kTerrainStacks : kPlainStacks;
    const int slices = haveTerrain ? kTerrainSlices : kPlainSlices;
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> tangents;
    std::vector<float> uvs;
    std::vector<uint32_t> indices;
    positions.reserve((stacks + 1) * (slices + 1) * 3);
    normals.reserve(positions.capacity());
    uvs.reserve((stacks + 1) * (slices + 1) * 2);
    indices.reserve(stacks * slices * 6);
    const float largest = std::numeric_limits<float>::max();
    vsg::vec3 minimum(largest, largest, largest);
    vsg::vec3 maximum(-largest, -largest, -largest);
    double radiusSquared = 0.0;
    for(int y = 0; y <= stacks; ++y)
    {
        const double v = static_cast<double>(y) / stacks;
        for(int x = 0; x <= slices; ++x)
        {
            const double u = static_cast<double>(x) / slices;
            const auto vertex = GlobalSurfaceVertex(grid, x, y, slices, stacks);
            positions.insert(positions.end(), {vertex.x, vertex.y, vertex.z});
            for(int axis = 0; axis < 3; ++axis)
            {
                minimum[axis] = std::min(minimum[axis], vertex[axis]);
                maximum[axis] = std::max(maximum[axis], vertex[axis]);
            }
            const vsg::dvec3 stored(vertex.x, vertex.y, vertex.z);
            radiusSquared = std::max(radiusSquared, vsg::dot(stored, stored));
            uvs.insert(uvs.end(), {static_cast<float>(u), static_cast<float>(v)});
        }
    }
    normals.resize(positions.size());
    tangents.resize(positions.size() / 3 * 4);
    const auto point = [&](int x, int y) {
        const int at = (y * (slices + 1) + x) * 3;
        return vsg::dvec3(positions[at], positions[at + 1], positions[at + 2]);
    };
    for(int y = 0; y <= stacks; ++y)
    {
        // At a UV pole, derive the limiting east direction from the adjacent ring.
        const int tangentRow = std::clamp(y, 1, stacks - 1);
        for(int x = 0; x <= slices; ++x)
        {
            const int column = x == slices ? 0 : x;
            const int west = column == 0 ? slices - 1 : column - 1;
            const int east = column + 1;
            const auto westEast = point(east, tangentRow) - point(west, tangentRow);
            vsg::dvec3 normal(0.0, 0.0, y == 0 ? 1.0 : -1.0);
            if(y != 0 && y != stacks)
            {
                const auto northSouth = point(column, y + 1) - point(column, y - 1);
                normal = vsg::normalize(vsg::cross(northSouth, westEast));
            }
            const auto tangent = vsg::normalize(westEast - normal * vsg::dot(normal, westEast));
            const int at = (y * (slices + 1) + x) * 3;
            normals[at] = static_cast<float>(normal.x);
            normals[at + 1] = static_cast<float>(normal.y);
            normals[at + 2] = static_cast<float>(normal.z);
            const int tangentAt = (y * (slices + 1) + x) * 4;
            tangents[tangentAt] = static_cast<float>(tangent.x);
            tangents[tangentAt + 1] = static_cast<float>(tangent.y);
            tangents[tangentAt + 2] = static_cast<float>(tangent.z);
            // cross(N, east) points north, opposite the texture's increasing V (south).
            tangents[tangentAt + 3] = -1.0f;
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
            indices.insert(indices.end(), {i0, i2, i1, i1, i2, i3});
        }
    }

    const uint32_t vertexCount = static_cast<uint32_t>(positions.size() / 3);
    const uint32_t indexCount = static_cast<uint32_t>(indices.size());
    const uint32_t posBytes = static_cast<uint32_t>(positions.size() * sizeof(float));
    const uint32_t nrmBytes = static_cast<uint32_t>(normals.size() * sizeof(float));
    const uint32_t uvBytes = static_cast<uint32_t>(uvs.size() * sizeof(float));
    const uint32_t idxBytes = static_cast<uint32_t>(indices.size() * sizeof(uint32_t));
    const uint32_t tangentBytes = static_cast<uint32_t>(tangents.size() * sizeof(float));
    QByteArray roughnessPng;
    QByteArray normalPng;
    if(!SurfaceTextures(grid, roughnessPng, normalPng))
    {
        return false;
    }
    const uint32_t tangentOffset = posBytes + nrmBytes + uvBytes + idxBytes;
    const uint32_t mrOffset = tangentOffset + tangentBytes;
    const uint32_t normalOffset = (mrOffset + static_cast<uint32_t>(roughnessPng.size()) + 3) & ~3u;
    const uint32_t binBytes = normalOffset + static_cast<uint32_t>(normalPng.size());

    std::ostringstream json;
    json.precision(17);
    json << "{"
         << "\"asset\":{\"version\":\"2.0\"},"
         << "\"buffers\":[{\"byteLength\":" << binBytes << "}],"
         << "\"bufferViews\":["
         << "{\"buffer\":0,\"byteOffset\":0,\"byteLength\":" << posBytes << ",\"target\":34962},"
         << "{\"buffer\":0,\"byteOffset\":" << posBytes << ",\"byteLength\":" << nrmBytes << ",\"target\":34962},"
         << "{\"buffer\":0,\"byteOffset\":" << (posBytes + nrmBytes) << ",\"byteLength\":" << uvBytes << ",\"target\":34962},"
         << "{\"buffer\":0,\"byteOffset\":" << (posBytes + nrmBytes + uvBytes) << ",\"byteLength\":" << idxBytes << ",\"target\":34963},"
         << "{\"buffer\":0,\"byteOffset\":" << mrOffset << ",\"byteLength\":" << roughnessPng.size() << "},"
         << "{\"buffer\":0,\"byteOffset\":" << normalOffset << ",\"byteLength\":" << normalPng.size() << "},"
         << "{\"buffer\":0,\"byteOffset\":" << tangentOffset << ",\"byteLength\":" << tangentBytes << ",\"target\":34962}"
         << "],"
         << "\"accessors\":["
         << "{\"bufferView\":0,\"componentType\":5126,\"count\":" << vertexCount << ",\"type\":\"VEC3\","
         << "\"max\":[" << maximum.x << "," << maximum.y << "," << maximum.z << "],"
         << "\"min\":[" << minimum.x << "," << minimum.y << "," << minimum.z << "]},"
         << "{\"bufferView\":1,\"componentType\":5126,\"count\":" << vertexCount << ",\"type\":\"VEC3\"},"
         << "{\"bufferView\":2,\"componentType\":5126,\"count\":" << vertexCount << ",\"type\":\"VEC2\"},"
         << "{\"bufferView\":3,\"componentType\":5125,\"count\":" << indexCount << ",\"type\":\"SCALAR\"},"
         << "{\"bufferView\":6,\"componentType\":5126,\"count\":" << vertexCount << ",\"type\":\"VEC4\"}"
         << "],"
         << "\"images\":[{\"bufferView\":4,\"mimeType\":\"image/png\"},{\"bufferView\":5,\"mimeType\":\"image/png\"}],"
         << "\"samplers\":[{\"magFilter\":9729,\"minFilter\":9987,\"wrapS\":10497,\"wrapT\":33071}],"
         << "\"textures\":[{\"sampler\":0,\"source\":0},{\"sampler\":0,\"source\":1}],"
         << "\"materials\":[{\"pbrMetallicRoughness\":{\"baseColorFactor\":[0.15,0.35,0.7,1],\"metallicFactor\":0,\"roughnessFactor\":1,"
         << "\"metallicRoughnessTexture\":{\"index\":0}},\"normalTexture\":{\"index\":1,\"scale\":1}}],"
         << "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_0\":2,\"TANGENT\":4},\"indices\":3,\"material\":0}]}],"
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
    memcpy(bin.data() + tangentOffset, tangents.data(), tangentBytes);
    memcpy(bin.data() + mrOffset, roughnessPng.constData(), roughnessPng.size());
    memcpy(bin.data() + normalOffset, normalPng.constData(), normalPng.size());
    while(bin.size() % 4 != 0) bin.push_back(0);

    const uint32_t jsonChunkLen = static_cast<uint32_t>(jsonText.size());
    const uint32_t binChunkLen = static_cast<uint32_t>(bin.size());
    const uint32_t totalLen = 12 + 8 + jsonChunkLen + 8 + binChunkLen;
    if (!ProductIoPolicy::writeAtomic(glbPath, [&](QSaveFile& glb) {
        bool complete = true;
        auto write32 = [&](uint32_t v) { complete = (glb.write(reinterpret_cast<const char*>(&v), 4) == 4) && complete; };
        write32(0x46546C67);
        write32(2);
        write32(totalLen);
        write32(jsonChunkLen);
        write32(0x4E4F534A);
        complete = (glb.write(jsonText.data(), jsonChunkLen) == jsonChunkLen) && complete;
        write32(binChunkLen);
        write32(0x004E4942);
        complete = (glb.write(reinterpret_cast<const char*>(bin.data()), binChunkLen) == binChunkLen) && complete;
        return complete; })) return false;

    std::ostringstream tileset;
    tileset.precision(17);
    tileset << "{\"asset\":{\"version\":\"1.0\",\"gltfUpAxis\":\"Z\"},\"geometricError\":5000000,"
            << "\"root\":{\"boundingVolume\":{\"sphere\":[0,0,0," << std::sqrt(radiusSquared) + 1.0
            << "]},\"geometricError\":0,\"refine\":\"ADD\",\"content\":{\"uri\":\""
            << glbName.toStdString() << "\"}}}";
    const QByteArray tilesetBytes = QByteArray::fromStdString(tileset.str());
    return ProductIoPolicy::save(tilesetPath, tilesetBytes);
}

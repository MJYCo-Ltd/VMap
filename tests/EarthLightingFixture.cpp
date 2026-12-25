#include "EarthLightingTest.h"
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <Plot/IPlot.h>
#include <cmath>
#include <cstdio>
#include <numbers>

namespace EarthLightingTest
{
// One smooth unit sphere mesh shared by three neutral metallic glTF materials.
// Keep the generated vertex payload with this run's captures, outside the data directory.
ISceneNode* reflectionProbe(IPlot* plot, const QDir& directory, int slices)
{
    const int stacks = slices / 2;
    const int vertices = (slices + 1) * (stacks + 1);
    const int indices = slices * stacks * 6;
    QByteArray data;
    for (int y = 0; y <= stacks; ++y)
    {
        const double polar = std::numbers::pi * y / stacks;
        for (int x = 0; x <= slices; ++x)
        {
            const double az = 2.0 * std::numbers::pi * x / slices;
            const float normal[] = {float(std::cos(az) * std::sin(polar)), float(std::cos(polar)),
                                    float(std::sin(az) * std::sin(polar))};
            data.append(reinterpret_cast<const char*>(normal), sizeof(normal));
        }
    }
    const auto indexOffset = data.size();
    for (int y = 0; y < stacks; ++y)
        for (int x = 0; x < slices; ++x)
        {
            const int a = y * (slices + 1) + x, b = a + slices + 1;
            const quint16 triangles[] = {quint16(a), quint16(a + 1), quint16(b),
                                         quint16(a + 1), quint16(b + 1), quint16(b)};
            data.append(reinterpret_cast<const char*>(triangles), sizeof(triangles));
        }
    auto gltf = QStringLiteral(R"({
        "asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2]}],
        "nodes":[{"mesh":0,"translation":[-202,0,0],"scale":[82,82,82]},
                 {"mesh":1,"scale":[82,82,82]},
                 {"mesh":2,"translation":[202,0,0],"scale":[82,82,82]}],
        "materials":[{"pbrMetallicRoughness":{"metallicFactor":1,"roughnessFactor":0.06}},
                     {"pbrMetallicRoughness":{"metallicFactor":1,"roughnessFactor":0.38}},
                     {"pbrMetallicRoughness":{"metallicFactor":1,"roughnessFactor":0.85}}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":0},"indices":1,"material":0}]},
                  {"primitives":[{"attributes":{"POSITION":0,"NORMAL":0},"indices":1,"material":1}]},
                  {"primitives":[{"attributes":{"POSITION":0,"NORMAL":0},"indices":1,"material":2}]}],
        "accessors":[{"bufferView":0,"componentType":5126,"count":%1,"type":"VEC3","min":[-1,-1,-1],"max":[1,1,1]},
                     {"bufferView":1,"componentType":5123,"count":%2,"type":"SCALAR"}],
        "bufferViews":[{"buffer":0,"byteLength":%3},{"buffer":0,"byteOffset":%3,"byteLength":%4}],
        "buffers":[{"byteLength":%5,"uri":"data:application/octet-stream;base64,%6"}]})")
        .arg(vertices).arg(indices).arg(indexOffset).arg(data.size() - indexOffset).arg(data.size())
        .arg(QString::fromLatin1(data.toBase64())).toUtf8();
    if (slices >= 256)
    {
        // One indexed primitive with 65,536 or 123,904 source triangles. No low-poly
        // substitute in the scene that could create the expected red reflection.
        auto mesh = QJsonDocument::fromJson(gltf).object();
        mesh["scenes"] = QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}};
        mesh["nodes"] = QJsonArray{QJsonObject{{"mesh", 0}, {"scale", QJsonArray{65, 65, 65}}}};
        mesh["meshes"] = QJsonArray{mesh["meshes"].toArray().first().toObject()};
        mesh["materials"] = QJsonArray{QJsonObject{
            {"pbrMetallicRoughness", QJsonObject{{"baseColorFactor", QJsonArray{0.8,0.01,0.005,1}}, {"metallicFactor",0}}},
            {"emissiveFactor", QJsonArray{0.75,0.002,0.001}}}};
        gltf = QJsonDocument(mesh).toJson(QJsonDocument::Compact);
    }
    QFile file(directory.filePath(slices == 352 ? "oversize.gltf" : slices == 256 ? "dense.gltf" : "reflection.gltf"));
    if (!file.open(QIODevice::WriteOnly) || file.write(gltf) != gltf.size()) return nullptr;
    file.close();
    if (slices == 352)
        std::printf("oversize fixture slices=%d vertices=%d triangles=%d single-mesh=1\n", slices, vertices, indices / 3);
    return plot->LoadSceneNode(file.fileName().toStdString(), false);
}

// Reuse the lighting fixture's unit plane, normals and triangle winding. Keep
// the receiver stationary and move only the striped beacon using IMapLocation.
ISceneNode* movingReflectionFixture(IPlot* plot, const QDir& output, const QString& fixture, const QString& name)
{
    QFile source(fixture);
    if (!source.open(QIODevice::ReadOnly)) return nullptr;
    const auto mesh = QJsonDocument::fromJson(source.readAll()).object();
    auto object = QJsonDocument::fromJson(name == "wall" || name == "screen" || name == "baffles" ? R"({
        "asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
        "nodes":[{"mesh":0,"translation":[0,120,0],"rotation":[0.70710678,0,0,0.70710678],"scale":[300,1,120]}],
        "materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.05,0.08,0.12,1],"metallicFactor":0,"roughnessFactor":0.95}}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"material":0}]}]
    })" : name == "mirror" || name == "instances" ? R"({
        "asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],
        "nodes":[{"mesh":0,"scale":[300,1,250]}],
        "materials":[{"pbrMetallicRoughness":{"baseColorFactor":[0.88,0.9,0.94,1],"metallicFactor":1,"roughnessFactor":0.055}}],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"material":0}]}]
    })" : R"({
        "asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0,1,2,3,4,5,6]}],
        "nodes":[
            {"mesh":0,"translation":[0,50,0],"rotation":[0.70710678,0,0,0.70710678],"scale":[47,1,50]},
            {"mesh":1,"translation":[0,112,0],"rotation":[0.70710678,0,0,0.70710678],"scale":[47,1,12]},
            {"mesh":0,"translation":[0,150,0],"rotation":[0.70710678,0,0,0.70710678],"scale":[47,1,26]},
            {"mesh":2,"translation":[47,88,-37],"rotation":[0,0,-0.70710678,0.70710678],"scale":[88,1,37]},
            {"mesh":2,"translation":[-47,88,-37],"rotation":[0,0,0.70710678,0.70710678],"scale":[88,1,37]},
            {"mesh":2,"translation":[0,176,-37],"scale":[47,1,37]},
            {"mesh":1,"translation":[0,188,-37],"rotation":[0.70710678,0,0,0.70710678],"scale":[24,1,12]}
        ],
        "materials":[
            {"pbrMetallicRoughness":{"baseColorFactor":[0.78,0.005,0.002,1],"metallicFactor":0,"roughnessFactor":0.85},"emissiveFactor":[0.68,0.004,0.002]},
            {"pbrMetallicRoughness":{"baseColorFactor":[0.8,0.88,1,1],"metallicFactor":0.1,"roughnessFactor":0.56},"emissiveFactor":[0.2,0.25,0.32]},
            {"pbrMetallicRoughness":{"baseColorFactor":[0.24,0.012,0.008,1],"metallicFactor":0.1,"roughnessFactor":0.6}}
        ],
        "meshes":[{"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"material":0}]},
                  {"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"material":1}]},
                  {"primitives":[{"attributes":{"POSITION":0,"NORMAL":1},"material":2}]}]
    })").object();
    if (name == "instances")
    {
        // Separate glTF nodes share one mesh, crossing the old 64 KiB instance
        // allocation without adding appreciable triangle or visible scene load.
        QJsonArray nodes, roots;
        for (int i = 0; i < 700; ++i)
        {
            nodes.append(QJsonObject{{"mesh", 0}, {"translation", QJsonArray{
                (i % 35 - 17) * 2.5, 0, (i / 35 - 9.5) * 2.5}}});
            roots.append(i);
        }
        object["nodes"] = nodes;
        object["scenes"] = QJsonArray{QJsonObject{{"nodes", roots}}};
        std::printf("growth instance fixture shared-mesh-nodes=700 instance-payload-lower-bound=%d bytes\n", 700 * 6 * 16);
    }
    if (name == "baffles")
    {
        // At a 1250 m range the three probe centres are 31 m above the sea,
        // 221 m and 446 m south of the origin. A low screen 5 m in front of
        // each row blocks all three views but leaves the oblique mirror rays open.
        auto panel = object["nodes"].toArray().first().toObject();
        panel["scale"] = QJsonArray{320, 1, 13};
        panel["translation"] = QJsonArray{0, 39, 216};
        auto nearPanel = panel;
        nearPanel["translation"] = QJsonArray{0, 39, 441};
        object["nodes"] = QJsonArray{panel, nearPanel};
        object["scenes"] = QJsonArray{QJsonObject{{"nodes", QJsonArray{0, 1}}}};
    }
    if (name == "screen" || name == "strip")
    {
        auto node = object["nodes"].toArray().first().toObject();
        const double halfHeight = name == "strip" ? 35.0 : 50.0;
        node["scale"] = QJsonArray{name == "strip" ? 1.6 : 40.0, 1, halfHeight};
        node["translation"] = QJsonArray{0, halfHeight, 0};
        object["nodes"] = QJsonArray{node};
        object["scenes"] = QJsonArray{QJsonObject{{"nodes", QJsonArray{0}}}};
        object["meshes"] = QJsonArray{object["meshes"].toArray().first().toObject()};
        object["materials"] = QJsonArray{object["materials"].toArray().first().toObject()};
    }
    for (const auto* key : {"accessors","bufferViews","buffers"}) object.insert(key, mesh.value(key));
    const auto data = QJsonDocument(object).toJson(QJsonDocument::Compact);
    QFile file(output.filePath(name + ".gltf"));
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size()) return nullptr;
    file.close();
    return plot->LoadSceneNode(file.fileName().toStdString(), false);
}
}

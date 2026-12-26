#ifndef VMAP_LOCAL_TERRAIN_H
#define VMAP_LOCAL_TERRAIN_H

#include <QImage>
#include <vsg/maths/vec2.h>
#include <vsg/maths/vec3.h>
#include <vsg/maths/sphere.h>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class TiandituGround;

// CPU-only staging. No scene nodes, Vulkan objects, or renderer callbacks are
// created by the worker. Coordinates are offsets east/south in degrees.
struct LocalTerrainGeometry
{
    double west{}, north{};
    std::vector<double> x, y;
    std::vector<vsg::vec3> vertices, normals;
    std::vector<vsg::vec2> localUv;
    std::vector<float> heights;
    vsg::dsphere bound;
    uint32_t changedSamples{};
    double maxHeightChange{};
};

struct LocalTerrainChunk
{
    std::shared_ptr<const LocalTerrainGeometry> geometry;
    // local water/land, fine water/land, coarse water/land.
    std::array<std::vector<uint32_t>, 6> indices;
    std::vector<vsg::vec2> fineUv, coarseUv;
};

struct LocalTerrainBase
{
    int tileX{}, tileY{};
    double west{}, north{};
    QImage image;
    std::vector<std::shared_ptr<const LocalTerrainChunk>> chunks;
    bool Covers(double longitude, double latitude, double eyeHeight = 0.0) const;
};

struct LocalTerrainResult
{
    uint64_t generation{};
    std::shared_ptr<const LocalTerrainBase> base;
    std::shared_ptr<TiandituGround> native;
    std::vector<std::shared_ptr<const LocalTerrainChunk>> chunks;
    bool baseCacheHit{};
    bool geometryCacheHit{};
    uint32_t rebuiltChunks{}, totalVertices{};
};

class LocalTerrainWorker
{
public:
    LocalTerrainWorker();
    ~LocalTerrainWorker();
    // A newer request cancels CPU work for an older generation. Caches remain
    // reusable across requests, map rebuilds, and imagery visibility changes.
    uint64_t Request(const std::string& imageryDir, bool imagery, int tileX, int tileY,
        std::shared_ptr<TiandituGround> native = {});
    void Cancel();
    std::shared_ptr<const LocalTerrainResult> TakeReady();
    void Prefetch(int tileX, int tileY);
private:
    struct State;
    std::unique_ptr<State> m_state;
};

#endif

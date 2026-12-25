#ifndef VMAP_PROBESCENE_H
#define VMAP_PROBESCENE_H

#include <vsg/maths/vec3.h>
#include <vsg/maths/vec4.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class MapRenderer;

struct ProbeTriangle { vsg::vec3 a, b, c, color; };
struct ProbeBounds { vsg::vec3 min, max; };
struct ProbeChunk { ProbeBounds box; size_t first, count; uint64_t revision{}; };

class ProbeScene
{
public:
    ProbeScene();
    ~ProbeScene();
    bool Update(const MapRenderer& renderer, const vsg::dvec3& origin, size_t maxRayVec4,
                const std::function<bool(size_t,size_t)>& ensureRayCapacity);
    void Reset();

    // Relative ECEF axes in kilometres; color is linear HDR radiance.
    std::vector<ProbeTriangle> triangles;
    std::vector<ProbeBounds> bounds;
    std::vector<ProbeChunk> chunks;
    std::vector<vsg::vec4> rayGeometry, rayInstances;
    uint64_t rayRevision{};
    size_t rayTriangles{};
    bool rayOnly{};

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

#endif

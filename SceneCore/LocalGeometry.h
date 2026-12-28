#pragma once

#include <Math/SimplePolygon.h>
#include <vsg/maths/vec3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

// Civil display geometry only: positions remain double until a local origin has
// been removed. This is neither a survey projection nor an earth-surface area API.
namespace LocalGeometry
{
inline bool Finite(const vsg::dvec3& p)
{
    return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
}

struct Segment
{
    vsg::dvec3 origin;
    vsg::vec3 delta, across, up;
};

inline bool MakeSegment(const vsg::dvec3& a, const vsg::dvec3& b, float width, Segment& out)
{
    if(!Finite(a) || !Finite(b) || !std::isfinite(width) || width <= 0.0f) return false;
    const auto delta = b - a;
    const double length = vsg::length(delta);
    // A micrometre rejects coincident samples without dropping centimetre lines.
    if(!std::isfinite(length) || length <= 1.0e-6 || length > std::numeric_limits<float>::max()) return false;
    out.origin = a + delta * 0.5;
    const auto along = delta / length;
    auto radial = out.origin;
    if(vsg::length(radial) > 1.0e-6) radial = vsg::normalize(radial);
    else radial = vsg::dvec3(0.0, 0.0, 1.0);
    auto side = vsg::cross(along, radial);
    if(vsg::length(side) < 1.0e-6)
    {
        const auto axis = std::abs(along.x) < 0.8 ? vsg::dvec3(1.0, 0.0, 0.0) : vsg::dvec3(0.0, 1.0, 0.0);
        side = vsg::cross(along, axis);
    }
    side = vsg::normalize(side);
    out.delta = vsg::vec3(delta);
    out.across = vsg::vec3(side * static_cast<double>(width));
    out.up = vsg::vec3(vsg::cross(along, side) * static_cast<double>(width));
    return true;
}

struct Polygon
{
    vsg::dvec3 origin;
    std::vector<vsg::vec3> vertices;
    std::vector<uint32_t> indices;
};

// VMap owns only the render origin and the double-to-float vertex adaptation.
// Ring validation, projection and triangulation belong to VersionMath.
inline bool Triangulate(const std::vector<vsg::dvec3>& input, Polygon& out)
{
    out = {};
    if(input.empty()) return false;
    const auto origin = input.front();
    std::vector<Math::SimplePolygonPoint> local;
    local.reserve(input.size());
    for(const auto& point : input)
    {
        const auto offset = point - origin;
        local.emplace_back(offset.x, offset.y, offset.z);
    }
    Math::SimplePolygonMesh mesh;
    if(!Math::TriangulateSimplePolygon(local, mesh)) return false;
    Polygon render;
    render.origin = origin;
    render.vertices.reserve(mesh.vertices.size());
    for(const auto& point : mesh.vertices)
    {
        // A render-format limit, independent of the mathematical ring contract.
        if(std::abs(point.x) > std::numeric_limits<float>::max() ||
           std::abs(point.y) > std::numeric_limits<float>::max() ||
           std::abs(point.z) > std::numeric_limits<float>::max()) return false;
        render.vertices.emplace_back(static_cast<float>(point.x), static_cast<float>(point.y), static_cast<float>(point.z));
    }
    render.indices = std::move(mesh.indices);
    out = std::move(render);
    return true;
}
}

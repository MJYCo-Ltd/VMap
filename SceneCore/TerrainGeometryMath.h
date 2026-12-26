#pragma once
#include <vsg/maths/vec3.h>
#include <algorithm>
#include <cstddef>

namespace TerrainMath
{
// Row order is north to south; cross(ns, ew) points out of the globe.
template<class Points>
auto GridCross(const Points& points, std::size_t x, std::size_t y, std::size_t width, std::size_t height)
{
    const auto ns = points[(y + 1 < height ? y + 1 : y) * width + x] - points[(y ? y - 1 : y) * width + x];
    const auto ew = points[y * width + (x + 1 < width ? x + 1 : x)] - points[y * width + (x ? x - 1 : x)];
    return vsg::cross(ns, ew);
}
template<class Points, class Sphere>
void Bound(const Points& points, Sphere& sphere)
{
    vsg::dvec3 minimum(1e30,1e30,1e30), maximum(-1e30,-1e30,-1e30);
    for(const auto& point : points)
        for(int axis = 0; axis < 3; ++axis)
        {
            minimum[axis] = std::min(minimum[axis], static_cast<double>(point[axis]));
            maximum[axis] = std::max(maximum[axis], static_cast<double>(point[axis]));
        }
    sphere.center = (minimum + maximum) * 0.5;
    sphere.radius = 0.0;
    for(const auto& point : points)
        sphere.radius = std::max(sphere.radius, vsg::length(vsg::dvec3(point) - sphere.center));
    sphere.radius += 1.0;
}
}

#ifndef VMAP_EARTHSURFACE_H
#define VMAP_EARTHSURFACE_H

#include <string>
#include <memory>
#include <vector>
#include <optional>
#include <vsg/core/Array.h>
#include <vsg/maths/vec3.h>

// Generates only the default ellipsoid. Cesium remains responsible for imagery overlays.
bool WriteEllipsoidTileset(const std::string& dir);

// Install the private tile-normal guard before any asynchronous world is created.
void PrepareEarthSurfaceShaders();

// Uses the same float ECEF vertices and diagonal as the displayed terrain.
// The grid owns only its coordinate axis and shares the rendered vertex array.
struct TerrainSurfaceGrid
{
    double west{}, north{};
    // Independently refined, rectangular local blocks use degree offsets.
    std::vector<double> xAxis, yAxis;
    std::vector<std::shared_ptr<TerrainSurfaceGrid>> patches;
    vsg::ref_ptr<vsg::vec3Array> vertices;
    double HeightAt(double longitude, double latitude) const;
};

// Samples the displayed global mesh, including its 0.5 degree triangle chords.
// Reuses the immutable ETOPO view and never loads the GeoTIFF fallback.
double EarthSurfaceHeightAt(double longitude, double latitude);

// Nearest hit on the float ECEF triangles used by the displayed global mesh.
// The bounded traversal is only used by the private local-view imagery selector.
std::optional<vsg::dvec3> EarthSurfaceIntersection(const vsg::dvec3& eye,
    const vsg::dvec3& direction, double maximumDistance);

#endif

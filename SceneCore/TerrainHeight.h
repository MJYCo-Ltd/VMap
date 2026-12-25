#ifndef VMAP_TERRAINHEIGHT_H
#define VMAP_TERRAINHEIGHT_H

#include <string>
#include <vector>

double SampleTerrainHeight(double lonDeg, double latDeg);
bool TerrainHeightReady();

// Immutable view of the terrain module's ETOPO grid, valid for the process lifetime.
// Surface generation never triggers the potentially large GeoTIFF fallback.
struct TerrainHeightGridView
{
    const float* samples{};
    int width{};
    int height{};
    double west{-180.0};
    double north{90.0};
    double dx{1.0};
    double dy{1.0};
};
std::string EarthSurfaceTerrainIdentity();
bool ReadEarthSurfaceTerrain(TerrainHeightGridView& view);
// Bulk consumers acquire one immutable view, then use the same sampler as elevation queries.
double SampleTerrainHeight(const TerrainHeightGridView& grid, double lonDeg, double latDeg);

// Native-resolution DEM window: degrees, north-to-south row order, raw elevation meters.
// Does not initialize or replace the shared ETOPO grid. On failure, meters is unchanged.
bool ReadTerrainWindow(double west, double north, double step, int columns, int rows,
    std::vector<float>& meters);

#endif

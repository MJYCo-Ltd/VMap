#ifndef VMAP_PUBLIC_PROJECT_TERRAIN_H
#define VMAP_PUBLIC_PROJECT_TERRAIN_H

#include <SceneCore_Global.h>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

class IMap;
namespace VMapTerrain
{
// No implicit reprojection or vertical datum conversion is performed.
struct Metadata
{
    std::string sourceId;
    std::uint64_t version{};
    std::string horizontalCrs; // Required: "EPSG:4326", longitude/latitude degrees.
    std::string verticalDatum; // Required: "WGS84_ELLIPSOID_METRE".
    std::string projectId; // Optional for terrain; required for water calculations.
};

struct Grid
{
    Metadata metadata;
    std::uint32_t columns{}, rows{};
    double westCenter{}, southCenter{};
    double longitudeStep{}, latitudeStep{};
    std::optional<double> noData;
    // North row first; samples are vertices, with coverage between their centers.
    std::vector<double> elevations;
};

// Limits: 262144 vertices; each axis span <=0.5 degree; steps 1e-9..0.002
// degrees; latitude +/-85; heights +/-20000 metres. No antimeridian crossing.
// Sampling uses the original double values and the rendered NW-SE diagonal.
// Exact valid grid vertices are queryable even without adjacent valid faces.
// Elsewhere, a complete valid triangle is required (no bridging NoData).
// Rendering uses local float ECEF vertices; chord/float errors are visual only,
// not survey accuracy. Screen picking returns the source-interpolated height.

enum class Status { Valid, NotConfigured, OutsideCoverage, NoData, InvalidCoordinate };
struct Sample
{
    Status status{Status::NotConfigured};
    double height{std::numeric_limits<double>::quiet_NaN()};
    Metadata metadata;
};

// A map owns one immutable snapshot. Failure leaves the previous snapshot intact.
// Only default 2D/3D maps without a pending user-world request accept terrain.
// A source version must increase when replacing that source; exact repeats are
// idempotent, but different data with an unchanged source/version are rejected.
SCENECORESHARED_EXPORT bool SetGrid(IMap*, const Grid&, std::string* error = nullptr);
// Arc/Info ASCII grid: ncols/nrows, xllcorner/center, yllcorner/center,
// cellsize and optional NODATA_value; metadata must be supplied separately.
SCENECORESHARED_EXPORT bool LoadAsciiGrid(IMap*, const std::string& path, const Metadata&, std::string* error = nullptr);
SCENECORESHARED_EXPORT bool Clear(IMap*);
SCENECORESHARED_EXPORT Sample Query(IMap*, double longitude, double latitude);
SCENECORESHARED_EXPORT std::optional<Metadata> Source(IMap*);
// Copies the verified immutable current survey, including its identity. Failure
// (no configured terrain/map) leaves out unchanged; useful for saving an epoch.
SCENECORESHARED_EXPORT bool SnapshotGrid(IMap*, Grid& out);
}
#endif

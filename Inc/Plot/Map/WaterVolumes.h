#ifndef VMAP_PUBLIC_WATER_VOLUMES_H
#define VMAP_PUBLIC_WATER_VOLUMES_H
#include <Plot/Map/ProjectTerrain.h>
#include <Hydrology/Volumes.h>

class IMapCoverImage;
namespace VMapWater
{
// Uses one verified current engineering snapshot. Explicit project/area/level
// provenance and compatible survey data are validated by Hydrology.
SCENECORESHARED_EXPORT Hydrology::StorageResult Storage(IMap* map, const Hydrology::Domain&, const Hydrology::Levels&);
// previous is a saved in-memory survey (for example SnapshotGrid after import).
// Sample count and non-NoData elevations must satisfy the terrain limits,
// including the +/-20000 metre range; explicit NoData samples are allowed.
// Optional cover must belong to this map and be blank or already managed by
// this API. Existing ordinary data is preserved/rejected. Successful thematic
// data is tied to the exact current snapshot, not merely its version number;
// replacing/clearing terrain invalidates it. SetCoverInfo/SetBound explicitly
// returns a thematic layer to ordinary cover use. No algorithm runs in rendering.
SCENECORESHARED_EXPORT Hydrology::ChangeResult Compare(IMap* map, const VMapTerrain::Grid& previous,
    const Hydrology::Domain&, IMapCoverImage* cover = nullptr);
}
#endif

#ifndef VMAP_EARTHSURFACE_H
#define VMAP_EARTHSURFACE_H

#include <string>

// Generates only the default ellipsoid. Cesium remains responsible for imagery overlays.
bool WriteEllipsoidTileset(const std::string& dir);

#endif

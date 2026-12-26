#ifndef VMAP_GIS_INITIALIZATION_H
#define VMAP_GIS_INITIALIZATION_H
#include <SceneCore_Global.h>
namespace VMapGis
{
// The definition and once_flag live only in SceneCore, shared by both DLLs.
SCENECORESHARED_EXPORT void EnsureWgs84();
}
#endif

#pragma once

class IMap;
class IViewPort;
class IPlot;
class IMapPoint;
class QWindow;

namespace EarthLightingTest
{
struct CaptureResults;
inline constexpr int CameraCaptureCount = 22;
inline constexpr int TiandituCaptureCount = 7;
inline constexpr int TerrainLodCaptureCount = 8;
inline constexpr int TerrainViewCaptureCount = 5;
const char* CameraCaseLabel(int index);
bool ApplyCameraCase(int index, IMap* map, IViewPort* view, IPlot* plot, IMapPoint*& tracked, QWindow* window);
void CheckCameraImages(CaptureResults& captures);
const char* TiandituCaseLabel(int index);
void ApplyTiandituCase(int index, IMap* map, IViewPort* view);
void CheckTiandituImages(CaptureResults& captures);
const char* TerrainLodCaseLabel(int index);
void ApplyTerrainLodCase(int index, IMap* map, IViewPort* view);
void CheckTerrainLodImages(CaptureResults& captures);
const char* TerrainViewCaseLabel(int index);
void ApplyTerrainViewCase(int index, IMap* map, IViewPort* view);
void CheckTerrainViewImages(CaptureResults& captures);
}

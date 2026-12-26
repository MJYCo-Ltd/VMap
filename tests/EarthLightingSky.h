#pragma once

class IMap;
class IViewPort;

namespace EarthLightingTest
{
struct CaptureResults;
inline constexpr int SkyCaptureCount = 21;
const char* SkyCaseLabel(int index);
void ApplySkyCase(int index, IMap* map, IViewPort* view);
void CheckSkyImages(CaptureResults& captures);
inline constexpr int WeatherCaptureCount = 7;
inline constexpr int GfsWeatherCaptureCount = 13;
inline constexpr int GfsProfileWeatherCaptureCount = 18;
const char* WeatherCaseLabel(int index);
void ApplyWeatherCase(int index, IMap* map, IViewPort* view);
void CheckWeatherImages(CaptureResults& captures, bool checkGfs = false, bool checkGfsProfile = false);
}

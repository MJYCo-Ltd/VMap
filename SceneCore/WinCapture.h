#pragma once

#include <vector>

bool CaptureWindowRgba(void* windowHandle, std::vector<unsigned char>& rgba, int& width, int& height);

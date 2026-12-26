#pragma once

#include <chrono>
#include <cmath>

namespace FlashTiming
{
inline double MonotonicSeconds()
{
    static const auto origin = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - origin).count();
}
inline bool IsOn(double elapsedSeconds, double frequency)
{
    const double interval = 1.0 / frequency;
    return std::fmod(elapsedSeconds, interval) < 0.5 * interval;
}
}
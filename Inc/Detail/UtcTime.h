#pragma once

#include <cstdint>

namespace VMap::Detail
{
constexpr double ToMjd(std::int64_t millisecondsSinceUnixEpoch)
{
    return 40587.0 + static_cast<double>(millisecondsSinceUnixEpoch) / 86400000.0;
}
}

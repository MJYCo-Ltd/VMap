#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <unordered_map>
#include <utility>

// Private terrain algorithms. Callers retain source-specific missing-value policy.
namespace TerrainMath
{
inline int Wrap(int value, int count) { return (value % count + count) % count; }
inline double Wrap(double value, double period)
{
    const double remainder = std::fmod(value, period);
    return remainder < 0.0 ? remainder + period : remainder;
}
inline double Longitude(double longitude, double west = -180.0)
{
    return west + Wrap(longitude - west, 360.0);
}
inline double Bilinear(double a, double b, double c, double d, double x, double y)
{
    return (a * (1.0 - x) + b * x) * (1.0 - y)
        + (c * (1.0 - x) + d * x) * y;
}
// Grid metadata is validated by the owning loader; samples retain its missing-value policy.
template<class Grid>
double SampleHeightGrid(const Grid& grid, double lonDeg, double latDeg)
{
    // All longitudes describe the same point at a pole; keep the mesh watertight there.
    const double lon = std::abs(latDeg) >= 90.0 ? grid.west : TerrainMath::Longitude(lonDeg, grid.west);
    const double x = (lon - grid.west) / grid.dx;
    const double y = (grid.north - latDeg) / grid.dy;
    const int x0 = std::clamp(static_cast<int>(std::floor(x)), 0, grid.width - 1);
    const int y0 = std::clamp(static_cast<int>(std::floor(y)), 0, grid.height - 1);
    const int x1 = std::min(x0 + 1, grid.width - 1);
    const int y1 = std::min(y0 + 1, grid.height - 1);
    const double tx = std::clamp(x - x0, 0.0, 1.0);
    const double ty = std::clamp(y - y0, 0.0, 1.0);
    const auto at = [&](int ix, int iy) {
        return static_cast<double>(grid.samples[static_cast<std::size_t>(iy * grid.width + ix)]);
    };
    return TerrainMath::Bilinear(at(x0,y0),at(x1,y0),at(x0,y1),at(x1,y1),tx,ty);
}
// Test the primary cell first; only a miss visits the full 3x3 neighborhood.
// A wrapped global grid and a bounded local patch have different edge policies.
template<class Sample>
void SampleNeighborhood(int column, int row, int columns, int rows, bool wrap, Sample sample)
{
    if(sample(column, row)) return;
    for(int y = std::max(0, row - 1); y <= std::min(row + 1, rows - 1); ++y)
        for(int dx = -1; dx <= 1; ++dx)
        {
            if(y == row && dx == 0) continue;
            const int x = column + dx;
            if(wrap || (x >= 0 && x < columns)) sample(wrap ? Wrap(x, columns) : x, y);
        }
}
// FIFO caches do not move hits. The focus cache explicitly selects LRU.
template<class Key, class Value, std::size_t Capacity, bool Lru = false>
class Cache
{
public:
    Value* Find(const Key& key)
    {
        auto found = values.find(key);
        if(found == values.end()) return nullptr;
        if constexpr(Lru)
        {
            order.erase(std::find(order.begin(), order.end(), key));
            order.push_back(key);
        }
        return &found->second;
    }
    Value& Insert(const Key& key, Value value)
    {
        auto found = values.find(key);
        if(found != values.end()) { found->second = std::move(value); return *Find(key); }
        order.push_back(key);
        auto inserted = values.emplace(key, std::move(value)).first;
        while(order.size() > Capacity) { values.erase(order.front()); order.pop_front(); }
        return inserted->second;
    }
private:
    static_assert(Capacity > 0);
    std::unordered_map<Key, Value> values;
    std::deque<Key> order;
};
}

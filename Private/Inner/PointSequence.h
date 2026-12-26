#ifndef VMAP_POINT_SEQUENCE_H
#define VMAP_POINT_SEQUENCE_H
#include <SceneGraph/SceneType.h>
#include <vector>
#include <mutex>
// Callers retain ownership, synchronization and change notification.
namespace PointSequence
{
enum class NegativeIndex { Append, Prepend };
inline void InsertPoint(std::vector<ScenePos>& points, int index, const ScenePos& pos, NegativeIndex negative = NegativeIndex::Append)
{
    if(index < 0 && negative == NegativeIndex::Prepend) index = 0;
    if(index < 0 || index > static_cast<int>(points.size()))
    {
        points.push_back(pos);
        return;
    }
    points.insert(points.begin() + index, pos);
}

inline bool ErasePoint(std::vector<ScenePos>& points, int index)
{
    if(index < 0 || index >= static_cast<int>(points.size()))
    {
        return false;
    }
    points.erase(points.begin() + index);
    return true;
}

inline bool ReplacePoint(std::vector<ScenePos>& points, int index, const ScenePos& pos)
{
    if(index < 0 || index >= static_cast<int>(points.size()))
    {
        return false;
    }
    points[static_cast<size_t>(index)] = pos;
    return true;
}

inline ScenePos PointAt(const std::vector<ScenePos>& points, int index)
{
    if(index < 0 || index >= static_cast<int>(points.size()))
    {
        return {};
    }
    return points[static_cast<size_t>(index)];
}
// A transient view: storage and ABI remain in each concrete node.
template<class Changed> class Operations
{
public:
    Operations(std::vector<ScenePos>& points, std::mutex& mutex, Changed changed):
        points(points), mutex(mutex), changed(changed) {}
    void Add(int index, const ScenePos& pos)
    {
        { std::lock_guard<std::mutex> lock(mutex); InsertPoint(points, index, pos); }
        changed();
    }
    bool Remove(int index)
    {
        { std::lock_guard<std::mutex> lock(mutex); if(!ErasePoint(points, index)) return false; }
        changed(); return true;
    }
    bool Update(int index, const ScenePos& pos)
    {
        { std::lock_guard<std::mutex> lock(mutex); if(!ReplacePoint(points, index, pos)) return false; }
        changed(); return true;
    }
    void Set(const std::vector<ScenePos>& value)
    {
        { std::lock_guard<std::mutex> lock(mutex); points = value; }
        changed();
    }
    void Clear()
    {
        { std::lock_guard<std::mutex> lock(mutex); points.clear(); }
        changed();
    }
private:
    std::vector<ScenePos>& points;
    std::mutex& mutex;
    Changed changed;
};
inline std::vector<ScenePos> Snapshot(const std::vector<ScenePos>& points, std::mutex& mutex)
{ std::lock_guard<std::mutex> lock(mutex); return points; }
inline int Count(const std::vector<ScenePos>& points, std::mutex& mutex)
{ std::lock_guard<std::mutex> lock(mutex); return static_cast<int>(points.size()); }
inline ScenePos Read(const std::vector<ScenePos>& points, std::mutex& mutex, int index)
{ std::lock_guard<std::mutex> lock(mutex); return PointAt(points, index); }
}
#endif

#include "Tool.h"
#include "QtSceneGraph.h"
#include "MapImpl.h"
#include "PlotNodes.h"
#include "SceneGroupImpl.h"
#include <Plot/Map/IMap.h>
#include <Plot/SceneShape/ICommonSceneNode.h>
#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
bool IsPickTool(const std::string& name)
{
    return name == "IPointPick" || name == "IntersectionPick";
}

ICommonSceneNode* Pickable(ISceneNode* node)
{
    if(!node || !node->IsVisible())
    {
        return nullptr;
    }
    if(auto* common = node->AsCommonSceneNode())
    {
        return common->CanPick() ? common : nullptr;
    }
    return nullptr;
}

bool Project(IMap* map, const ScenePos& pos, int& x, int& y)
{
    int sx = 0;
    int sy = 0;
    ScenePos copy = pos;
    if(!map || !map->ConvertCoord(sx, sy, copy, 1))
    {
        return false;
    }
    x = sx;
    y = sy;
    return true;
}

double Dist2(int x0, int y0, int x1, int y1)
{
    const double dx = static_cast<double>(x0 - x1);
    const double dy = static_cast<double>(y0 - y1);
    return dx * dx + dy * dy;
}

double SegmentDist2(int px, int py, int ax, int ay, int bx, int by)
{
    const double vx = static_cast<double>(bx - ax);
    const double vy = static_cast<double>(by - ay);
    const double wx = static_cast<double>(px - ax);
    const double wy = static_cast<double>(py - ay);
    const double len2 = vx * vx + vy * vy;
    double t = len2 > 0.0 ? (wx * vx + wy * vy) / len2 : 0.0;
    t = std::max(0.0, std::min(1.0, t));
    const double dx = static_cast<double>(ax) + vx * t - px;
    const double dy = static_cast<double>(ay) + vy * t - py;
    return dx * dx + dy * dy;
}

bool PointInPolygon(int x, int y, const std::vector<std::pair<int, int>>& ring)
{
    bool inside = false;
    for(size_t i = 0, j = ring.size() - 1; i < ring.size(); j = i++)
    {
        const int yi = ring[i].second;
        const int yj = ring[j].second;
        if((yi > y) == (yj > y))
        {
            continue;
        }
        const double xhit = ring[i].first + (static_cast<double>(y - yi) * (ring[j].first - ring[i].first)) /
                            static_cast<double>(yj - yi);
        if(x < xhit)
        {
            inside = !inside;
        }
    }
    return inside;
}

void Consider(unsigned int id, double dist2, double limit2, unsigned int& bestId, double& bestDist2)
{
    if(id == 0 || dist2 > limit2 || dist2 >= bestDist2)
    {
        return;
    }
    bestDist2 = dist2;
    bestId = id;
}

void HitPoint(IMap* map, CPointImpl* point, int x, int y, unsigned int& bestId, double& bestDist2)
{
    auto* pick = Pickable(point);
    if(!pick || point->GetCount() <= 0)
    {
        return;
    }
    int sx = 0;
    int sy = 0;
    if(!Project(map, point->Position(), sx, sy))
    {
        return;
    }
    Consider(pick->PickID(), Dist2(x, y, sx, sy), 18.0 * 18.0, bestId, bestDist2);
}

void HitLine(IMap* map, CLineImpl* line, int x, int y, unsigned int& bestId, double& bestDist2)
{
    auto* pick = Pickable(line);
    if(!pick)
    {
        return;
    }
    const auto points = line->GetMulPos();
    for(size_t i = 0; i + 1 < points.size(); ++i)
    {
        int ax = 0;
        int ay = 0;
        int bx = 0;
        int by = 0;
        if(!Project(map, points[i], ax, ay) || !Project(map, points[i + 1], bx, by))
        {
            continue;
        }
        Consider(pick->PickID(), SegmentDist2(x, y, ax, ay, bx, by), 12.0 * 12.0, bestId, bestDist2);
    }
}

void HitPolygon(IMap* map, CPolygonImpl* polygon, int x, int y, unsigned int& bestId, double& bestDist2)
{
    auto* pick = Pickable(polygon);
    if(!pick)
    {
        return;
    }
    std::vector<std::pair<int, int>> ring;
    for(const auto& pos : polygon->GetMulPos())
    {
        int sx = 0;
        int sy = 0;
        if(Project(map, pos, sx, sy))
        {
            ring.emplace_back(sx, sy);
        }
    }
    if(ring.size() < 3)
    {
        return;
    }
    if(PointInPolygon(x, y, ring))
    {
        Consider(pick->PickID(), 0.0, 1.0, bestId, bestDist2);
        return;
    }
    for(size_t i = 0; i < ring.size(); ++i)
    {
        const auto& a = ring[i];
        const auto& b = ring[(i + 1) % ring.size()];
        Consider(pick->PickID(), SegmentDist2(x, y, a.first, a.second, b.first, b.second),
                 12.0 * 12.0, bestId, bestDist2);
    }
}

void HitLabel(IMap* map, CLabelImpl* label, int x, int y, unsigned int& bestId, double& bestDist2)
{
    auto* pick = Pickable(label);
    if(!pick)
    {
        return;
    }
    int sx = 0;
    int sy = 0;
    if(!Project(map, label->Pos(), sx, sy))
    {
        return;
    }
    Consider(pick->PickID(), Dist2(x, y, sx, sy), 28.0 * 28.0, bestId, bestDist2);
}

void HitNodeTree(IMap* map, ISceneNode* node, int x, int y, unsigned int& bestId, double& bestDist2)
{
    if(!node)
    {
        return;
    }
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node))
    {
        for(auto* child : group->Children())
        {
            HitNodeTree(map, child, x, y, bestId, bestDist2);
        }
    }
    if(auto* point = dynamic_cast<CMapPointImpl*>(node))
    {
        HitPoint(map, point->DrawPoint(), x, y, bestId, bestDist2);
    }
    if(auto* line = dynamic_cast<CMapLineImpl*>(node))
    {
        HitLine(map, line->DrawLine(), x, y, bestId, bestDist2);
    }
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node))
    {
        HitPolygon(map, polygon->DrawPolygon(), x, y, bestId, bestDist2);
    }
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node))
    {
        HitNodeTree(map, location->SceneNode(), x, y, bestId, bestDist2);
    }
    if(auto* point = dynamic_cast<CPointImpl*>(node))
    {
        HitPoint(map, point, x, y, bestId, bestDist2);
    }
    if(auto* line = dynamic_cast<CLineImpl*>(node))
    {
        HitLine(map, line, x, y, bestId, bestDist2);
    }
    if(auto* polygon = dynamic_cast<CPolygonImpl*>(node))
    {
        HitPolygon(map, polygon, x, y, bestId, bestDist2);
    }
    if(auto* label = dynamic_cast<CLabelImpl*>(node))
    {
        HitLabel(map, label, x, y, bestId, bestDist2);
    }
}
}

CTool::CTool(ISceneGraph* scene):
    ITool(scene)
{
}

CTool::~CTool()
{
    m_observers.Close();
}

std::vector<std::string> CTool::AllTool() const
{
    return {"IPointPick", "IntersectionPick"};
}

bool CTool::SelecteTool(const std::string& sToolID)
{
    if(!IsPickTool(sToolID))
    {
        return false;
    }
    std::string old;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_current == sToolID)
        {
            return false;
        }
        old = m_current;
        m_current = sToolID;
    }
    m_observers.Notify([&](PickMessage* observer) { observer->ToolChanged(old.c_str(), sToolID.c_str()); });
    return true;
}

void CTool::UnSelecteTool()
{
    std::string old;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if(m_current.empty())
        {
            return;
        }
        old = m_current;
        m_current.clear();
    }
    m_observers.Notify([&](PickMessage* observer) { observer->ToolChanged(old.c_str(), ""); });
}

const std::string& CTool::CurrentTool()
{
    return m_current;
}

void CTool::SubPickMessage(PickMessage* pSub)
{
    m_observers.Add(pSub, false);
}

void CTool::UnSubPickMessage(PickMessage* pSub)
{
    m_observers.Remove(pSub);
}

unsigned int CTool::HitNode(int x, int y) const
{
    auto* scene = dynamic_cast<QtSceneGraph*>(m_pSceneGraph);
    if(!scene || !scene->GetMap() || !scene->mapImpl())
    {
        return 0;
    }
    unsigned int bestId = 0;
    double bestDist2 = std::numeric_limits<double>::max();
    for(auto* child : scene->mapImpl()->Snapshot().children)
    {
        HitNodeTree(scene->GetMap(), child, x, y, bestId, bestDist2);
    }
    if(scene->userRoot())
    {
        HitNodeTree(scene->GetMap(), scene->userRoot(), x, y, bestId, bestDist2);
    }
    return bestId;
}

void CTool::HandlePick(int x, int y, unsigned int eventType)
{
    std::string current;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        current = m_current;
    }
    if(!IsPickTool(current))
    {
        return;
    }
    const unsigned int id = HitNode(x, y);
    m_observers.Notify([&](PickMessage* observer) { observer->PickID(id, eventType); });
}

#ifndef VMAP_SCENE_TRAVERSAL_H
#define VMAP_SCENE_TRAVERSAL_H
#include "SceneGroupImpl.h"
#include "SceneGroups.h"
#include "MapImpl.h"
#include "PlotNodes.h"
#include "ExtraNodes.h"
#include "SatelliteNodes.h"
#include "SpaceEnv.h"
#include "RenderTopology.h"
#include "RenderMatchIndex.h"
#include <unordered_set>
namespace SceneTree
{
// Business links, including private draw nodes owned by map proxies. Visibility
// and engine attachments are projections applied by each consumer.
inline std::vector<ISceneNode*> Children(ISceneNode* node)
{
    if(auto* map = dynamic_cast<CMapImpl*>(node)) return map->Children();
    if(auto* group = dynamic_cast<CSceneGroupImpl*>(node)) return group->Children();
    if(auto* group = dynamic_cast<CFlashGroupImpl*>(node)) return group->Children();
    if(auto* group = dynamic_cast<CScaleGroupImpl*>(node)) return group->Children();
    if(auto* group = dynamic_cast<CLodGroupImpl*>(node)) return group->Children();
    if(auto* group = dynamic_cast<CCameraGroupImpl*>(node)) return group->Children();
    if(auto* group = dynamic_cast<CAttitudeGroupImpl*>(node)) return group->Children();
    if(auto* group = dynamic_cast<CScreenGroupImpl*>(node)) return group->Children();
    if(auto* group = dynamic_cast<CVisualGroupImpl*>(node)) return group->Children();
    if(auto* satellite = dynamic_cast<CSatelliteImpl*>(node)) return satellite->Children();
    if(auto* env = dynamic_cast<CSpaceEnvImpl*>(node)) return env->Children();
    if(auto* location = dynamic_cast<CMapLocationImpl*>(node)) return {location->SceneNode()};
    if(auto* point = dynamic_cast<CMapPointImpl*>(node)) return {point->DrawPoint()};
    if(auto* line = dynamic_cast<CMapLineImpl*>(node)) return {line->DrawLine()};
    if(auto* polygon = dynamic_cast<CMapPolygonImpl*>(node)) return {polygon->DrawPolygon()};
    if(auto* polygon = dynamic_cast<CMapPolygon3DImpl*>(node)) return {polygon->DrawPolygon()};
    return {};
}
inline bool Reaches(ISceneNode* node, const ISceneNode* target)
{
    std::vector<ISceneNode*> pending{node};
    std::unordered_set<ISceneNode*> visited;
    while(!pending.empty())
    {
        auto* current = pending.back(); pending.pop_back();
        if(current == target) return true;
        if(!current || !visited.insert(current).second) continue;
        const auto children = Children(current);
        pending.insert(pending.end(), children.begin(), children.end());
    }
    return false;
}
// Each recursive entry point owns a distinct tag, and resets on outer exit.
template<class Tag> class Visit
{
    struct State { unsigned depth{}; std::unordered_set<ISceneNode*> seen[2]; };
    inline static thread_local State state;
    bool entered;
public:
    explicit Visit(ISceneNode* node, bool dominant = false)
    {
        if(state.depth++ == 0) { state.seen[0].clear(); state.seen[1].clear(); }
        entered = node && (dominant || !state.seen[1].contains(node)) &&
                  state.seen[dominant ? 1 : 0].insert(node).second;
    }
    ~Visit() { if(--state.depth == 0) { state.seen[0].clear(); state.seen[1].clear(); } }
    explicit operator bool() const { return entered; }
};
}
#endif

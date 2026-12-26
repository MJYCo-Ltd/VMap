#ifndef VMAP_SCENE_CHILDREN_H
#define VMAP_SCENE_CHILDREN_H
#include "SceneTraversal.h"
#include "QtSceneGraph.h"
#include <algorithm>
#include <mutex>
#include <utility>
namespace SceneTree
{
// Serialize edge changes so opposite concurrent attachments cannot both pass
// cycle detection. Rendering is independent of these business links.
inline std::mutex edgeMutex;
// Call with edgeMutex held, before taking the parent's child-list lock:
// traversal can read the parent's list through another branch of the DAG.
inline bool CanAttach(ISceneNode* parent, ISceneNode* node)
{
    return node && node != parent && parent->GetBoundSceneGraph() &&
           node->GetBoundSceneGraph() == parent->GetBoundSceneGraph() && !Reaches(node, parent);
}
// Edge mutations shared by containers and the map's reference projection.
// The caller owns edgeMutex and the corresponding child-list lock.
inline bool InsertLocked(std::vector<ISceneNode*>& children, ISceneNode* node)
{
    if(std::find(children.begin(), children.end(), node) != children.end()) return false;
    children.push_back(node);
    return true;
}
inline bool EraseLocked(std::vector<ISceneNode*>& children, ISceneNode* node)
{
    auto it = std::find(children.begin(), children.end(), node);
    if(it == children.end()) return false;
    children.erase(it);
    return true;
}
inline void ReplaceLocked(std::vector<ISceneNode*>& children, std::vector<ISceneNode*> replacement)
{
    children = std::move(replacement);
}
inline bool Add(ISceneNode* parent, std::mutex& mutex,
                std::vector<ISceneNode*>& children, ISceneNode* node)
{
    if(!node || node == parent) return false;
    std::lock_guard<std::mutex> edges(edgeMutex);
    if(!CanAttach(parent, node)) return false;
    std::lock_guard<std::mutex> lock(mutex);
    if(!InsertLocked(children, node)) return false;
    QtSceneGraph::StructureChanged(parent->GetBoundSceneGraph());
    return true;
}
inline bool Contains(const ISceneNode* parent, std::mutex& mutex,
                     const std::vector<ISceneNode*>& children, const ISceneNode* node)
{
    if(!node) return false;
    if(node == parent) return true;
    std::lock_guard<std::mutex> lock(mutex);
    return std::find(children.begin(), children.end(), node) != children.end();
}
inline bool Remove(ISceneNode* parent, std::mutex& mutex, std::vector<ISceneNode*>& children, ISceneNode* node)
{
    std::lock_guard<std::mutex> edges(edgeMutex);
    std::lock_guard<std::mutex> lock(mutex);
    if(!EraseLocked(children, node)) return false;
    QtSceneGraph::StructureChanged(parent->GetBoundSceneGraph());
    return true;
}
inline std::vector<ISceneNode*> Copy(std::mutex& mutex, const std::vector<ISceneNode*>& children)
{
    std::lock_guard<std::mutex> lock(mutex);
    return children;
}
}
#endif

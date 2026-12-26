#ifndef VMAP_SCENE_CHILDREN_H
#define VMAP_SCENE_CHILDREN_H
#include "SceneTraversal.h"
#include <Inner/IOsgSceneNode.h>
#include <algorithm>
#include <mutex>
namespace SceneTree
{
// Serialize edge changes so opposite concurrent attachments cannot both pass
// cycle detection. Initialization and notifications never run under these locks.
inline std::mutex edgeMutex;
inline bool Add(ISceneNode* parent, std::mutex& mutex,
                std::vector<ISceneNode*>& children, ISceneNode* node)
{
    if(!node || node == parent) return false;
    if(auto* osg = dynamic_cast<IOsgSceneNode*>(node)) osg->Init();
    std::lock_guard<std::mutex> edges(edgeMutex);
    if(Reaches(node, parent)) return false;
    std::lock_guard<std::mutex> lock(mutex);
    if(std::find(children.begin(), children.end(), node) != children.end()) return false;
    children.push_back(node);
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
inline bool Remove(std::mutex& mutex, std::vector<ISceneNode*>& children, ISceneNode* node)
{
    std::lock_guard<std::mutex> edges(edgeMutex);
    std::lock_guard<std::mutex> lock(mutex);
    auto it = std::find(children.begin(), children.end(), node);
    if(it == children.end()) return false;
    children.erase(it);
    return true;
}
inline std::vector<ISceneNode*> Copy(std::mutex& mutex, const std::vector<ISceneNode*>& children)
{
    std::lock_guard<std::mutex> lock(mutex);
    return children;
}
}
#endif

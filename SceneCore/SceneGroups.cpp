#include "SceneChildren.h"
#include "SceneGroups.h"
#include "QtSceneGraph.h"
#include <Inner/IOsgSceneNode.h>
#include <SceneGraph/ISceneGraph.h>
#include <algorithm>

namespace
{
template<typename Group>
bool AddChild(Group* group, ISceneNode* node)
{
    if(!SceneTree::Add(group, group->m_groupMutex, group->m_groupChildren, node)) return false;
    group->RequestGroupRender();
    return true;
}

template<typename Group>
bool ContainsChild(const Group* group, const ISceneNode* node)
{
    return SceneTree::Contains(group, group->m_groupMutex, group->m_groupChildren, node);
}

template<typename Group>
bool RemoveChild(Group* group, ISceneNode* node)
{
    if(!SceneTree::Remove(group, group->m_groupMutex, group->m_groupChildren, node)) return false;
    group->RequestGroupRender();
    return true;
}

template<typename Group>
std::vector<ISceneNode*> CopyChildren(const Group* group)
{
    return SceneTree::Copy(group->m_groupMutex, group->m_groupChildren);
}

}

#define VMAP_GROUP_IMPL(Class, IFace) \
Class::Class(ISceneGraph* scene): IFace(scene) {} \
void Class::RequestGroupRender() { if(auto* scene = dynamic_cast<QtSceneGraph*>(m_pSceneGraph)) scene->PlotChanges().Publish(static_cast<ISceneNode*>(this)); QtSceneGraph::RequestRender(m_pSceneGraph); } \
bool Class::AddSceneNode(ISceneNode* node) { return AddChild(this, node); } \
bool Class::ContainsSceneNode(const ISceneNode* node) const { return ContainsChild(this, node); } \
bool Class::RemoveSceneNode(ISceneNode* node) { return RemoveChild(this, node); } \
std::vector<ISceneNode*> Class::Children() const { return CopyChildren(this); }

VMAP_GROUP_IMPL(CFlashGroupImpl, ISceneFlashGroup)
VMAP_GROUP_IMPL(CScaleGroupImpl, ISceneScaleGroup)
VMAP_GROUP_IMPL(CLodGroupImpl, ISceneLodGroup)
VMAP_GROUP_IMPL(CCameraGroupImpl, ISceneCameraGroup)
VMAP_GROUP_IMPL(CAttitudeGroupImpl, ISceneAttitudeGroup)
VMAP_GROUP_IMPL(CScreenGroupImpl, ISceneScreenGroup)
VMAP_GROUP_IMPL(CVisualGroupImpl, ISceneVisualGroup)

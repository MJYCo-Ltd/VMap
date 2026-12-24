#include "SceneGroups.h"
#include <Inner/IRender.h>
#include <SceneGraph/ISceneGraph.h>
#include <algorithm>

namespace
{
template<typename Group>
bool AddChild(Group* group, ISceneNode* node)
{
    if(!group || node == nullptr || group->ContainsSceneNode(node))
    {
        return false;
    }
    if(auto* osg = node->AsOsgSceneNode())
    {
        osg->Init();
    }
    {
        std::lock_guard<std::mutex> lock(group->m_groupMutex);
        group->m_groupChildren.push_back(node);
    }
    group->RequestGroupRender();
    return true;
}

template<typename Group>
bool ContainsChild(const Group* group, const ISceneNode* node)
{
    if(node == group)
    {
        return true;
    }
    std::lock_guard<std::mutex> lock(group->m_groupMutex);
    return std::find(group->m_groupChildren.begin(), group->m_groupChildren.end(), node) != group->m_groupChildren.end();
}

template<typename Group>
bool RemoveChild(Group* group, ISceneNode* node)
{
    {
        std::lock_guard<std::mutex> lock(group->m_groupMutex);
        auto it = std::find(group->m_groupChildren.begin(), group->m_groupChildren.end(), node);
        if(it == group->m_groupChildren.end())
        {
            return false;
        }
        group->m_groupChildren.erase(it);
    }
    group->RequestGroupRender();
    return true;
}

template<typename Group>
std::vector<ISceneNode*> CopyChildren(const Group* group)
{
    std::lock_guard<std::mutex> lock(group->m_groupMutex);
    return group->m_groupChildren;
}

void InitGroupNode(IOsgSceneNode* node)
{
    node->Init();
}
}

#define VMAP_GROUP_IMPL(Class, IFace) \
Class::Class(ISceneGraph* scene): IFace(scene) { Init(); } \
void Class::InitNode() { m_pProgramNode = vsg::Group::create(); m_pRootNode = m_pProgramNode; } \
void Class::RequestGroupRender() { if(m_pSceneGraph && m_pSceneGraph->SceneGraphRender()) m_pSceneGraph->SceneGraphRender()->RequestRender(); } \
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

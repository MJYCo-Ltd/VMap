#include "SceneChildren.h"
#include "SceneGroupImpl.h"
#include "QtSceneGraph.h"
#include <Inner/IOsgSceneNode.h>
#include <SceneGraph/ISceneGraph.h>
#include <algorithm>

CSceneGroupImpl::CSceneGroupImpl(ISceneGraph* scene):
    ISceneGroup(scene)
{
    Init();
}

void CSceneGroupImpl::InitNode()
{
    m_pProgramNode = vsg::Group::create();
    m_pRootNode = m_pProgramNode;
}

bool CSceneGroupImpl::AddSceneNode(ISceneNode* node)
{
    if(!SceneTree::Add(this, m_stateMutex, m_children, node)) return false;
    QtSceneGraph::RequestRender(m_pSceneGraph);
    return true;
}

bool CSceneGroupImpl::ContainsSceneNode(const ISceneNode* node) const
{
    return SceneTree::Contains(this, m_stateMutex, m_children, node);
}

bool CSceneGroupImpl::RemoveSceneNode(ISceneNode* node)
{
    if(!SceneTree::Remove(m_stateMutex, m_children, node)) return false;
    QtSceneGraph::RequestRender(m_pSceneGraph);
    return true;
}

std::vector<ISceneNode*> CSceneGroupImpl::Children() const
{
    return SceneTree::Copy(m_stateMutex, m_children);
}

void CSceneGroupImpl::ShowTopChanged()
{
    QtSceneGraph::RequestRender(m_pSceneGraph);
}

CCommonNodeImpl::CCommonNodeImpl(ISceneGraph* scene):
    ICommonSceneNode(scene)
{
    Init();
}

void CCommonNodeImpl::ShowTopChanged()
{
    QtSceneGraph::RequestRender(m_pSceneGraph);
}

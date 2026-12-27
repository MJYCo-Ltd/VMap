#include "SceneChildren.h"
#include "SceneGroupImpl.h"
#include "QtSceneGraph.h"
#include <Inner/IOsgSceneNode.h>
#include <SceneGraph/ISceneGraph.h>
#include <algorithm>

CSceneGroupImpl::CSceneGroupImpl(ISceneGraph* scene):
    ISceneGroup(scene)
{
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
    if(!SceneTree::Remove(this, m_stateMutex, m_children, node)) return false;
    QtSceneGraph::RequestRender(m_pSceneGraph);
    return true;
}

std::vector<ISceneNode*> CSceneGroupImpl::Children() const
{
    return SceneTree::Copy(m_stateMutex, m_children);
}

void CSceneGroupImpl::ShowTopChanged()
{
    if(auto* scene = dynamic_cast<QtSceneGraph*>(m_pSceneGraph)) scene->PlotChanges().Publish(static_cast<ISceneNode*>(this));
    QtSceneGraph::RequestRender(m_pSceneGraph);
}

CCommonNodeImpl::CCommonNodeImpl(ISceneGraph* scene):
    ICommonSceneNode(scene)
{
}

void CCommonNodeImpl::ShowTopChanged()
{
    if(auto* scene = dynamic_cast<QtSceneGraph*>(m_pSceneGraph)) scene->PlotChanges().Publish(static_cast<ISceneNode*>(this));
    QtSceneGraph::RequestRender(m_pSceneGraph);
}

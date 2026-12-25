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
    if(node == nullptr || ContainsSceneNode(node))
    {
        return false;
    }
    if(auto* osg = dynamic_cast<IOsgSceneNode*>(node))
    {
        osg->Init();
    }
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_children.push_back(node);
    }
    QtSceneGraph::RequestRender(m_pSceneGraph);
    return true;
}

bool CSceneGroupImpl::ContainsSceneNode(const ISceneNode* node) const
{
    if(node == this) return true;
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return std::find(m_children.begin(), m_children.end(), node) != m_children.end();
}

bool CSceneGroupImpl::RemoveSceneNode(ISceneNode* node)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto it = std::find(m_children.begin(), m_children.end(), node);
        if(it == m_children.end())
        {
            return false;
        }
        m_children.erase(it);
    }
    QtSceneGraph::RequestRender(m_pSceneGraph);
    return true;
}

std::vector<ISceneNode*> CSceneGroupImpl::Children() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_children;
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

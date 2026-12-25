#include "SceneGroupImpl.h"
#include <Inner/IRender.h>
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
    if(auto* osg = node->AsOsgSceneNode())
    {
        osg->Init();
    }
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_children.push_back(node);
    }
    if(m_pSceneGraph && m_pSceneGraph->SceneGraphRender())
    {
        m_pSceneGraph->SceneGraphRender()->RequestRender();
    }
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
    if(m_pSceneGraph && m_pSceneGraph->SceneGraphRender())
    {
        m_pSceneGraph->SceneGraphRender()->RequestRender();
    }
    return true;
}

std::vector<ISceneNode*> CSceneGroupImpl::Children() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_children;
}

void CSceneGroupImpl::ShowTopChanged()
{
    if(m_pSceneGraph && m_pSceneGraph->SceneGraphRender())
    {
        m_pSceneGraph->SceneGraphRender()->RequestRender();
    }
}

CCommonNodeImpl::CCommonNodeImpl(ISceneGraph* scene):
    ICommonSceneNode(scene)
{
    Init();
}

void CCommonNodeImpl::ShowTopChanged()
{
    if(m_pSceneGraph && m_pSceneGraph->SceneGraphRender())
    {
        m_pSceneGraph->SceneGraphRender()->RequestRender();
    }
}

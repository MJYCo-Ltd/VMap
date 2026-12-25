#ifndef INTERFACE_OSG_SCENE_NODE_H
#define INTERFACE_OSG_SCENE_NODE_H
#include <vsg/nodes/Group.h>
#include <SceneGraph/INodeAbility.h>
#include <Plot/SceneShape/ICommonSceneNode.h>
#include <vsg/nodes/Node.h>
#include <vsg/nodes/StateGroup.h>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <map>
#include <Detail/ObserverList.h>

class IOsgSceneNode;

/**
 * @brief 场景依附节点
 */
class ISceneNodeAttach
{
public:
    ISceneNodeAttach(){}
    virtual ~ISceneNodeAttach(){}

    virtual void NodeVisibleChanged(bool){}
    virtual void AddIntoParent(vsg::Group*){}
    virtual void DelFromParent(vsg::Group*){}
    virtual void AttachNodeRemoved(IOsgSceneNode*){}
};

/**
 * @brief VSG 场景节点适配，保留原接口名以兼容既有调用
 */
class IOsgSceneNode
{
public:
    IOsgSceneNode(){}

    virtual void AbilityChanged(){}
    virtual ~IOsgSceneNode()
    {
        IOsgSceneNode::PrepareForRemoval();
    }

    std::weak_ptr<void> GetLifetime() const{return std::atomic_load(&m_lifetime);}

    std::shared_ptr<ObserverList<ISceneNodeAttach>> AttachObservers() const
    {
        return m_allAttach;
    }

    virtual void PrepareForRemoval()
    {
        {
            std::lock_guard<std::mutex> lock(m_attachMutex);
            if(m_attachRemovalPrepared)
            {
                return;
            }
            m_attachRemovalPrepared = true;
            m_attachClosing = true;
            std::atomic_store(&m_lifetime,std::shared_ptr<void>{});
        }
        m_allAttach->Notify([this](ISceneNodeAttach* one)
        {
            one->AttachNodeRemoved(this);
        });
        m_allAttach->Close();
    }

    void Init(){if(!m_bInit){m_ownerThread = std::this_thread::get_id();m_bInit = true;InitNode();}}

    bool IsOnOwnerThread() const
    {
        return m_bInit && m_ownerThread == std::this_thread::get_id();
    }

    virtual void InitNode(){m_pProgramNode=vsg::Group::create();}

    vsg::Node* GetOsgNode(){return(m_pRootNode);}
    virtual vsg::Node* GetRealNode(){return(m_pProgramNode);}

    virtual void BindVisualOverlay(vsg::StateGroup* overlay)=0;
    virtual void UnbindVisualOverlay(vsg::StateGroup* overlay)=0;

    void SetCanDelete(bool bTimerDelete){m_bCanDelete = bTimerDelete;}

    bool CanDelete() const
    {
        return m_bCanDelete && m_bInit && m_pProgramNode &&
                m_pProgramNode->referenceCount()<2;
    }

    bool BindAttach(ISceneNodeAttach* pAttachNode)
    {
        std::lock_guard<std::mutex> lock(m_attachMutex);
        return !m_attachClosing && m_allAttach->Add(pAttachNode,false);
    }

    bool RemoveAttach(ISceneNodeAttach* pAttachNode)
    {
        return m_allAttach->Remove(pAttachNode);
    }

    void AddToGroup(vsg::Group* pParent)
    {
        NotifyParentChanged(pParent,true);
    }

    void DelFromGroup(vsg::Group* pParent)
    {
        NotifyParentChanged(pParent,false);
    }

protected:
    void NotifyParentChanged(vsg::Group* parent,bool added)
    {
        const auto identity = std::make_shared<char>();
        {
            std::lock_guard<std::mutex> lock(m_attachMutex);
            if(added && m_attachClosing) return;
            m_parentNotifications[parent] = identity;
        }
        m_allAttach->Notify([this,parent,added,identity](ISceneNodeAttach* one)
        {
            {
                std::lock_guard<std::mutex> lock(m_attachMutex);
                auto found = m_parentNotifications.find(parent);
                if(found == m_parentNotifications.end() || found->second != identity) return;
            }
            if(added) one->AddIntoParent(parent);
            else one->DelFromParent(parent);
        });
        if(!added)
        {
            std::lock_guard<std::mutex> lock(m_attachMutex);
            auto found = m_parentNotifications.find(parent);
            if(found != m_parentNotifications.end() && found->second == identity)
                m_parentNotifications.erase(found);
        }
    }

    void BeginRemoval()
    {
        std::lock_guard<std::mutex> lock(m_attachMutex);
        m_attachClosing = true;
        std::atomic_store(&m_lifetime,std::shared_ptr<void>{});
    }

    virtual void AddNode(vsg::Group* pGroup,vsg::Node* pNode)=0;
    virtual void DelNode(vsg::Group* pGroup,vsg::Node* pNode)=0;

protected:
    std::shared_ptr<void>       m_lifetime{std::make_shared<char>()};
    std::thread::id             m_ownerThread;
    bool                       m_bInit{false};
    bool                       m_bCanDelete{true};
    unsigned                   m_unStateSet{};
    vsg::ref_ptr<vsg::Node>    m_pRootNode;
    vsg::ref_ptr<vsg::Group>   m_pProgramNode;
    std::shared_ptr<ObserverList<ISceneNodeAttach>> m_allAttach{
        std::make_shared<ObserverList<ISceneNodeAttach>>()};
    std::mutex                 m_attachMutex;
    std::map<vsg::Group*,std::shared_ptr<char>> m_parentNotifications;
    bool                       m_attachClosing{false};
    bool                       m_attachRemovalPrepared{false};
};

/**
 * @brief 能力与节点的私有绑定；与业务属性共用原有能力锁。
 */
class VMapNodeAbilityBinding
{
public:
    explicit VMapNodeAbilityBinding(std::mutex& mutex):
        m_bindingMutex(mutex)
    {
    }

    virtual ~VMapNodeAbilityBinding() = default;

    void BoundNode(ICommonSceneNode* node)
    {
        {
            std::lock_guard<std::mutex> lock(m_bindingMutex);
            if(m_node == node || (node != nullptr && m_node != nullptr))
            {
                return;
            }
            m_node = node;
        }
        if(auto* internal = dynamic_cast<IOsgSceneNode*>(node))
        {
            internal->AbilityChanged();
        }
    }

protected:
    void NotifyNode()
    {
        ICommonSceneNode* node = nullptr;
        {
            std::lock_guard<std::mutex> lock(m_bindingMutex);
            node = m_node;
        }
        if(auto* internal = dynamic_cast<IOsgSceneNode*>(node))
        {
            internal->AbilityChanged();
        }
    }

private:
    std::mutex& m_bindingMutex;
    ICommonSceneNode* m_node{};
};
#endif

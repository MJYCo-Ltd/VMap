#ifndef INTERFACE_OSG_SCENE_NODE_H
#define INTERFACE_OSG_SCENE_NODE_H
#include <Plot/SceneShape/ICommonSceneNode.h>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>

// Private business identity and lifetime. Engine resources belong to the scene's
// renderer; the opaque identity is also unique across dynamic-library callers.
class IOsgSceneNode
{
public:
    using NodeId = std::shared_ptr<const void>;
    IOsgSceneNode() = default;
    IOsgSceneNode(const IOsgSceneNode&) = delete;
    IOsgSceneNode& operator=(const IOsgSceneNode&) = delete;
    virtual ~IOsgSceneNode() { IOsgSceneNode::PrepareForRemoval(); }

    const NodeId& Id() const { return m_identity; }
    std::weak_ptr<void> GetLifetime() const { return std::atomic_load(&m_lifetime); }
    static std::uint64_t LifetimeRevision() { return s_lifetimeRevision.load(std::memory_order_acquire); }
    virtual void AbilityChanged() {}
    virtual void PrepareForRemoval()
    {
        std::atomic_store(&m_lifetime, std::shared_ptr<void>{});
    }

private:
    inline static std::atomic<std::uint64_t> s_lifetimeRevision{};
    struct LifetimeToken
    {
        ~LifetimeToken() { s_lifetimeRevision.fetch_add(1, std::memory_order_release); }
    };
    const NodeId m_identity{std::make_shared<char>()};
    std::shared_ptr<void> m_lifetime{std::make_shared<LifetimeToken>()};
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

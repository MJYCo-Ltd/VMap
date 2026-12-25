#ifndef INTERFACE_COMMON_SCENE_NODE_HEARDER_H
#define INTERFACE_COMMON_SCENE_NODE_HEARDER_H

#include <SceneGraph/ISceneNode.h>

/**
 * @brief 场景节点类
 */
class ICommonSceneNode:public ISceneNode
{
public:
    CONSTRUCTOR(ICommonSceneNode,ISceneNode)

    /**
     * @brief 设置节点是否可以被点选
     */
    void SetCanPick(bool bCanPick)
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        if(m_bCanPick != bCanPick)
        {
            m_bCanPick = bCanPick;
            PickStateChanged();
        }
    }
    bool CanPick()
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        return m_bCanPick;
    }
    unsigned int PickID()
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        return m_unID;
    }
    bool MatchesPickID(unsigned int id)
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        return m_bCanPick && m_unID != 0 && m_unID == id;
    }

    /**
     * @brief 设置节点总是显示
     */
    virtual void AlwasOnTop(bool bOpen)=0;
    bool IsAlwasOnTop()const
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        return m_bShowTop;
    }

    /**
     * @brief 获取或者创建能力
     * @return 指定类型的能力，如果是复合能力，则返回设置的能力中
     *         最小值对应的能力
     * @attention 如果传入的类型是复合类型，那么会创建出来所有的能力
     *            仅创建已支持项，返回其中最小值对应的能力。
     *            返回借用指针，移除能力或退役节点前调用方须停止使用。
     */
    virtual INodeAbility* GetOrCreateAbility(ABILITY_TYPE)=0;
    virtual bool RemoveAbility(ABILITY_TYPE)=0;

    ICommonSceneNode* AsCommonSceneNode() override{return(this);}
protected:
    virtual ~ICommonSceneNode(){}
    virtual void PickStateChanged()=0;
    virtual void ShowTopChanged()=0;

protected:
    ABILITY_TYPE m_emAbility{NO_ABILITY};
    bool         m_bCanPick{false};
    bool         m_bShowTop{false};
    unsigned int m_unID{};
};

#endif  // INTERFACE_COMMON_SCENE_NODE_HEARDER_H

#ifndef INTERFACE_HUD_NODE_HEARDER_H
#define INTERFACE_HUD_NODE_HEARDER_H
#include <SceneGraph/ISceneNode.h>
#include <Hud/HudType.h>
/**
 * @brief 视口的屏显类
 */
class IHudNode:public ISceneNode
{
    friend class CHudNodeBase;
public:
    CONSTRUCTOR(IHudNode,ISceneNode)

    /**
     * @brief 设置节点在屏幕上的位置
     * @return
     */
    void SetHudPos(const HudPos& rHudPos){std::lock_guard<std::mutex> lock(m_propertyMutex);JUDGE_EQUAL_CALL_FUNCTION(rHudPos,m_stHudPos,HudPosChanged)}
    HudPos GetHudPos()const{std::lock_guard<std::mutex> lock(m_propertyMutex);return(m_stHudPos);}

    /**
     * @brief 设置节点在屏幕位置的类型
     * @return
     */
    void SetPosType(HUD_POS_TYPE type){std::lock_guard<std::mutex> lock(m_propertyMutex);JUDGE_EQUAL_CALL_FUNCTION(type,m_emHudPosType,HudTypeChanged)}
    const HUD_POS_TYPE PosType()const{std::lock_guard<std::mutex> lock(m_propertyMutex);return(m_emHudPosType);}

    virtual void HudTypeChanged()=0;
protected:
    virtual ~IHudNode(){}
    virtual void HudPosChanged()=0;

protected:
    HudPos       m_stHudPos;
    HUD_POS_TYPE m_emHudPosType{HUD_DOWN_LEFT};
};

#endif /// INTERFACE_HUD_NODE_HEARDER_H

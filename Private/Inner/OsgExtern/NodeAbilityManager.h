#ifndef NODEABILITYMANAGER_HEADER_H
#define NODEABILITYMANAGER_HEADER_H

#include <SceneGraph/SceneType.h>
#include <SceneGraph/INodeAbility.h>

/**
 * @brief 根据能力类型创建和移除节点能力
 */
class CNodeAbilityManager
{
public:
    static CNodeAbilityManager* GetInstance();

    /**
     * @brief 根据类型创建能力
     * @param emType 能力类型
     * @return 能力值
     */
    INodeAbility* CreateAbility(ABILITY_TYPE emType);

    /**
     * @brief 删除能力
     * @param 能力指针
     * @return
     */
    bool RemoveAbility(INodeAbility*& pNodeAbility);
protected:
    CNodeAbilityManager(){}
};

#endif // NODEABILITYMANAGER_HEADER_H

#ifndef INTERFACE_NODE_ABILITY_HEARDER_H
#define INTERFACE_NODE_ABILITY_HEARDER_H

#include <mutex>

class IFlashAbility;
class IFlatAbility;

/**
 * @brief 场景节点能力的业务接口
 */
class INodeAbility
{
public:
    virtual ~INodeAbility(){}

    virtual IFlashAbility* AsFlashAbility(){return nullptr;}
    virtual IFlatAbility* AsFlatAbility(){return nullptr;}

protected:
    mutable std::mutex m_abilityMutex;
};

#endif // INTERFACE_NODE_ABILITY_HEARDER_H

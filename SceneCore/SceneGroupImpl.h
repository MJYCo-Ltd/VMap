#ifndef VMAP_SCENEGROUPIMPL_H
#define VMAP_SCENEGROUPIMPL_H

#include "AlwaysOnTop.h"
#include "NodeAbilityStore.h"
#include <Plot/SceneShape/ICommonSceneNode.h>
#include <SceneGraph/ISceneGroup.h>
#include <Inner/IOsgSceneNode.h>
#include <mutex>
#include <vector>

class CSceneGroupImpl : public ISceneGroup, public IOsgSceneNode
{
public:
    explicit CSceneGroupImpl(ISceneGraph* scene);
    bool AddSceneNode(ISceneNode* node) override;
    bool ContainsSceneNode(const ISceneNode* node) const override;
    bool RemoveSceneNode(ISceneNode* node) override;
    std::vector<ISceneNode*> Children() const;
    VMAP_ALWAYS_ON_TOP
    VMAP_NODE_ABILITY
    void AbilityChanged() override { ShowTopChanged(); }

protected:
    void VisibleChanged() override { ShowTopChanged(); }
    void PickStateChanged() override {}
    void ShowTopChanged() override;

    mutable std::mutex m_stateMutex;
    std::vector<ISceneNode*> m_children;
};

class CCommonNodeImpl : public ICommonSceneNode, public IOsgSceneNode
{
public:
    explicit CCommonNodeImpl(ISceneGraph* scene);
    VMAP_ALWAYS_ON_TOP
    VMAP_NODE_ABILITY
    void AbilityChanged() override { ShowTopChanged(); }

protected:
    void VisibleChanged() override { ShowTopChanged(); }
    void PickStateChanged() override {}
    void ShowTopChanged() override;
};

#endif

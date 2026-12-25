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
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    bool AddSceneNode(ISceneNode* node) override;
    bool ContainsSceneNode(const ISceneNode* node) const override;
    bool RemoveSceneNode(ISceneNode* node) override;
    std::vector<ISceneNode*> Children() const;
    VMAP_ALWAYS_ON_TOP
    VMAP_NODE_ABILITY
    void AbilityChanged() override { ShowTopChanged(); }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override;
    void CullChanged() override {}
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;

    mutable std::mutex m_stateMutex;
    std::vector<ISceneNode*> m_children;
};

class CCommonNodeImpl : public ICommonSceneNode, public IOsgSceneNode
{
public:
    explicit CCommonNodeImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    VMAP_ALWAYS_ON_TOP
    VMAP_NODE_ABILITY
    void AbilityChanged() override { ShowTopChanged(); }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override;
    void CullChanged() override {}
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
};

#endif

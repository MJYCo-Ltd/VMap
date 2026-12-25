#ifndef VMAP_SCENEGROUPS_H
#define VMAP_SCENEGROUPS_H

#include "AlwaysOnTop.h"
#include "NodeAbilityStore.h"
#include "SceneGroupImpl.h"
#include <Plot/Common/ISceneAttitudeGroup.h>
#include <Plot/Common/ISceneCameraGroup.h>
#include <Plot/Common/ISceneFlashGroup.h>
#include <Plot/Common/ISceneLodGroup.h>
#include <Plot/Common/ISceneScaleGroup.h>
#include <Plot/Common/ISceneScreenGroup.h>
#include <Plot/Common/ISceneVisualGroup.h>

#define VMAP_GROUP_STUBS \
    VMAP_ALWAYS_ON_TOP \
    VMAP_NODE_ABILITY \
    void AbilityChanged() override { RequestGroupRender(); } \
    void BindVisualOverlay(vsg::StateGroup*) override {} \
    void UnbindVisualOverlay(vsg::StateGroup*) override {} \
    bool AddSceneNode(ISceneNode* node) override; \
    bool ContainsSceneNode(const ISceneNode* node) const override; \
    bool RemoveSceneNode(ISceneNode* node) override; \
    std::vector<ISceneNode*> Children() const; \
    void RequestGroupRender(); \
    mutable std::mutex m_groupMutex; \
    std::vector<ISceneNode*> m_groupChildren;

class CFlashGroupImpl : public ISceneFlashGroup, public IOsgSceneNode
{
public:
    explicit CFlashGroupImpl(ISceneGraph* scene);
    ISceneFlashGroup* AsSceneFlashGroup() override { return this; }
    VMAP_GROUP_STUBS
protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestGroupRender(); }
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;
    void FlashStatusChanged() override { RequestGroupRender(); }
    void FlashColorChanged() override { RequestGroupRender(); }
    void FlashFlashChanged() override { RequestGroupRender(); }
};

class CScaleGroupImpl : public ISceneScaleGroup, public IOsgSceneNode
{
public:
    explicit CScaleGroupImpl(ISceneGraph* scene);
    ISceneScaleGroup* AsSceneScaleGroup() override { return this; }
    VMAP_GROUP_STUBS
protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestGroupRender(); }
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;
    void ScalChanged() override { RequestGroupRender(); }
    void AutoScalChanged() override { RequestGroupRender(); }
    void MinScalChanged() override { RequestGroupRender(); }
    void MaxScalChanged() override { RequestGroupRender(); }
};

class CLodGroupImpl : public ISceneLodGroup, public IOsgSceneNode
{
public:
    explicit CLodGroupImpl(ISceneGraph* scene);
    ISceneLodGroup* AsSceneLodGroup() override { return this; }
    VMAP_GROUP_STUBS
protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestGroupRender(); }
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;
    void ChangeTypeChanged() override { RequestGroupRender(); }
    void LevelsChanged() override { RequestGroupRender(); }
};

class CCameraGroupImpl : public ISceneCameraGroup, public IOsgSceneNode
{
public:
    explicit CCameraGroupImpl(ISceneGraph* scene);
    ISceneCameraGroup* AsSceneCameraGroup() override { return this; }
    void SetRenderIndex(int nIndex)
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        JUDGE_EQUAL_CALL_FUNCTION(nIndex,m_nIndex,RenderIndexChanged)
    }
    int RenderIndex() const
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        return m_nIndex;
    }
    VMAP_GROUP_STUBS
protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestGroupRender(); }
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;
    void RenderIndexChanged() { RequestGroupRender(); }

private:
    int m_nIndex{};
};

class CAttitudeGroupImpl : public ISceneAttitudeGroup, public IOsgSceneNode
{
public:
    explicit CAttitudeGroupImpl(ISceneGraph* scene);
    ISceneAttitudeGroup* AsSceneAttitudeGroup() override { return this; }
    VMAP_GROUP_STUBS
protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestGroupRender(); }
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;
    void PosChanged() override { RequestGroupRender(); }
    void AttitudeChanged() override { RequestGroupRender(); }
    void AttitudeMatrixChanged() override { RequestGroupRender(); }
    void PivotPosChanged() override { RequestGroupRender(); }
};

class CScreenGroupImpl : public ISceneScreenGroup, public IOsgSceneNode
{
public:
    explicit CScreenGroupImpl(ISceneGraph* scene);
    ISceneScreenGroup* AsSceneScreenGroup() override { return this; }
    VMAP_GROUP_STUBS
protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestGroupRender(); }
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;
    void AvoidChanged() override { RequestGroupRender(); }
};

class CVisualGroupImpl : public ISceneVisualGroup, public IOsgSceneNode
{
public:
    explicit CVisualGroupImpl(ISceneGraph* scene);
    ISceneVisualGroup* AsSceneVisualGroup() override { return this; }
    VMAP_GROUP_STUBS
protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestGroupRender(); }
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;
    void ParameterChanged() override { RequestGroupRender(); }
};

#endif

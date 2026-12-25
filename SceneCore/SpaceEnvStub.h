#ifndef VMAP_SPACEENVSTUB_H
#define VMAP_SPACEENVSTUB_H

#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Plot/Map/SpaceEnv/ISpaceBackGround.h>
#include <Math/VecMat.h>
#include "AlwaysOnTop.h"
#include "NodeAbilityStore.h"
#include "SceneGroupImpl.h"

class CSpaceBackGroundStub : public ISpaceBackGround
{
public:
    explicit CSpaceBackGroundStub(ISceneGraph* scene);
    void SetMaxVisibleMagnitude(int) override {}
    void SetMilkywayVisible(bool) override {}
    void SetStarNamesVisible(bool) override {}
    void SetBoundariesVisible(bool) override {}
    void SetConstellationLinesVisible(bool) override {}
    void SetConstellationNamesVisible(bool) override {}
    void UpdateMatrix(const Math::CMatrix&) override {}
    void UpdatePos(const std::vector<Math::CVector>&) override {}
protected:
    void VisibleChanged() override {}
};

class CSpaceEnvStub : public ISpaceEnv
{
public:
    explicit CSpaceEnvStub(ISceneGraph* scene);
    ISpaceBackGround* GetSpaceBackGround() override;
    const Math::CVector& GetSunPos() override;
    bool AddSceneNode(ISceneNode* node) override;
    bool RemoveSceneNode(ISceneNode* node) override;
    VMAP_ALWAYS_ON_TOP
    VMAP_NODE_ABILITY
    void AbilityChanged() override {}

protected:
    void VisibleChanged() override {}
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}

private:
    CSpaceBackGroundStub m_background;
    Math::CVector m_sun;
};

#endif

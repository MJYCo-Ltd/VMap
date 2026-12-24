#ifndef VMAP_SPACEENVSTUB_H
#define VMAP_SPACEENVSTUB_H

#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Plot/Map/SpaceEnv/ISpaceBackGround.h>
#include <Math/VecMat.h>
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
    void AlwasOnTop(bool) override {}
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE) override { return nullptr; }
    bool RemoveAbility(ABILITY_TYPE) override { return false; }
    void AbilityChanged() override {}
    void MergeStateSet(unsigned) override {}
    void RemoveStateSet(unsigned) override {}
    unsigned StateSet() override { return 0; }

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

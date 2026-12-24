#ifndef VMAP_SPACEENV_H
#define VMAP_SPACEENV_H

#include "PlotNodes.h"
#include "SceneGroupImpl.h"
#include <Plot/Map/SpaceEnv/ISpaceBackGround.h>
#include <Plot/Map/SpaceEnv/ISpaceEnv.h>
#include <Math/VecMat.h>
#include <cstdint>
#include <mutex>
#include <vector>

class CSpaceBackGroundImpl : public ISpaceBackGround, public CPlotNodeBase
{
public:
    explicit CSpaceBackGroundImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    void SetMaxVisibleMagnitude(int nMax) override;
    void SetMilkywayVisible(bool bShow) override;
    void SetStarNamesVisible(bool bShow) override;
    void SetBoundariesVisible(bool bShow) override;
    void SetConstellationLinesVisible(bool bShow) override;
    void SetConstellationNamesVisible(bool bShow) override;
    void UpdateMatrix(const Math::CMatrix& matrix) override;
    void UpdatePos(const std::vector<Math::CVector>& positions) override;
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}

    int MaxVisibleMagnitude() const;
    bool MilkywayVisible() const;
    bool StarNamesVisible() const;
    bool BoundariesVisible() const;
    bool ConstellationLinesVisible() const;
    bool ConstellationNamesVisible() const;
    Math::CMatrix BackgroundMatrix() const;
    std::vector<Math::CVector> PlanetPositions() const;

protected:
    void VisibleChanged() override { Touch(); }

private:
    int m_maxMagnitude{6};
    bool m_milkyway{true};
    bool m_starNames{false};
    bool m_boundaries{false};
    bool m_constellationLines{true};
    bool m_constellationNames{false};
    Math::CMatrix m_matrix;
    std::vector<Math::CVector> m_planetPos;
};

class CSpaceEnvImpl : public ISpaceEnv, public IOsgSceneNode
{
public:
    explicit CSpaceEnvImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    ISceneGroup* AsSceneGroup() override { return this; }
    ISpaceBackGround* GetSpaceBackGround() override;
    const Math::CVector& GetSunPos() override;
    bool AddSceneNode(ISceneNode* node) override;
    bool ContainsSceneNode(const ISceneNode* node) const override;
    bool RemoveSceneNode(ISceneNode* node) override;
    std::vector<ISceneNode*> Children() const;
    void AlwasOnTop(bool) override {}
    INodeAbility* GetOrCreateAbility(ABILITY_TYPE) override { return nullptr; }
    bool RemoveAbility(ABILITY_TYPE) override { return false; }
    void AbilityChanged() override {}
    void MergeStateSet(unsigned) override {}
    void RemoveStateSet(unsigned) override {}
    unsigned StateSet() override { return 0; }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
    void EnsureBackground();
    CSpaceBackGroundImpl* BackgroundImpl() const;

protected:
    void VisibleChanged() override;
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;

private:
    void RequestRender();
    void RefreshSun();

    CSpaceBackGroundImpl* m_background{};
    Math::CVector m_sun;
    double m_sunMjd{-1.0};
    mutable std::mutex m_stateMutex;
    std::vector<ISceneNode*> m_children;
};

#endif

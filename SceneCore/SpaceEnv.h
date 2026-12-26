#ifndef VMAP_SPACEENV_H
#define VMAP_SPACEENV_H

#include "PlotNodes.h"
#include "NodeAbilityStore.h"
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
    ISceneGroup* AsSceneGroup() override { return this; }
    ISpaceBackGround* GetSpaceBackGround() override;
    const Math::CVector& GetSunPos() override;
    bool AddSceneNode(ISceneNode* node) override;
    bool ContainsSceneNode(const ISceneNode* node) const override;
    bool RemoveSceneNode(ISceneNode* node) override;
    std::vector<ISceneNode*> Children() const;
    VMAP_ALWAYS_ON_TOP
    VMAP_NODE_ABILITY
    void AbilityChanged() override { RequestRender(); }
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
    void EnsureBackground();
    CSpaceBackGroundImpl* BackgroundImpl() const;
    void UpdateSky(double mjd);
    struct SkySnapshot
    {
        Math::CVector sun;
        double mjd{-1.0};
        std::vector<Math::CVector> planets;
        // Current simulation instant; mjd above remains the throttled ephemeris epoch.
        double simulationMjd{-1.0};
        bool realtime{false};
    };
    SkySnapshot SnapshotSky();

protected:
    void VisibleChanged() override;
    void PickStateChanged() override {}
    void ShowTopChanged() override { RequestRender(); }
    void AddNode(vsg::Group*, vsg::Node*) override {}
    void DelNode(vsg::Group*, vsg::Node*) override {}
    void InitNode() override;

private:
    void RequestRender();
    double RefreshSun();
    void UpdateSkyAtTime(double mjd);
    bool EnsureJpl();

    CSpaceBackGroundImpl* m_background{};
    Math::CVector m_sun;
    double m_sunMjd{-1.0};
    double m_requestedSkyMjd{-1.0};
    std::mutex m_skyMutex;
    bool m_jplTried{false};
    bool m_jplReady{false};
    mutable std::mutex m_stateMutex;
    std::vector<ISceneNode*> m_children;
};

#endif

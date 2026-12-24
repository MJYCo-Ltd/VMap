#ifndef VMAP_SATELLITENODES_H
#define VMAP_SATELLITENODES_H

#include "PlotNodes.h"
#include <Plot/SatelliteShow/IOribit.h>
#include <Plot/SatelliteShow/ISatellite.h>
#include <Plot/SceneShape/ISensor.h>
#include <map>
#include <vector>

struct SatelliteEcefPoint
{
    double x{0.0};
    double y{0.0};
    double z{0.0};
};

class CSatelliteImpl : public ISatellite, public CPlotNodeBase
{
public:
    explicit CSatelliteImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    ISceneGroup* AsSceneGroup() override { return this; }
    void SetJ2000Oribit(const std::vector<double>& times, const std::vector<Math::CVector>& samples) override;
    void SetECFOribit(const std::vector<Math::CVector>& samples) override;
    const Math::CVector& GetSatelliteWgs84PV() const override;
    void SetScale(double dScale) override;
    void SetCorrectAttitude(const SceneAttitude& rAttitude) override;
    void SetAttitude(const SceneAttitude& rAttitude) override;
    const SceneAttitude& GetAttitude() const override;
    void SetSensorAttitude(int id, const SceneAttitude& rAttitude) override;
    const SceneAttitude& GetSensorAttitude(int id) const override;
    void UpdateJ2000OribitShow(double beginTime, double duration) override;
    void AddSensor(int id, ISensor* sensor) override;
    void SetFont(int fontSize, SceneColor fontFillColor, SceneColor fontOutColor) override;
    void SetPicPath(const std::string& sPicPath) override;
    void SetLodDis(double dis) override;
    void Clear2DNodes() override;
    void SetOribitWidth(int width) override;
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

    std::string Name() const;
    std::string ModelPath() const;
    std::string PicPath() const;
    SceneColor OrbitColor() const;
    std::vector<SatelliteEcefPoint> OrbitPoints() const;
    SatelliteEcefPoint CurrentPosition() const;
    bool HasPosition() const;
    double Scale() const;
    int OrbitWidth() const;
    int FontSize() const;
    SceneColor FontFillColor() const;
    SceneColor FontOutColor() const;

protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void LightChanged() override {}
    void ShowTopChanged() override {}
    void CullChanged() override {}
    void ModelChanged() override { Touch(); }
    void NameChanged() override { Touch(); }
    void NowTimeChanged() override;
    void OribitColorChanged() override { Touch(); }

private:
    void RebuildEcfOrbit();
    void RefreshCurrent();

    std::vector<double> m_times;
    std::vector<Math::CVector> m_j2000;
    std::vector<Math::CVector> m_ecfSamples;
    std::vector<SatelliteEcefPoint> m_orbitPoints;
    Math::CVector m_ecfPv;
    SceneAttitude m_correctAttitude;
    SceneAttitude m_attitude;
    std::map<int, ISensor*> m_sensors;
    std::map<int, SceneAttitude> m_sensorAttitude;
    std::string m_picPath;
    double m_scale{1.0};
    double m_lodDis{1.0e6};
    double m_showBegin{0.0};
    double m_showDuration{0.0};
    int m_orbitWidth{3};
    int m_fontSize{16};
    SceneColor m_fontFill{1.0f, 1.0f, 1.0f, 1.0f};
    SceneColor m_fontOut{0.0f, 0.0f, 0.0f, 1.0f};
    bool m_hasPosition{false};
    mutable std::mutex m_stateMutex;
    std::vector<ISceneNode*> m_children;
};

class COribitImpl : public IOribit, public CPlotNodeBase
{
public:
    explicit COribitImpl(ISceneGraph* scene);
    IOsgSceneNode* AsOsgSceneNode() override { return this; }
    void SetOribitColor(const SceneColor& color) override;
    void SetJ2000Oribit(const std::vector<Math::CVector>& samples) override;
    void SetGeoOribit(const std::vector<Math::CVector>& samples) override;
    void BindVisualOverlay(vsg::StateGroup*) override {}
    void UnbindVisualOverlay(vsg::StateGroup*) override {}
    SceneColor OrbitColor() const;
    std::vector<SatelliteEcefPoint> OrbitPoints() const;

protected:
    void VisibleChanged() override { Touch(); }

private:
    SceneColor m_color{0.1f, 1.0f, 0.2f, 1.0f};
    std::vector<SatelliteEcefPoint> m_points;
};

#endif

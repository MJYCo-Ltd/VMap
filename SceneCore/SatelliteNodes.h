#ifndef VMAP_SATELLITENODES_H
#define VMAP_SATELLITENODES_H

#include "PlotNodes.h"
#include "NodeAbilityStore.h"
#include <Plot/SatelliteShow/IOribit.h>
#include <Plot/SatelliteShow/ISatellite.h>
#include <Plot/SceneShape/ISensor.h>
#include <map>
#include <memory>
#include <unordered_map>
#include <vector>

struct SatelliteEcefPoint
{
    double x{0.0};
    double y{0.0};
    double z{0.0};
};

struct SatelliteSnapshot
{
    std::uint64_t revision{};
    std::string name, modelPath, picPath;
    SceneColor orbitColor, fontFill, fontOut;
    std::shared_ptr<const std::vector<SatelliteEcefPoint>> orbitPoints;
    SatelliteEcefPoint position;
    bool hasPosition{};
    double scale{};
    int orbitWidth{}, fontSize{};
};

class CSatelliteImpl : public ISatellite, public CPlotNodeBase
{
public:
    explicit CSatelliteImpl(ISceneGraph* scene);
    ISceneGroup* AsSceneGroup() override { return this; }
    void SetJ2000Oribit(const std::vector<double>& times, const std::vector<Math::CVector>& samples) override;
    void SetECFOribit(const std::vector<Math::CVector>& samples) override;
    Math::CVector GetSatelliteWgs84PV() const override;
    void SetScale(double dScale) override;
    void SetCorrectAttitude(const SceneAttitude& rAttitude) override;
    void SetAttitude(const SceneAttitude& rAttitude) override;
    SceneAttitude GetAttitude() const override;
    void SetSensorAttitude(int id, const SceneAttitude& rAttitude) override;
    SceneAttitude GetSensorAttitude(int id) const override;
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
    VMAP_ALWAYS_ON_TOP
    VMAP_NODE_ABILITY
    void AbilityChanged() override { Touch(); }

    SatelliteSnapshot Snapshot() const
    {
        std::lock_guard<std::mutex> property(m_propertyMutex);
        std::lock_guard<std::mutex> version(m_plotMutex);
        SatelliteEcefPoint position;
        if(m_ecfPv.Size() >= 3) position = {m_ecfPv(0), m_ecfPv(1), m_ecfPv(2)};
        return {m_revision, m_sName, m_sModelPath, m_picPath, m_sColor,
                m_fontFill, m_fontOut, m_orbitSnapshot, position,
                m_hasPosition, m_scale, m_orbitWidth, m_fontSize};
    }

protected:
    void VisibleChanged() override { Touch(); }
    void PickStateChanged() override {}
    void ShowTopChanged() override { Touch(); }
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
    std::shared_ptr<const std::vector<SatelliteEcefPoint>> m_orbitSnapshot{std::make_shared<const std::vector<SatelliteEcefPoint>>()};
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

// Owned by one renderer and cleared at its frame boundary. Large orbit buffers
// stay immutable and shared; scalar and string attributes are copied once.
class SatelliteFrameSnapshots
{
public:
    const SatelliteSnapshot& State(const CSatelliteImpl* node)
    {
        auto it = m_states.find(node);
        if(it == m_states.end()) it = m_states.emplace(node, node->Snapshot()).first;
        return it->second;
    }
    void clear() { m_states.clear(); }
private:
    std::unordered_map<const CSatelliteImpl*, SatelliteSnapshot> m_states;
};

class COribitImpl : public IOribit, public CPlotNodeBase
{
public:
    explicit COribitImpl(ISceneGraph* scene);
    void SetOribitColor(const SceneColor& color) override;
    void SetJ2000Oribit(const std::vector<Math::CVector>& samples) override;
    void SetGeoOribit(const std::vector<Math::CVector>& samples) override;
    SceneColor OrbitColor() const;
    std::vector<SatelliteEcefPoint> OrbitPoints() const;

protected:
    void VisibleChanged() override { Touch(); }

private:
    SceneColor m_color{0.1f, 1.0f, 0.2f, 1.0f};
    std::vector<SatelliteEcefPoint> m_points;
};

#endif

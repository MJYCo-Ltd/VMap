#include "SceneChildren.h"
#include "SatelliteNodes.h"
#include "GeoMath.h"
#include <Satellite/CoorSys.h>
#include <algorithm>
#include <cmath>

namespace
{
Math::CVector EmptyPv()
{
    return Math::CVector(0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
}

Math::CVector InterpolateSamples(const std::vector<double>& times, const std::vector<Math::CVector>& samples, double mjd)
{
    if(samples.empty())
    {
        return {};
    }
    if(times.size() != samples.size() || times.size() == 1)
    {
        return samples.front();
    }
    if(mjd <= times.front())
    {
        return samples.front();
    }
    if(mjd >= times.back())
    {
        return samples.back();
    }
    size_t index = 0;
    while(index + 1 < times.size() && times[index + 1] < mjd)
    {
        ++index;
    }
    const double span = times[index + 1] - times[index];
    const double t = span > 1.0e-12 ? (mjd - times[index]) / span : 0.0;
    const auto& a = samples[index];
    const auto& b = samples[index + 1];
    const unsigned int dim = std::max(a.Size(), b.Size());
    Math::CVector result(dim);
    for(unsigned int i = 0; i < dim; ++i)
    {
        const double va = i < a.Size() ? a(static_cast<int>(i)) : 0.0;
        const double vb = i < b.Size() ? b(static_cast<int>(i)) : 0.0;
        result(static_cast<int>(i)) = va + (vb - va) * t;
    }
    return result;
}

Math::CVector ToEcf(double mjd, const Math::CVector& inertial, bool teme)
{
    Math::CVector ecef;
    const bool ok = teme
        ? Aerospace::CCoorSys::TEME2ECF(mjd, inertial, ecef)
        : Aerospace::CCoorSys::J20002ECF(mjd, inertial, ecef);
    if(ok && ecef.Size() >= 3)
    {
        return ecef;
    }
    return inertial;
}

SatelliteEcefPoint ToPoint(const Math::CVector& value)
{
    SatelliteEcefPoint point;
    if(value.Size() >= 3)
    {
        point.x = value(0);
        point.y = value(1);
        point.z = value(2);
    }
    return point;
}

bool InShowWindow(double time, double start, double begin, double duration)
{
    if(duration <= 0.0)
    {
        return true;
    }
    const double from = start + begin / 86400.0;
    const double to = from + duration / 86400.0;
    return time + 1.0e-12 >= from && time - 1.0e-12 <= to;
}
}

CSatelliteImpl::CSatelliteImpl(ISceneGraph* scene):
    ISatellite(scene),
    CPlotNodeBase(scene),
    m_ecfPv(EmptyPv())
{
    m_sColor = SceneColor(0.1f, 1.0f, 0.2f, 1.0f);
}

void CSatelliteImpl::SetJ2000Oribit(const std::vector<double>& times, const std::vector<Math::CVector>& samples)
{
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        m_times = times;
        m_j2000 = samples;
        m_ecfSamples.clear();
        RebuildEcfOrbit();
        RefreshCurrent();
        Touch();
    }
}

void CSatelliteImpl::SetECFOribit(const std::vector<Math::CVector>& samples)
{
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        m_ecfSamples = samples;
        m_j2000.clear();
        if(m_times.size() != samples.size())
        {
            m_times.clear();
            m_times.reserve(samples.size());
            for(size_t i = 0; i < samples.size(); ++i)
            {
                m_times.push_back(static_cast<double>(i));
            }
        }
        RebuildEcfOrbit();
        RefreshCurrent();
        Touch();
    }
}

Math::CVector CSatelliteImpl::GetSatelliteWgs84PV() const
{
    std::lock_guard<std::mutex> lock(m_propertyMutex);
    return m_ecfPv;
}

void CSatelliteImpl::SetScale(double dScale)
{
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        if(m_scale == dScale)
        {
            return;
        }
        m_scale = dScale;
        Touch();
    }
}

void CSatelliteImpl::SetCorrectAttitude(const SceneAttitude& rAttitude)
{
    std::lock_guard<std::mutex> lock(m_propertyMutex);
    m_correctAttitude = rAttitude;
    Touch();
}

void CSatelliteImpl::SetAttitude(const SceneAttitude& rAttitude)
{
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        m_attitude = rAttitude;
        Touch();
    }
}

SceneAttitude CSatelliteImpl::GetAttitude() const
{
    std::lock_guard<std::mutex> lock(m_propertyMutex);
    return m_attitude;
}

void CSatelliteImpl::SetSensorAttitude(int id, const SceneAttitude& rAttitude)
{
    std::lock_guard<std::mutex> lock(m_propertyMutex);
    m_sensorAttitude[id] = rAttitude;
    Touch();
}

SceneAttitude CSatelliteImpl::GetSensorAttitude(int id) const
{
    static const SceneAttitude kEmpty;
    std::lock_guard<std::mutex> lock(m_propertyMutex);
    auto it = m_sensorAttitude.find(id);
    return it == m_sensorAttitude.end() ? kEmpty : it->second;
}

void CSatelliteImpl::UpdateJ2000OribitShow(double beginTime, double duration)
{
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        m_showBegin = beginTime;
        m_showDuration = duration;
        RebuildEcfOrbit();
        Touch();
    }
}

void CSatelliteImpl::AddSensor(int id, ISensor* sensor)
{
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        if(!SceneTree::CanAttach(this, sensor)) return;
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(SceneTree::InsertLocked(m_children, sensor))
            QtSceneGraph::StructureChanged(GetBoundSceneGraph());
        m_sensors[id] = sensor;
        Touch();
    }
}

void CSatelliteImpl::SetFont(int fontSize, SceneColor fontFillColor, SceneColor fontOutColor)
{
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        m_fontSize = fontSize;
        m_fontFill = fontFillColor;
        m_fontOut = fontOutColor;
        Touch();
    }
}

void CSatelliteImpl::SetPicPath(const std::string& sPicPath)
{
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        m_picPath = sPicPath;
        Touch();
    }
}

void CSatelliteImpl::SetLodDis(double dis)
{
    std::lock_guard<std::mutex> lock(m_propertyMutex);
    m_lodDis = dis;
    Touch();
}

void CSatelliteImpl::Clear2DNodes()
{
}

void CSatelliteImpl::SetOribitWidth(int width)
{
    {
        std::lock_guard<std::mutex> lock(m_propertyMutex);
        m_orbitWidth = std::max(1, width);
        Touch();
    }
}

bool CSatelliteImpl::AddSceneNode(ISceneNode* node)
{
    if(!SceneTree::Add(this, m_stateMutex, m_children, node)) return false;
    Touch();
    return true;
}

bool CSatelliteImpl::ContainsSceneNode(const ISceneNode* node) const
{
    return SceneTree::Contains(this, m_stateMutex, m_children, node);
}

bool CSatelliteImpl::RemoveSceneNode(ISceneNode* node)
{
    {
        std::lock_guard<std::mutex> edges(SceneTree::edgeMutex);
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(!SceneTree::EraseLocked(m_children, node)) return false;
        QtSceneGraph::StructureChanged(GetBoundSceneGraph());
        for(auto it = m_sensors.begin(); it != m_sensors.end();)
            if(it->second == node) it = m_sensors.erase(it);
            else ++it;
        Touch();
    }
    return true;
}

std::vector<ISceneNode*> CSatelliteImpl::Children() const
{
    return SceneTree::Copy(m_stateMutex, m_children);
}


void CSatelliteImpl::NowTimeChanged()
{
    // ISatellite::UpdateData owns the property lock through the revision update.
    RefreshCurrent();
    Touch();
}

void CSatelliteImpl::RebuildEcfOrbit()
{
    std::vector<SatelliteEcefPoint> points;
    m_orbitSnapshot = std::make_shared<const std::vector<SatelliteEcefPoint>>();
    const bool useEcf = !m_ecfSamples.empty();
    const auto& samples = useEcf ? m_ecfSamples : m_j2000;
    if(samples.empty())
    {
        return;
    }
    const double start = m_times.empty() ? 0.0 : m_times.front();
    points.reserve(samples.size());
    for(size_t i = 0; i < samples.size(); ++i)
    {
        const double time = i < m_times.size() ? m_times[i] : static_cast<double>(i);
        if(!InShowWindow(time, start, m_showBegin, m_showDuration))
        {
            continue;
        }
        const Math::CVector ecef = useEcf ? samples[i] : ToEcf(time, samples[i], false);
        if(ecef.Size() >= 3)
        {
            points.push_back(ToPoint(ecef));
        }
    }
    m_orbitSnapshot = std::make_shared<const std::vector<SatelliteEcefPoint>>(std::move(points));
}

void CSatelliteImpl::RefreshCurrent()
{
    m_hasPosition = false;
    m_ecfPv = EmptyPv();
    const bool useEcf = !m_ecfSamples.empty();
    const auto& samples = useEcf ? m_ecfSamples : m_j2000;
    if(samples.empty())
    {
        return;
    }
    Math::CVector sample = InterpolateSamples(m_times, samples, m_dNowMJD);
    if(sample.Size() < 3)
    {
        return;
    }
    Math::CVector ecef = useEcf ? sample : ToEcf(m_dNowMJD > 0.0 ? m_dNowMJD : (m_times.empty() ? 0.0 : m_times.front()), sample, false);
    if(ecef.Size() < 3)
    {
        return;
    }
    m_ecfPv = ecef.Size() >= 6 ? ecef : Math::CVector(ecef(0), ecef(1), ecef(2), 0.0, 0.0, 0.0);
    m_hasPosition = true;
}

COribitImpl::COribitImpl(ISceneGraph* scene):
    IOribit(scene),
    CPlotNodeBase(scene)
{
}

void COribitImpl::SetOribitColor(const SceneColor& color)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_color = color;
    }
    Touch();
}

void COribitImpl::SetJ2000Oribit(const std::vector<Math::CVector>& samples)
{
    std::vector<SatelliteEcefPoint> points;
    points.reserve(samples.size());
    for(const auto& sample : samples)
    {
        const Math::CVector ecef = ToEcf(0.0, sample, false);
        if(ecef.Size() >= 3)
        {
            points.push_back(ToPoint(ecef));
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points = std::move(points);
    }
    Touch();
}

void COribitImpl::SetGeoOribit(const std::vector<Math::CVector>& samples)
{
    std::vector<SatelliteEcefPoint> points;
    points.reserve(samples.size());
    for(const auto& sample : samples)
    {
        if(sample.Size() < 2)
        {
            continue;
        }
        const double height = sample.Size() >= 3 ? sample(2) : 0.0;
        const auto ecef = GeoMath::GeodeticToEcef(sample(0), sample(1), height);
        points.push_back({ecef.x, ecef.y, ecef.z});
    }
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_points = std::move(points);
    }
    Touch();
}

SceneColor COribitImpl::OrbitColor() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_color;
}

std::vector<SatelliteEcefPoint> COribitImpl::OrbitPoints() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_points;
}

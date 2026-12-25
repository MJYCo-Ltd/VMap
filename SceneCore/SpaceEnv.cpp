#include "SpaceEnv.h"
#include "QtSceneGraph.h"
#include <Inner/IOsgSceneNode.h>
#include <ISceneCore.h>
#include <Plot/IPlot.h>
#include <Satellite/CoorSys.h>
#include <Satellite/JPLEphemeris.h>
#include <Satellite/TimeSys.h>
#include <SceneGraph/ISceneGraph.h>
#include <QDateTime>
#include <algorithm>
#include <cmath>

namespace
{
double CurrentMjd()
{
    const qint64 msecs = QDateTime::currentDateTimeUtc().toMSecsSinceEpoch();
    return 40587.0 + static_cast<double>(msecs) / 86400000.0;
}

Math::CVector ApproximateSunJ2000(double mjd)
{
    const double n = mjd - 51544.5;
    const double meanLong = (280.460 + 0.9856474 * n) * 0.017453292519943295;
    const double meanAnom = (357.528 + 0.9856003 * n) * 0.017453292519943295;
    const double lambda = meanLong + (1.915 * std::sin(meanAnom) + 0.020 * std::sin(2.0 * meanAnom)) * 0.017453292519943295;
    const double eps = 23.439 * 0.017453292519943295;
    const double dist = 1.495978707e11;
    return Math::CVector(dist * std::cos(lambda),
                         dist * std::cos(eps) * std::sin(lambda),
                         dist * std::sin(eps) * std::sin(lambda));
}
}

CSpaceBackGroundImpl::CSpaceBackGroundImpl(ISceneGraph* scene):
    ISpaceBackGround(scene),
    CPlotNodeBase(scene),
    m_matrix(Math::CMatrix::IDENTITY_MAT)
{
    Init();
}

void CSpaceBackGroundImpl::SetMaxVisibleMagnitude(int nMax)
{
    nMax = std::clamp(nMax, 0, 20);
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_maxMagnitude == nMax)
        {
            return;
        }
        m_maxMagnitude = nMax;
    }
    Touch();
}

void CSpaceBackGroundImpl::SetMilkywayVisible(bool bShow)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_milkyway == bShow)
        {
            return;
        }
        m_milkyway = bShow;
    }
    Touch();
}

void CSpaceBackGroundImpl::SetStarNamesVisible(bool bShow)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_starNames == bShow)
        {
            return;
        }
        m_starNames = bShow;
    }
    Touch();
}

void CSpaceBackGroundImpl::SetBoundariesVisible(bool bShow)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_boundaries == bShow)
        {
            return;
        }
        m_boundaries = bShow;
    }
    Touch();
}

void CSpaceBackGroundImpl::SetConstellationLinesVisible(bool bShow)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_constellationLines == bShow)
        {
            return;
        }
        m_constellationLines = bShow;
    }
    Touch();
}

void CSpaceBackGroundImpl::SetConstellationNamesVisible(bool bShow)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        if(m_constellationNames == bShow)
        {
            return;
        }
        m_constellationNames = bShow;
    }
    Touch();
}

void CSpaceBackGroundImpl::UpdateMatrix(const Math::CMatrix& matrix)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_matrix = matrix;
    }
    Touch();
}

void CSpaceBackGroundImpl::UpdatePos(const std::vector<Math::CVector>& positions)
{
    {
        std::lock_guard<std::mutex> lock(m_plotMutex);
        m_planetPos = positions;
    }
    Touch();
}

int CSpaceBackGroundImpl::MaxVisibleMagnitude() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_maxMagnitude;
}

bool CSpaceBackGroundImpl::MilkywayVisible() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_milkyway;
}

bool CSpaceBackGroundImpl::StarNamesVisible() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_starNames;
}

bool CSpaceBackGroundImpl::BoundariesVisible() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_boundaries;
}

bool CSpaceBackGroundImpl::ConstellationLinesVisible() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_constellationLines;
}

bool CSpaceBackGroundImpl::ConstellationNamesVisible() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_constellationNames;
}

Math::CMatrix CSpaceBackGroundImpl::BackgroundMatrix() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_matrix;
}

std::vector<Math::CVector> CSpaceBackGroundImpl::PlanetPositions() const
{
    std::lock_guard<std::mutex> lock(m_plotMutex);
    return m_planetPos;
}

CSpaceEnvImpl::CSpaceEnvImpl(ISceneGraph* scene):
    ISpaceEnv(scene),
    m_sun(1.0, 0.0, 0.0)
{
    Init();
}

void CSpaceEnvImpl::InitNode()
{
    m_pProgramNode = vsg::Group::create();
    m_pRootNode = m_pProgramNode;
    EnsureJpl();
}

bool CSpaceEnvImpl::EnsureJpl()
{
    if(m_jplTried)
    {
        return m_jplReady;
    }
    m_jplTried = true;
    auto* ephemeris = Aerospace::CJPLEphemeris::GetInstance();
    if(!ephemeris)
    {
        return false;
    }
    if(!ephemeris->IsInit())
    {
        const std::string path = GetDataPath() + "STKData/ephem";
        m_jplReady = ephemeris->Init(path);
    }
    else
    {
        m_jplReady = true;
    }
    return m_jplReady;
}

void CSpaceEnvImpl::UpdateSky(double mjd)
{
    std::lock_guard<std::mutex> lock(m_skyMutex);
    m_requestedSkyMjd = mjd;
    UpdateSkyAtTime(mjd > 1.0 ? mjd : CurrentMjd());
}

void CSpaceEnvImpl::UpdateSkyAtTime(double useMjd)
{
    EnsureBackground();
    EnsureJpl();
    Aerospace::CTimeSys timeSys(useMjd);
    const double mjdTt = timeSys.GetTT();
    std::vector<Math::CVector> positions(11);
    Math::CVector sunJ2000 = ApproximateSunJ2000(useMjd);
    auto* ephemeris = Aerospace::CJPLEphemeris::GetInstance();
    if(m_jplReady && ephemeris)
    {
        sunJ2000 = ephemeris->GetPos(mjdTt, Aerospace::Sun, Aerospace::Earth);
        for(int index = Aerospace::Mercury; index < Aerospace::Sun; ++index)
        {
            if(index == Aerospace::Earth)
            {
                continue;
            }
            positions[static_cast<std::size_t>(index - 1)] =
                ephemeris->GetPos(mjdTt, static_cast<Aerospace::PLANET_TYPE>(index), Aerospace::Earth);
        }
    }
    positions[10] = sunJ2000;
    if(m_background)
    {
        m_background->UpdatePos(positions);
    }

    Math::CVector ecef;
    if(Aerospace::CCoorSys::J20002ECF(useMjd, sunJ2000, ecef) && ecef.Size() >= 3)
    {
        m_sun = ecef;
    }
    else
    {
        m_sun = sunJ2000;
    }
    m_sunMjd = useMjd;
}

void CSpaceEnvImpl::RequestRender()
{
    QtSceneGraph::RequestRender(m_pSceneGraph);
}

void CSpaceEnvImpl::VisibleChanged()
{
    RequestRender();
}

void CSpaceEnvImpl::EnsureBackground()
{
    if(m_background || !m_pSceneGraph || !m_pSceneGraph->GetPlot())
    {
        return;
    }
    auto* node = m_pSceneGraph->GetPlot()->CreateSceneNode("ISpaceBackGround");
    m_background = dynamic_cast<CSpaceBackGroundImpl*>(node);
    if(m_background)
    {
        AddSceneNode(m_background);
    }
}

ISpaceBackGround* CSpaceEnvImpl::GetSpaceBackGround()
{
    EnsureBackground();
    return m_background;
}

CSpaceBackGroundImpl* CSpaceEnvImpl::BackgroundImpl() const
{
    return m_background;
}

double CSpaceEnvImpl::RefreshSun()
{
    const double mjd = m_requestedSkyMjd > 1.0 ? m_requestedSkyMjd : CurrentMjd();
    // Explicit dates update immediately through UpdateSky; live time needs only 1 Hz.
    if(std::abs(mjd - m_sunMjd) < 1.0 / 86400.0)
    {
        return mjd;
    }
    UpdateSkyAtTime(mjd);
    return mjd;
}

const Math::CVector& CSpaceEnvImpl::GetSunPos()
{
    std::lock_guard<std::mutex> lock(m_skyMutex);
    RefreshSun();
    return m_sun;
}

CSpaceEnvImpl::SkySnapshot CSpaceEnvImpl::SnapshotSky()
{
    std::lock_guard<std::mutex> lock(m_skyMutex);
    const double instant = RefreshSun();
    // Rendering consumes one coherent copy, never the mutable legacy reference.
    return {m_sun, m_sunMjd, m_background ? m_background->PlanetPositions() : std::vector<Math::CVector>(), instant};
}

bool CSpaceEnvImpl::AddSceneNode(ISceneNode* node)
{
    if(node == nullptr || ContainsSceneNode(node))
    {
        return false;
    }
    if(auto* osg = dynamic_cast<IOsgSceneNode*>(node))
    {
        osg->Init();
    }
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_children.push_back(node);
    }
    RequestRender();
    return true;
}

bool CSpaceEnvImpl::ContainsSceneNode(const ISceneNode* node) const
{
    if(node == this)
    {
        return true;
    }
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return std::find(m_children.begin(), m_children.end(), node) != m_children.end();
}

bool CSpaceEnvImpl::RemoveSceneNode(ISceneNode* node)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        auto it = std::find(m_children.begin(), m_children.end(), node);
        if(it == m_children.end())
        {
            return false;
        }
        m_children.erase(it);
    }
    RequestRender();
    return true;
}

std::vector<ISceneNode*> CSpaceEnvImpl::Children() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_children;
}

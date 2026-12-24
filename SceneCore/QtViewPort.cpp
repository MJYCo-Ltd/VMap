#include "QtViewPort.h"
#include "QtSceneGraph.h"
#include "QtRender.h"
#include "HudNodes.h"

QtViewPort::QtViewPort(QtSceneGraph* scene):
    m_scene(scene)
{
    m_state.viewPoint.stPos = ScenePos{};
    m_state.viewPoint.stPos.dX = 118.8;
    m_state.viewPoint.stPos.dY = 32.1;
    m_state.viewPoint.stPos.dZ = 0.0;
    m_state.viewPoint.fDistance = 12000000.f;
    m_state.viewPoint.fElev = 90.f;
    m_state.homeRevision = 1;
}

QtViewPort::~QtViewPort()
{
    delete m_hud;
    m_hud = nullptr;
}

IViewHud* QtViewPort::GetHud()
{
    if(!m_hud)
    {
        m_hud = new CViewHud(m_scene);
    }
    return m_hud;
}

bool QtViewPort::HandleHudClick(int x, int y)
{
    if(!m_hud)
    {
        return false;
    }
    const auto view = Snapshot();
    return m_hud->HandleClick(x, y, view.width, view.height);
}

void QtViewPort::RequestRender()
{
    if(m_scene && m_scene->render())
    {
        m_scene->render()->RequestRender();
    }
}

void QtViewPort::SetViewPoint(const SceneViewPoint& point, unsigned int)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.viewPoint = point;
        ++m_state.homeRevision;
    }
    RequestRender();
}

SceneViewPoint QtViewPort::GetViewPoint()
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_state.viewPoint;
}

void QtViewPort::SetTrackViewPoint(const SceneViewPoint& point)
{
    SetViewPoint(point, 0);
}

void QtViewPort::HomeViewPoint()
{
    RequestHome();
}

void QtViewPort::RequestHome()
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        ++m_state.homeRevision;
    }
    RequestRender();
}

void QtViewPort::SetSurfaceSize(int width, int height)
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.width = width > 0 ? width : 1;
        m_state.height = height > 0 ? height : 1;
    }
    RequestRender();
}

ViewBusinessState QtViewPort::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_state;
}

bool QtViewPort::SubMessage(IViewPortMessageObserver* observer)
{
    return m_observers.Add(observer, false);
}

bool QtViewPort::UnSubMessage(IViewPortMessageObserver* observer)
{
    return m_observers.Remove(observer);
}

vsg::Viewer* QtViewPort::GetOsgView()
{
    return m_scene && m_scene->render() ? m_scene->render()->viewer().get() : nullptr;
}

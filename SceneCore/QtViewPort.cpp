#include "QtViewPort.h"
#include "QtSceneGraph.h"
#include "QtRender.h"
#include "HudNodes.h"
#include <Inner/IOsgSceneNode.h>
#include <SceneGraph/ISceneNode.h>
#include <SceneGraph/SceneType.h>
#include <cstring>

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
    std::lock_guard<std::mutex> lock(m_stateMutex);
    if(!m_hud)
    {
        m_hud = new CViewHud(m_scene);
    }
    return m_hud;
}

bool QtViewPort::HandleHudClick(int x, int y)
{
    auto* hud = hudImpl();
    if(!hud) return false;
    const auto view = Snapshot();
    return hud->HandleClick(x, y, view.width, view.height);
}

void QtViewPort::RequestRender()
{
    if(m_scene && m_scene->render())
    {
        m_scene->render()->RequestRender();
    }
}

void QtViewPort::SetTrackNode(ISceneNode* node)
{
    if(node)
    {
        if(node->GetBoundSceneGraph() != m_scene)
        {
            return;
        }
        auto* osg = dynamic_cast<IOsgSceneNode*>(node);
        if(!osg || osg->GetLifetime().expired())
        {
            return;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(m_state.trackNode == node)
        {
            return;
        }
        m_state.trackNode = node;
    }
    RequestRender();
}

ISceneNode* QtViewPort::GetTrackNode() const
{
    std::lock_guard<std::mutex> lock(m_stateMutex);
    auto* node = m_state.trackNode;
    if(!node)
    {
        return nullptr;
    }
    auto* osg = dynamic_cast<IOsgSceneNode*>(node);
    if(!osg || osg->GetLifetime().expired())
    {
        return nullptr;
    }
    return node;
}

void QtViewPort::BeginCapture()
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(!m_state.capturing)
        {
            m_state.capturing = true;
            ++m_state.captureRevision;
        }
    }
    RequestRender();
}

void QtViewPort::EndCapture()
{
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if(m_state.capturing)
        {
            m_state.capturing = false;
            ++m_state.captureRevision;
        }
    }
    RequestRender();
}

void QtViewPort::DeliverCaptureImage(std::uint64_t revision, int width, int height, const unsigned char* rgba, int size)
{
    if(!rgba || width <= 0 || height <= 0 || width > 65535 || height > 65535)
    {
        return;
    }
    const int expected = width * height * 4;
    if(size != expected)
    {
        return;
    }
    RGBAData data;
    data.unWidth = static_cast<unsigned short>(width);
    data.unHeight = static_cast<unsigned short>(height);
    data.unDataSize = static_cast<unsigned int>(size);
    data.pRGBAData = new unsigned char[static_cast<size_t>(size)];
    memcpy(data.pRGBAData, rgba, static_cast<size_t>(size));
    m_observers.Notify([this, revision, &data](IViewPortMessageObserver* observer)
    {
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            if(!m_state.capturing || m_state.captureRevision != revision) return;
        }
        // No business lock spans callbacks: observers may EndCapture here.
        observer->CaptureImage(&data);
    });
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

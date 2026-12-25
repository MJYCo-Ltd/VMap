#include "QtRender.h"
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "QtViewPort.h"
#include "MapImpl.h"
#include "MapRenderer.h"
#include "GeoMath.h"
#include "WinCapture.h"

#include <vsg/all.h>
#include <vsg/ui/ApplicationEvent.h>
#include <vsg/vk/RenderPass.h>
#include <vsgCs/RuntimeEnvironment.h>
#include <vsgCs/TilesetNode.h>
#include <vsgCs/WorldNode.h>
#include <vsgCs/runtimeSupport.h>
#ifdef forever
#undef forever
#endif
#ifdef far
#undef far
#endif
#ifdef near
#undef near
#endif
#include "MapControl.h"

#include <QCoreApplication>
#include <QDateTime>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

namespace
{
class QtViewer : public vsg::Inherit<vsg::Viewer, QtViewer>
{
public:
    explicit QtViewer(QtRender* render):
        m_render(render)
    {
    }

    bool pollEvents(bool discardPreviousEvents = true) override
    {
        if(discardPreviousEvents)
        {
            getEvents().clear();
        }
        return m_render && m_render->DrainEvents(getEvents());
    }

private:
    QtRender* m_render{};
};
}

QtRender::QtRender(QtSceneGraph* scene):
    m_scene(scene)
{
}

QtRender::~QtRender()
{
    Stop();
}

void QtRender::AddUpdateOperation(vsg::ref_ptr<vsg::Operation> op)
{
    if(!op)
    {
        return;
    }
    if(IsRenderThread() || !m_running.load())
    {
        op->run();
        return;
    }
    std::lock_guard<std::mutex> lock(m_opMutex);
    m_ops.push_back(std::move(op));
}

void QtRender::SubMessage(RenderCall* call)
{
    m_queue.Add(call);
}

void QtRender::UpdateRender()
{
    {
        std::lock_guard<std::mutex> lock(m_opMutex);
        while(!m_ops.empty())
        {
            auto op = m_ops.front();
            m_ops.pop_front();
            if(op) op->run();
        }
    }
    m_queue.Dispatch();
}

void QtRender::RequestRender()
{
    m_syncRequested.store(true);
}

bool QtRender::IsRenderThread() const
{
    return m_renderThreadId != std::thread::id{} && std::this_thread::get_id() == m_renderThreadId;
}

void QtRender::PushEvent(vsg::ref_ptr<vsg::UIEvent> event)
{
    if(!event)
    {
        return;
    }
    std::lock_guard<std::mutex> lock(m_eventMutex);
    m_pendingEvents.push_back(std::move(event));
}

bool QtRender::DrainEvents(vsg::UIEvents& events)
{
    std::lock_guard<std::mutex> lock(m_eventMutex);
    if(m_pendingEvents.empty())
    {
        return false;
    }
    events.splice(events.end(), m_pendingEvents);
    return true;
}

void QtRender::RequestResize(int width, int height)
{
    m_pendingWidth.store(std::max(1, width));
    m_pendingHeight.store(std::max(1, height));
}

CameraSnapshot QtRender::cameraSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    return m_snapshot;
}

bool QtRender::SetupViewer()
{
    if(m_ready.load())
    {
        return true;
    }
    if(!m_scene || !m_scene->mainQtWindow())
    {
        return false;
    }
    auto window = m_scene->mainQtWindow()->graphicsWindow();
    auto viewPort = m_scene->mainQtWindow()->mainView();
    if(!window || !viewPort)
    {
        return false;
    }

    vsgCs::startup();
    vsgCs::setMainThread();
    auto env = vsgCs::RuntimeEnvironment::get();
    if(!env->options)
    {
        env->options = vsg::Options::create();
        env->options->sharedObjects = vsg::SharedObjects::create();
        env->options->paths.push_back((QCoreApplication::applicationDirPath() + "/share/vsgCs").toStdString());
        env->options->paths.push_back("share/vsgCs");
        const auto extraPaths = vsg::getEnvPaths("VSG_FILE_PATH");
        env->options->paths.insert(env->options->paths.end(), extraPaths.begin(), extraPaths.end());
    }
    env->initializeFromWindow(window, env->options);

    m_viewer = QtViewer::create(this);
    m_viewer->addWindow(window);
    env->setViewer(m_viewer);

    m_mapRenderer = std::make_unique<MapRenderer>(m_scene);
    if(!m_mapRenderer->Setup(window))
    {
        return false;
    }
    m_mapRenderer->BindViewer(m_viewer);
    if(viewPort)
    {
        viewPort->SetSurfaceSize(static_cast<int>(window->extent2D().width),
                                 static_cast<int>(window->extent2D().height));
    }

    auto commandGraph = vsg::CommandGraph::create(window);
    m_renderGraph = vsg::RenderGraph::create(window);
    m_renderGraph->setClearValues({{0.02f, 0.04f, 0.08f, 1.0f}});
    m_renderGraph->windowResizeHandler = {};
    auto view = vsg::View::create(m_mapRenderer->camera(), m_mapRenderer->sceneRoot());
    m_renderGraph->addChild(view);
    commandGraph->addChild(m_renderGraph);
    if(m_mapRenderer->hudCamera() && m_mapRenderer->hudRoot())
    {
        m_hudGraph = vsg::RenderGraph::create(window);
        m_hudGraph->windowResizeHandler = {};
        if(auto basePass = window->getOrCreateRenderPass())
        {
            auto attachments = basePass->attachments;
            for(auto& attachment : attachments)
            {
                if(attachment.finalLayout == VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL)
                {
                    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                    attachment.initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
                }
                else
                {
                    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                    attachment.initialLayout = attachment.finalLayout;
                }
            }
            m_hudGraph->renderPass = vsg::RenderPass::create(
                window->getDevice(), attachments, basePass->subpasses, basePass->dependencies, basePass->correlatedViewMasks);
        }
        m_hudGraph->setClearValues({{0.0f, 0.0f, 0.0f, 0.0f}}, {0.0f, 0});
        auto hudView = vsg::View::create(m_mapRenderer->hudCamera(), m_mapRenderer->hudRoot());
        m_hudGraph->addChild(hudView);
        commandGraph->addChild(m_hudGraph);
    }
    m_viewer->assignRecordAndSubmitTaskAndPresentation({commandGraph});
    m_mapRenderer->SetupVisualDepth();
    m_mapRenderer->Match();

    if(m_mapRenderer->TakeWorldInitRequest())
    {
        if(auto world = m_mapRenderer->worldNode())
        {
            world->initialize(m_viewer);
            for(const auto& node : world->tilesetNodes())
            {
                if(auto* tilesetNode = dynamic_cast<vsgCs::TilesetNode*>(node.get()))
                {
                    tilesetNode->updateViews(m_viewer);
                }
            }
        }
    }
    m_viewer->compile();
    m_mapRenderer->CompileVisualDepth();
    m_mapRenderer->TakeCompileRequest();
    EnsureManipulator();

    if(viewPort)
    {
        viewPort->RequestHome();
    }
    m_mapRenderer->Match();
    SyncManipulatorToView();
    if(m_mapRenderer->TakeCompileRequest())
    {
        m_viewer->compile();
        m_mapRenderer->CompileVisualDepth();
    }
    PublishCameraSnapshot();
    m_ready.store(true);
    return true;
}

void QtRender::Start()
{
    if(m_running.load())
    {
        return;
    }
    if(m_scene && m_scene->mainQtWindow())
    {
        m_scene->mainQtWindow()->EnsureVsgWindow();
    }
    m_stop.store(false);
    m_running.store(true);
    m_thread = std::thread([this]() { RenderLoop(); });
}

void QtRender::Stop()
{
    m_stop.store(true);
    if(m_thread.joinable())
    {
        m_thread.join();
    }
    m_queue.Close();
    m_running.store(false);
    m_ready.store(false);
    m_renderThreadId = {};
    m_viewer = {};
    m_renderGraph = {};
    m_hudGraph = {};
    m_manipulator = {};
    m_fallbackControl = {};
    m_mapRenderer.reset();
    m_appliedHomeRevision = 0;
}

void QtRender::RenderLoop()
{
    m_renderThreadId = std::this_thread::get_id();
    try
    {
        if(!SetupViewer())
        {
            m_running.store(false);
            return;
        }
    }
    catch(...)
    {
        m_running.store(false);
        return;
    }

    while(!m_stop.load())
    {
        const auto begin = std::chrono::steady_clock::now();
        try
        {
            Frame();
        }
        catch(...)
        {
        }
        const int fps = m_scene && m_scene->mainQtWindow() ? m_scene->mainQtWindow()->GetFrameRate() : 60;
        const auto budget = std::chrono::milliseconds(std::max(1, 1000 / std::max(1, fps)));
        const auto elapsed = std::chrono::steady_clock::now() - begin;
        if(elapsed < budget)
        {
            std::this_thread::sleep_for(budget - elapsed);
        }
    }

    if(m_viewer)
    {
        m_viewer->deviceWaitIdle();
        m_viewer->close();
        m_viewer = {};
    }
    m_ready.store(false);
}

void QtRender::SyncRenderArea(uint32_t width, uint32_t height)
{
    auto apply = [width, height](const vsg::ref_ptr<vsg::RenderGraph>& graph)
    {
        if(!graph)
        {
            return;
        }
        graph->renderArea.offset = {0, 0};
        graph->renderArea.extent = {width, height};
        if(graph->viewportState)
        {
            graph->viewportState->set(0, 0, width, height);
        }
    };
    apply(m_renderGraph);
    apply(m_hudGraph);
}

void QtRender::ApplyPendingResize()
{
    m_pendingWidth.exchange(0);
    m_pendingHeight.exchange(0);
    if(!m_scene || !m_scene->mainQtWindow())
    {
        return;
    }
    auto* qtWindow = m_scene->mainQtWindow();
    auto window = qtWindow->graphicsWindow();
    auto* view = qtWindow->mainView();
    if(!window || !view)
    {
        return;
    }

    int pixelWidth = 0;
    int pixelHeight = 0;
    if(!qtWindow->NativePixelSize(pixelWidth, pixelHeight))
    {
        return;
    }
    const auto current = window->extent2D();
    if(static_cast<int>(current.width) != pixelWidth || static_cast<int>(current.height) != pixelHeight)
    {
        window->resize();
    }
    const auto extent = window->extent2D();
    const int width = static_cast<int>(std::max(1u, extent.width));
    const int height = static_cast<int>(std::max(1u, extent.height));
    SyncRenderArea(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    const auto snapshot = view->Snapshot();
    if(snapshot.width != width || snapshot.height != height)
    {
        view->SetSurfaceSize(width, height);
    }
}

void QtRender::SyncManipulatorToView()
{
    if(!m_manipulator || !m_scene || !m_scene->mainQtWindow() || !m_scene->mainQtWindow()->mainView())
    {
        return;
    }
    const auto view = m_scene->mainQtWindow()->mainView()->Snapshot();
    if(view.homeRevision == m_appliedHomeRevision && m_appliedHomeRevision != 0)
    {
        return;
    }
    const bool map2d = m_scene->mapImpl() && m_scene->mapImpl()->GetMapType() == MAP_2D;
    const auto& point = view.viewPoint;
    if(m_manipulator)
    {
        const auto center = GeoMath::GeodeticToEcef(point.stPos.dX, point.stPos.dY, point.stPos.dZ);
        m_manipulator->ApplyViewPoint(center, std::max(1.0, static_cast<double>(point.fDistance)),
                                      point.fAzimuth, point.fElev, map2d);
    }
    else if(m_mapRenderer)
    {
        m_mapRenderer->LookAt(point, map2d);
    }
    m_appliedHomeRevision = view.homeRevision;
}

void QtRender::EnsureManipulator()
{
    if(!m_viewer || !m_mapRenderer)
    {
        return;
    }
    auto world = m_mapRenderer->worldNode();
    if(m_manipulator ? m_manipulator->World() == world.get() : (!world && m_fallbackControl))
    {
        return;
    }
    auto& handlers = m_viewer->getEventHandlers();
    handlers.erase(std::remove_if(handlers.begin(), handlers.end(), [this](const vsg::ref_ptr<vsg::Visitor>& handler)
    {
        return handler.get() == m_manipulator.get() || handler.get() == m_fallbackControl.get();
    }), handlers.end());
    m_manipulator = {};
    m_fallbackControl = {};
    if(world)
    {
        m_manipulator = MapControl::create(world, m_mapRenderer->camera());
        m_viewer->addEventHandler(m_manipulator);
    }
    else
    {
        m_fallbackControl = vsg::Trackball::create(
            m_mapRenderer->camera(),
            vsg::EllipsoidModel::create(GeoMath::SemiMajorAxis(), GeoMath::SemiMinorAxis()));
        m_viewer->addEventHandler(m_fallbackControl);
    }
    m_appliedHomeRevision = 0;
    m_rotateMjd = 0.0;
}

void QtRender::MatchViewControl()
{
    auto* map = m_scene ? m_scene->mapImpl() : nullptr;
    if(!m_manipulator || !map)
    {
        return;
    }
    const auto state = map->Snapshot();
    const bool map2d = state.type == MAP_2D;
    m_manipulator->SetMode(map2d, state.lockView);
    if(!state.selfRotate || map2d)
    {
        m_rotateMjd = 0.0;
        return;
    }
    const double simulation = map->getSimulationTime();
    const double mjd = simulation > 1.0
        ? simulation
        : 40587.0 + static_cast<double>(QDateTime::currentMSecsSinceEpoch()) / 86400000.0;
    if(m_rotateMjd > 0.0)
    {
        constexpr double kEarthTurnsPerDay = 1.00273781191135448;
        const double delta = 2.0 * 3.14159265358979323846 * kEarthTurnsPerDay * (mjd - m_rotateMjd);
        m_manipulator->RotateAboutEarthAxis(-delta);
    }
    m_rotateMjd = mjd;
}

void QtRender::ApplyTrackNode()
{
    if(!m_manipulator || !m_mapRenderer || !m_scene || !m_scene->mainQtWindow() || !m_scene->mainQtWindow()->mainView())
    {
        return;
    }
    auto* track = m_scene->mainQtWindow()->mainView()->GetTrackNode();
    if(!track)
    {
        return;
    }
    vsg::dvec3 center;
    if(m_mapRenderer->TrackCenter(track, center))
    {
        m_manipulator->FollowCenter(center);
    }
}

void QtRender::CaptureFrame()
{
    if(!m_scene || !m_scene->mainQtWindow() || !m_scene->mainQtWindow()->mainView())
    {
        return;
    }
    auto* viewPort = m_scene->mainQtWindow()->mainView();
    if(!viewPort->Snapshot().capturing)
    {
        return;
    }
    auto* qtWindow = m_scene->mainQtWindow()->vsgWindow();
    if(!qtWindow)
    {
        return;
    }
    std::vector<unsigned char> rgba;
    int width = 0;
    int height = 0;
    if(!CaptureWindowRgba(reinterpret_cast<void*>(qtWindow->winId()), rgba, width, height))
    {
        return;
    }
    viewPort->DeliverCaptureImage(width, height, rgba.data(), static_cast<int>(rgba.size()));
}

void QtRender::PublishCameraSnapshot()
{
    auto camera = m_mapRenderer ? m_mapRenderer->camera() : vsg::ref_ptr<vsg::Camera>{};
    if(!camera || !camera->projectionMatrix || !camera->viewMatrix)
    {
        return;
    }
    CameraSnapshot snapshot;
    snapshot.projection = camera->projectionMatrix->transform();
    snapshot.view = camera->viewMatrix->transform();
    const auto viewport = camera->getViewport();
    snapshot.width = viewport.width > 0 ? viewport.width : 1280.0;
    snapshot.height = viewport.height > 0 ? viewport.height : 720.0;
    if(m_scene && m_scene->mainQtWindow())
    {
        if(auto window = m_scene->mainQtWindow()->graphicsWindow())
        {
            const auto extent = window->extent2D();
            if(extent.width > 0 && extent.height > 0)
            {
                snapshot.width = static_cast<double>(extent.width);
                snapshot.height = static_cast<double>(extent.height);
            }
        }
    }
    snapshot.valid = true;
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    m_snapshot = snapshot;
}

void QtRender::Frame()
{
    if(!m_ready.load() || !m_viewer || !m_viewer->advanceToNextFrame())
    {
        return;
    }
    ApplyPendingResize();
    UpdateRender();
    if(m_mapRenderer)
    {
        m_mapRenderer->Match();
    }
    if(m_mapRenderer && m_mapRenderer->TakeWorldInitRequest())
    {
        if(auto world = m_mapRenderer->worldNode())
        {
            world->initialize(m_viewer);
            for(const auto& node : world->tilesetNodes())
            {
                if(auto* tilesetNode = dynamic_cast<vsgCs::TilesetNode*>(node.get()))
                {
                    tilesetNode->updateViews(m_viewer);
                }
            }
            m_viewer->compile();
        }
    }
    EnsureManipulator();
    SyncManipulatorToView();
    m_syncRequested.store(false);
    MatchViewControl();
    m_viewer->handleEvents();
    ApplyTrackNode();
    if(m_mapRenderer && m_manipulator)
    {
        m_mapRenderer->UpdateViewDependent(m_manipulator->Distance());
    }
    if(m_mapRenderer && m_mapRenderer->TakeCompileRequest())
    {
        m_viewer->compile();
        m_mapRenderer->CompileVisualDepth();
    }
    if(auto env = vsgCs::RuntimeEnvironment::get())
    {
        env->update();
    }
    m_viewer->update();
    PublishCameraSnapshot();
    m_viewer->recordAndSubmit();
    m_viewer->present();
    if(m_mapRenderer)
    {
        if(m_viewer)
        {
            m_viewer->deviceWaitIdle();
        }
        m_mapRenderer->CaptureVisualDepths();
    }
    CaptureFrame();
}

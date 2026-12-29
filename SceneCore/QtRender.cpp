#include "QtRender.h"
#include "SceneRuntime.h"
#include <Detail/UtcTime.h>
#include "SceneConstants.h"
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "QtViewPort.h"
#include "MapImpl.h"
#include "MapRenderer.h"
#include "HdrPass.h"
#include "EarthSurface.h"
#include "TerrainShaderPrepare.h"
#include "GeoMath.h"
#include "MatchMetrics.h"

#include <vsg/all.h>
#include <vsg/ui/ApplicationEvent.h>
#include <vsg/vk/RenderPass.h>
#include <vsgCs/RuntimeEnvironment.h>
#include <vsgCs/TilesetNode.h>
#include <vsgCs/WorldNode.h>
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

#include <QDateTime>
#include <QDebug>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>
#include <exception>
#include <stdexcept>
#include <shared_mutex>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
thread_local const QtRender* currentRender = nullptr;

void TestSlowRelease(const char* phase)
{
    const int delay = qEnvironmentVariableIntValue("VMAP_TEST_SCENE_SLOW_RELEASE_MS");
    if(delay <= 0) return;
    qInfo("VMap scene release: begin %s", phase);
    std::this_thread::sleep_for(std::chrono::milliseconds(std::min(delay, 5000)));
    qInfo("VMap scene release: end %s", phase);
}

class FrameWaiter
{
public:
    ~FrameWaiter()
    {
#ifdef _WIN32
        if(m_timer) CloseHandle(m_timer);
#endif
    }

    void Wait(std::chrono::duration<double> remaining)
    {
#ifdef _WIN32
        // Create after the first rendered frame, and never change the global
        // timer resolution. Older Windows versions retain the sleep fallback.
        if(!m_attempted)
        {
            m_attempted = true;
            m_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                            TIMER_MODIFY_STATE | SYNCHRONIZE);
        }
        if(m_timer)
        {
            using TimerTick = std::chrono::duration<LONGLONG, std::ratio<1, 10000000>>;
            LARGE_INTEGER due;
            due.QuadPart = -std::max<LONGLONG>(1, std::chrono::ceil<TimerTick>(remaining).count());
            if(SetWaitableTimer(m_timer, &due, 0, nullptr, nullptr, FALSE)
                && WaitForSingleObject(m_timer, INFINITE) == WAIT_OBJECT_0) return;
        }
#endif
        std::this_thread::sleep_for(remaining);
    }

private:
#ifdef _WIN32
    HANDLE m_timer{nullptr};
    bool m_attempted{false};
#endif
};

class QtViewer : public vsg::Inherit<vsg::Viewer, QtViewer>
{
public:
    explicit QtViewer(QtRender* render):
        m_render(render)
    {
    }

    bool pollEvents(bool discardPreviousEvents = true) override
    {
        // advanceToNextFrame polls before acquisition. Preserve undelivered
        // input across timeout/resize retries, until a frame handles it.
        if(discardPreviousEvents && !m_acquirePending)
        {
            getEvents().clear();
        }
        return m_render && m_render->DrainEvents(getEvents());
    }

    bool advanceToNextFrame(double simulationTime = UseTimeSinceStartPoint) override
    {
        // The owner stops/joins before releasing the native handle. These flags
        // therefore stay stable on this worker across the base active() check.
        // Only the inactive path calls native deviceWaitIdle in VSG 1.1.18.
        if(_close || std::any_of(_windows.begin(), _windows.end(), [](const auto& window) { return !window->valid(); }))
        {
            m_acquirePending = false;
            std::unique_lock gate(SceneRuntime::DeviceGate());
            return vsg::Viewer::advanceToNextFrame(simulationTime);
        }
        return vsg::Viewer::advanceToNextFrame(simulationTime);
    }

    bool acquireNextFrame() override
    {
        m_acquirePending = false;
        // QtViewer owns exactly one native window. Unlike VSG's unbounded
        // acquire/rebuild loop, timeout and resize yield to Stop and other scenes.
        for(auto& window : _windows)
        {
            if(!window->visible()) continue;
            VkResult result;
            {
                std::shared_lock gate(SceneRuntime::DeviceGate());
                result = SceneRuntime::AcquireNextImage(*window);
            }
            if(result == VK_SUCCESS) continue;
            if(result == VK_TIMEOUT || result == VK_NOT_READY)
            {
                m_acquirePending = true;
                return false;
            }
            if(result == VK_ERROR_SURFACE_LOST_KHR || result == VK_ERROR_OUT_OF_DATE_KHR ||
               result == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
            {
                std::unique_lock gate(SceneRuntime::DeviceGate());
                window->resize();
                m_acquirePending = true;
                return false;
            }
            throw vsg::Exception{"Swapchain acquisition failed", result};
        }
        return true;
    }

    bool acquirePending() const { return m_acquirePending; }

private:
    QtRender* m_render{};
    bool m_acquirePending{false};
};
}

namespace
{
void InitializeWorld(vsgCs::WorldNode& world, vsg::ref_ptr<vsg::Viewer> viewer)
{
    world.initialize(viewer);
    for(const auto& node : world.tilesetNodes())
    {
        if(auto* tilesetNode = dynamic_cast<vsgCs::TilesetNode*>(node.get()))
            tilesetNode->updateViews(viewer);
    }
}
}

QtRender::QtRender(QtSceneGraph* scene):
    m_scene(scene),
    m_frame(std::make_unique<RenderFrameState>())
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

bool QtRender::IsRenderThread() const
{
    return currentRender == this;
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

CameraSnapshot QtRender::cameraSnapshot() const
{
    std::lock_guard<std::mutex> lock(m_snapshotMutex);
    return m_snapshot;
}

bool QtRender::SetupViewer()
{
    SceneNodeLifetime::Frame businessFrame(m_scene->NodeLifetime());
    if(!m_testFailInitializationConsumed && qEnvironmentVariableIntValue("VMAP_TEST_RENDER_INIT_FAIL_ONCE") == 1)
    {
        m_testFailInitializationConsumed = true;
        throw std::runtime_error("injected render initialization failure");
    }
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

    auto& runtime = SceneRuntime::Current();
    m_testSceneDiagnostics = qEnvironmentVariableIntValue("VMAP_TEST_SCENE_DIAGNOSTICS") == 1;
    m_viewer = QtViewer::create(this);
    auto commandGraph = runtime.Initialize(window, *m_viewer, m_gpuFrames);
    PrepareEarthSurfaceShaders();
    runtime.Environment()->setViewer(m_viewer);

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

    m_renderGraph = vsg::RenderGraph::create(window);
    m_renderGraph->setClearValues({{0.0002f, 0.0003f, 0.0006f, 1.0f}});
    m_renderGraph->windowResizeHandler = {};
    auto view = vsg::View::create(m_mapRenderer->camera(), m_mapRenderer->sceneRoot());
    m_mapRenderer->ConfigureLightingView(view);
    m_renderGraph->addChild(view);
    commandGraph->addChild(m_renderGraph);
    m_hdrPass = std::make_unique<HdrPass>();
    if(!m_hdrPass->Setup(window, m_renderGraph, commandGraph))
    {
        m_hdrPass.reset();
    }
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
    // Align the native extent before Match initializes cameras and map views;
    // the first compile below includes any HDR targets rebuilt by this call.
    SyncSurfaceSize();
    std::shared_lock gate(SceneRuntime::DeviceGate());
    MatchFrame();

    if(m_mapRenderer->TakeWorldInitRequest())
    {
        if(auto world = m_mapRenderer->worldNode())
        {
            InitializeWorld(*world, m_viewer);
        }
    }
    EnsureManipulator();

    if(viewPort)
    {
        viewPort->RequestHome();
    }
    MatchFrame();
    SyncManipulatorToView();
    if(m_manipulator)
    {
        m_manipulator->RefreshCamera();
    }
    // Use the manipulator's actual home pose, including target altitude. The
    // initial constraint can queue local mesh work while the scene compiles.
    const bool cameraConstrained = m_mapRenderer->ConstrainCamera();
    if(m_manipulator)
    {
        m_manipulator->SyncCameraCache(cameraConstrained,m_mapRenderer->cameraTerrainAdjusted());
    }
    m_mapRenderer->UpdateViewDependent(m_manipulator ? m_manipulator->Distance() : 0.0);
    m_mapRenderer->PrepareLightingCompile();
    if(MatchMetrics::Enabled()) ++MatchMetrics::counters.compiles;
    m_viewer->compile();
    m_mapRenderer->TakeCompileRequest();
    m_mapRenderer->UpdateLightingView(m_manipulator ? m_manipulator->Distance() : 0.0, m_hdrPass && m_hdrPass->Active());
    const bool hdrNeedsCompile = m_hdrPass && m_hdrPass->Update(*m_mapRenderer);
    if(m_mapRenderer->TakeCompileRequest() || hdrNeedsCompile)
    {
        m_mapRenderer->PrepareLightingCompile();
        if(MatchMetrics::Enabled()) ++MatchMetrics::counters.compiles;
        m_viewer->compile();
    }
    PublishCameraSnapshot();
    m_ready.store(true);
    return true;
}

void QtRender::Start()
{
    std::lock_guard<std::mutex> lifecycle(m_lifecycleMutex);
    if(m_running.load())
    {
        return;
    }
    // A failed or completed worker remains joinable until its owner reaps it.
    const bool restarting = m_thread.joinable();
    if(restarting) m_thread.join();
    try
    {
        if(m_scene && m_scene->mainQtWindow())
        {
            if(restarting) m_scene->mainQtWindow()->ReleaseGraphicsWindow();
            m_scene->mainQtWindow()->EnsureVsgWindow();
        }
        m_queue.Open();
        m_stop.store(false);
        m_running.store(true);
        m_thread = std::thread([this]() { RenderLoop(); });
    }
    catch(const std::exception& error)
    {
        m_running.store(false);
        m_queue.Close();
        std::fprintf(stderr, "VMap render start failed: %s\n", error.what());
    }
}

void QtRender::Stop()
{
    // A render callback may request stop, but only the owner may join/reset.
    if(IsRenderThread())
    {
        m_stop.store(true);
        return;
    }
    std::lock_guard<std::mutex> lifecycle(m_lifecycleMutex);
    m_stop.store(true);
    if(m_thread.joinable())
    {
        m_thread.join();
    }
    m_queue.Close();
    m_running.store(false);
    ResetResources();
    if(m_scene && m_scene->mainQtWindow()) m_scene->mainQtWindow()->ReleaseGraphicsWindow();
}

void QtRender::ResetResources()
{
    vsg::observer_ptr<vsg::View> testMainView;
    bool testMainViewCaptured = false;
    if(m_testSceneDiagnostics && m_renderGraph && !m_renderGraph->children.empty()) {
        if(auto* view = dynamic_cast<vsg::View*>(m_renderGraph->children.front().get())) {
            testMainView = view;
            testMainViewCaptured = true;
        }
    }
    m_ready.store(false);
    if(m_mapRenderer) TestSlowRelease("resources");
    m_hdrPass.reset();
    m_renderGraph = {};
    m_hudGraph = {};
    m_manipulator = {};
    m_controlWorld = nullptr;
    m_mapRenderer.reset();
    m_appliedHomeRevision = 0;
    m_rotateMjd = 0.0;
    if(m_scene && m_scene->mainQtWindow()) m_scene->mainQtWindow()->CancelCapture();
    {
        std::lock_guard<std::mutex> lock(m_opMutex);
        m_ops.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_eventMutex);
        m_pendingEvents.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_snapshotMutex);
        m_snapshot = {};
    }
    // Keep the viewer alive across renderer/worker joins. VSG's Viewer
    // destructor calls native vkDeviceWaitIdle, so only its final release
    // needs exclusivity; model, terrain, text and weather shutdown do not.
    if(m_viewer)
    {
        std::unique_lock gate(SceneRuntime::DeviceGate());
        m_viewer = {};
    }
    if(testMainViewCaptured) {
        const bool stillAlive = bool(testMainView.ref_ptr());
        qInfo("VMap scene view: %s", stillAlive ? "alive" : "released");
    }
}

void QtRender::RenderLoop()
{
    currentRender = this;
    try
    {
        SceneRuntime runtime;
        auto reset = [](QtRender* render)
        {
            render->ResetResources();
        };
        std::unique_ptr<QtRender, decltype(reset)> resources(this, reset);
        try
        {
            const bool initialized = SetupViewer();
            if(!initialized)
            {
                std::fprintf(stderr, "VMap render initialization failed: window or renderer unavailable\n");
            }
            else
            {
                // Test-only present timestamps stay in memory until rendering has stopped.
                const bool measureFrameTimes = qEnvironmentVariable("VMAP_TEST_FRAME_TIMES") == "1";
                constexpr size_t maximumPresentTimes = 65536;
                std::vector<std::pair<std::uint64_t, std::int64_t>> presentTimes;
                if(measureFrameTimes) presentTimes.reserve(maximumPresentTimes);
                bool presentTimesOverflow = false;
                FrameWaiter frameWaiter;
                while(!m_stop.load())
                {
                    const auto begin = std::chrono::steady_clock::now();
                    std::pair<std::uint64_t, std::int64_t> presentation{0, -1};
                    try
                    {
                        Frame(measureFrameTimes ? &presentation : nullptr);
                    }
                    catch(const std::exception& error)
                    {
                        std::fprintf(stderr, "VMap render frame failed: %s\n", error.what());
                        break;
                    }
                    catch(...)
                    {
                        std::fprintf(stderr, "VMap render frame failed: unknown exception\n");
                        break;
                    }
                    if(measureFrameTimes && presentation.second >= 0)
                    {
                        if(presentTimes.size() < maximumPresentTimes) presentTimes.push_back(presentation);
                        else presentTimesOverflow = true;
                    }
                    const int fps = m_scene && m_scene->mainQtWindow() ? m_scene->mainQtWindow()->GetFrameRate() : 60;
                    const auto budget = std::chrono::duration<double>(1.0 / std::max(1, fps));
                    const auto elapsed = std::chrono::steady_clock::now() - begin;
                    if(elapsed < budget) frameWaiter.Wait(budget - elapsed);
                }
                if(measureFrameTimes)
                {
                    std::fprintf(stderr, "VMap frame times: begin count %zu overflow %d\n", presentTimes.size(), int(presentTimesOverflow));
                    for(const auto& [frame, time] : presentTimes)
                        std::fprintf(stderr, "VMap present: frame %llu time_us %lld\n", static_cast<unsigned long long>(frame), static_cast<long long>(time));
                    std::fprintf(stderr, "VMap frame times: end count %zu overflow %d\n", presentTimes.size(), int(presentTimesOverflow));
                    std::fflush(stderr);
                }
            }
        }
        catch(const std::exception& error)
        {
            std::fprintf(stderr, "VMap render run failed: %s\n", error.what());
        }
        catch(...)
        {
            std::fprintf(stderr, "VMap render run failed: unknown exception\n");
        }

        m_queue.Close();
        // Keep viewer and renderer alive until their worlds finish work.
        // Runtime/TLS access stays on this worker, before runtime destruction.
        try
        {
            std::unique_lock gate(SceneRuntime::DeviceGate());
            if(m_viewer) m_viewer->deviceWaitIdle();
        }
        catch(const std::exception& error)
        {
            std::fprintf(stderr, "VMap render idle wait failed: %s\n", error.what());
        }
        catch(...)
        {
            std::fprintf(stderr, "VMap render idle wait failed: unknown exception\n");
        }
        m_gpuFrames.Clear();
        try
        {
            if(m_mapRenderer) TestSlowRelease("worlds");
            SceneRuntime::Current().ShutdownWorlds();
        }
        catch(const std::exception& error)
        {
            std::fprintf(stderr, "VMap render world shutdown failed: %s\n", error.what());
        }
        catch(...)
        {
            std::fprintf(stderr, "VMap render world shutdown failed: unknown exception\n");
        }
        if(m_viewer) m_viewer->close();
        ResetResources();
        resources.release();
        MapRendererDetail::TerrainShaderPrepare::Drain();
    }
    catch(const std::exception& error)
    {
        std::fprintf(stderr, "VMap render runtime failed: %s\n", error.what());
    }
    catch(...)
    {
        std::fprintf(stderr, "VMap render runtime failed: unknown exception\n");
    }
    currentRender = nullptr;
    m_ready.store(false);
    m_running.store(false);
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

void QtRender::SyncSurfaceSize(bool resizeWindow)
{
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
    if(resizeWindow && !qtWindow->NativePixelSize(pixelWidth, pixelHeight))
    {
        return;
    }
    const auto current = window->extent2D();
    if(resizeWindow && (static_cast<int>(current.width) != pixelWidth || static_cast<int>(current.height) != pixelHeight))
    {
        {
            std::shared_lock gate(SceneRuntime::DeviceGate());
            m_gpuFrames.Drain();
        }
        std::unique_lock gate(SceneRuntime::DeviceGate());
        window->resize();
    }
    const auto extent = window->extent2D();
    const int width = static_cast<int>(std::max(1u, extent.width));
    const int height = static_cast<int>(std::max(1u, extent.height));
    SyncRenderArea(static_cast<uint32_t>(width), static_cast<uint32_t>(height));
    if(m_hdrPass && m_hdrPass->Resize(static_cast<uint32_t>(width), static_cast<uint32_t>(height)) && m_ready.load())
    {
        std::shared_lock gate(SceneRuntime::DeviceGate());
        m_mapRenderer->PrepareLightingCompile();
        if(MatchMetrics::Enabled()) ++MatchMetrics::counters.compiles;
        m_viewer->compile();
    }
    if(m_surfaceWidth != width || m_surfaceHeight != height)
    {
        view->SetSurfaceSize(width, height);
        m_surfaceWidth = width;
        m_surfaceHeight = height;
    }
}

void QtRender::SyncManipulatorToView()
{
    if(!m_manipulator || !m_scene || !m_scene->mainQtWindow() || !m_scene->mainQtWindow()->mainView())
    {
        return;
    }
    const auto& view = m_frame->view;
    if(view.homeRevision == m_appliedHomeRevision && m_frame->map.worldRevision == m_appliedMapRevision && m_homeApplied)
    {
        return;
    }
    const bool map2d = m_frame->map.dimension == MAP_2D;
    const auto& point = view.viewPoint;
    const auto center = GeoMath::GeodeticToEcef(point.stPos.dX, point.stPos.dY, point.stPos.dZ);
    m_manipulator->ApplyViewPoint(center, std::max(1.0, static_cast<double>(point.fDistance)),
                                  point.fAzimuth, point.fElev, map2d);
    m_appliedHomeRevision = view.homeRevision;
    m_appliedMapRevision = m_frame->map.worldRevision;
    m_homeApplied = true;
}

void QtRender::MatchFrame()
{
    *m_frame = m_mapRenderer->SnapshotFrame();
    m_mapRenderer->Match(*m_frame);
}
void QtRender::EnsureManipulator()
{
    if(!m_viewer || !m_mapRenderer)
    {
        return;
    }
    auto world = m_mapRenderer->worldNode();
    if(m_manipulator && m_controlWorld == world.get())
    {
        return;
    }
    auto& handlers = m_viewer->getEventHandlers();
    handlers.erase(std::remove_if(handlers.begin(), handlers.end(), [this](const vsg::ref_ptr<vsg::Visitor>& handler)
    {
        return handler.get() == m_manipulator.get();
    }), handlers.end());
    m_manipulator = {};
    // An empty geospatial world supplies the same input/lock/tracking contract
    // for models, fallback Earth and custom scenes without a tileset world.
    m_controlWorld = world.get();
    m_manipulator = MapControl::create(world ? world : vsgCs::WorldNode::create(), m_mapRenderer->camera());
    m_viewer->addEventHandler(m_manipulator);
    m_appliedHomeRevision = 0;
    m_homeApplied = false;
    m_rotateMjd = 0.0;
}

void QtRender::MatchViewControl()
{
    if(!m_manipulator)
    {
        return;
    }
    const auto& state = m_frame->map;
    const bool map2d = state.dimension == MAP_2D;
    m_manipulator->SetMode(map2d, state.lockView);
    m_manipulator->SetTracking(m_frame->view.trackNode != nullptr);
    if(!state.selfRotate || map2d)
    {
        m_rotateMjd = 0.0;
        return;
    }
    const double mjd = m_frame->sky.simulationMjd;
    if(m_rotateMjd > 0.0)
    {
        constexpr double kEarthTurnsPerDay = 1.00273781191135448;
        const double delta = 2.0 * VMapConstants::Pi * kEarthTurnsPerDay * (mjd - m_rotateMjd);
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
    auto* track = m_frame->view.trackNode;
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
    auto* qtWindow = m_scene->mainQtWindow();
    // Capture may be cancelled/restarted while this frame is submitted. Use a
    // fresh session revision here; image delivery validates it once more.
    const auto state = viewPort->Snapshot();
    if(!state.capturing)
    {
        qtWindow->CancelCapture();
        return;
    }
    std::vector<unsigned char> rgba;
    int width = 0;
    int height = 0;
    const bool captured = qtWindow->TakeCapture(state.captureRevision, rgba, width, height);
    qtWindow->RequestCapture(state.captureRevision);
    if(captured)
        viewPort->DeliverCaptureImage(state.captureRevision, width, height, rgba.data(), static_cast<int>(rgba.size()));
}

void QtRender::PublishCameraSnapshot()
{
    auto camera = m_mapRenderer ? m_mapRenderer->camera() : vsg::ref_ptr<vsg::Camera>{};
    if(!camera || !camera->projectionMatrix || !camera->viewMatrix)
    {
        return;
    }
    CameraSnapshot snapshot;
    if(m_frame) snapshot.projectTerrain = m_frame->map.projectTerrain;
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

void QtRender::Frame(std::pair<std::uint64_t, std::int64_t>* presentation)
{
    SceneNodeLifetime::Frame businessFrame(m_scene->NodeLifetime());
    if(!m_ready.load() || !m_viewer) return;
    auto window = m_mapRenderer->window();
    if(!window->visible())
    {
        // No swapchain image and no submission fence for a hidden window.
        UpdateRender();
        return;
    }
    {
        // Fence completion/reset must not overlap another window's device-idle
        // operation. Release before resize/acquisition can need exclusive access.
        std::shared_lock gate(SceneRuntime::DeviceGate());
        m_gpuFrames.Begin();
    }
    SyncSurfaceSize();
    if(!m_viewer->advanceToNextFrame())
    {
        if(!static_cast<QtViewer&>(*m_viewer).acquirePending()) m_stop.store(true);
        return;
    }
    MatchMetrics::Frame bench(m_viewer->getFrameStamp()->frameCount);
    UpdateRender();
    std::shared_lock gate(SceneRuntime::DeviceGate());
    if(m_mapRenderer)
    {
        const auto start = MatchMetrics::Enabled() ? MatchMetrics::Clock::now() : MatchMetrics::Clock::time_point{};
        MatchFrame();
        if(MatchMetrics::Enabled()) bench.matchUs = MatchMetrics::Microseconds(start);
    }
    if(m_mapRenderer && m_mapRenderer->TakeWorldInitRequest())
    {
        if(auto world = m_mapRenderer->worldNode())
        {
            InitializeWorld(*world, m_viewer);
            m_mapRenderer->PrepareLightingCompile();
            if(MatchMetrics::Enabled()) ++MatchMetrics::counters.compiles;
            m_viewer->compile();
        }
    }
    EnsureManipulator();
    SyncManipulatorToView();
    MatchViewControl();
    m_viewer->handleEvents();
    ApplyTrackNode();
    if(m_manipulator)
    {
        m_manipulator->RefreshCamera();
    }
    if(m_mapRenderer)
    {
        const auto start = MatchMetrics::Enabled() ? MatchMetrics::Clock::now() : MatchMetrics::Clock::time_point{};
        const bool cameraConstrained = m_mapRenderer->ConstrainCamera();
        if(MatchMetrics::Enabled()) bench.constrainUs = MatchMetrics::Microseconds(start);
        if(m_manipulator)
        {
            m_manipulator->SyncCameraCache(cameraConstrained,m_mapRenderer->cameraTerrainAdjusted());
        }
        m_mapRenderer->UpdateViewDependent(m_manipulator ? m_manipulator->Distance() : 0.0);
    }
    if(m_mapRenderer && m_mapRenderer->TakeCompileRequest())
    {
        m_mapRenderer->PrepareLightingCompile();
        if(MatchMetrics::Enabled()) ++MatchMetrics::counters.compiles;
        m_viewer->compile();
    }
    SceneRuntime::Current().Update();
    m_viewer->update();
    m_mapRenderer->UpdateLightingView(m_manipulator ? m_manipulator->Distance() : 0.0, m_hdrPass && m_hdrPass->Active());
    if(m_hdrPass && m_mapRenderer && m_hdrPass->Update(*m_mapRenderer, &m_gpuFrames))
    {
        m_mapRenderer->PrepareLightingCompile();
        if(MatchMetrics::Enabled()) ++MatchMetrics::counters.compiles;
        m_viewer->compile();
    }
    PublishCameraSnapshot();
    m_gpuFrames.Submit(*m_viewer);
    bench.Submitted();
    m_viewer->present();
    gate.unlock();
    bench.Report();
    if(m_testSceneDiagnostics) qInfo("VMap scene presented: %llu", static_cast<unsigned long long>(m_viewer->getFrameStamp()->frameCount));
    if(presentation)
    {
        presentation->second = std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        presentation->first = m_viewer->getFrameStamp()->frameCount;
    }
    if(m_hdrPass) m_hdrPass->OnPresented();
    m_mapRenderer->CaptureVisualDepths();
    CaptureFrame();
}

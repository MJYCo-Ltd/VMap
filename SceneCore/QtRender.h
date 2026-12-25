#ifndef VMAP_QTRENDER_H
#define VMAP_QTRENDER_H

#include <Inner/IRender.h>
#include <QObject>
#include <vsg/app/Viewer.h>
#include <vsg/app/CommandGraph.h>
#include <vsg/app/RenderGraph.h>
#include <vsg/core/Inherit.h>
#include <vsg/core/ref_ptr.h>
#include <vsg/core/Visitor.h>
#include <vsg/maths/mat4.h>
#include <vsg/ui/UIEvent.h>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>

class MapControl;
class QtSceneGraph;
class MapRenderer;
class HdrPass;

struct CameraSnapshot
{
    vsg::dmat4 projection;
    vsg::dmat4 view;
    double width{1280.0};
    double height{720.0};
    bool valid{false};
};

class QtRender : public QObject, public IRender
{
    Q_OBJECT
public:
    explicit QtRender(QtSceneGraph* scene);
    ~QtRender() override;

    void AddUpdateOperation(vsg::ref_ptr<vsg::Operation> op) override;
    void ResetupThread() override {}
    void SubMessage(RenderCall* call) override;
    void UpdateRender() override;
    void RequestRender() override;
    void Start();
    void Stop();
    vsg::ref_ptr<vsg::Viewer> viewer() const { return m_viewer; }
    bool SetupViewer();
    bool IsRunning() const { return m_running.load(); }
    bool IsRenderThread() const;
    void PushEvent(vsg::ref_ptr<vsg::UIEvent> event);
    bool DrainEvents(vsg::UIEvents& events);
    void RequestResize(int width, int height);
    CameraSnapshot cameraSnapshot() const;
    MapRenderer* mapRenderer() const { return m_mapRenderer.get(); }

private:
    void RenderLoop();
    void Frame();
    void ApplyPendingResize();
    void SyncRenderArea(uint32_t width, uint32_t height);
    void SyncManipulatorToView();
    void EnsureManipulator();
    void MatchViewControl();
    void ApplyTrackNode();
    void CaptureFrame();
    void PublishCameraSnapshot();

    QtSceneGraph* m_scene{};
    std::unique_ptr<MapRenderer> m_mapRenderer;
    std::unique_ptr<HdrPass> m_hdrPass;
    vsg::ref_ptr<vsg::Viewer> m_viewer;
    vsg::ref_ptr<vsg::RenderGraph> m_renderGraph;
    vsg::ref_ptr<vsg::RenderGraph> m_skyGraph;
    vsg::ref_ptr<vsg::RenderGraph> m_hudGraph;
    vsg::ref_ptr<MapControl> m_manipulator;
    vsg::ref_ptr<vsg::Visitor> m_fallbackControl;
    std::uint64_t m_appliedHomeRevision{0};
    double m_rotateMjd{0.0};
    RenderQueue m_queue;
    std::mutex m_opMutex;
    std::deque<vsg::ref_ptr<vsg::Operation>> m_ops;
    std::mutex m_eventMutex;
    vsg::UIEvents m_pendingEvents;
    mutable std::mutex m_snapshotMutex;
    CameraSnapshot m_snapshot;
    std::thread m_thread;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_ready{false};
    std::atomic<int> m_pendingWidth{0};
    std::atomic<int> m_pendingHeight{0};
    std::atomic<bool> m_syncRequested{false};
    std::thread::id m_renderThreadId{};
};

#endif

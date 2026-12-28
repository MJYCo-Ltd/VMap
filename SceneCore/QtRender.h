#ifndef VMAP_QTRENDER_H
#define VMAP_QTRENDER_H

#include <Inner/IRender.h>
#include "GpuFrames.h"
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
#include <utility>

class MapControl;
class QtSceneGraph;
class MapRenderer;
struct RenderFrameState;
class HdrPass;
class ProjectTerrain;
namespace vsgCs { class WorldNode; }

struct CameraSnapshot
{
    std::shared_ptr<const ProjectTerrain> projectTerrain;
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
    void Start();
    void Stop();
    vsg::ref_ptr<vsg::Viewer> viewer() const { return m_viewer; }
    bool SetupViewer();
    bool IsRunning() const { return m_running.load(); }
    bool IsRenderThread() const;
    void PushEvent(vsg::ref_ptr<vsg::UIEvent> event);
    bool DrainEvents(vsg::UIEvents& events);
    CameraSnapshot cameraSnapshot() const;
    MapRenderer* mapRenderer() const { return m_mapRenderer.get(); }

private:
    void RenderLoop();
    void ResetResources();
    void Frame(std::pair<std::uint64_t, std::int64_t>* presentation = nullptr);
    void SyncSurfaceSize(bool resizeWindow = true);
    void SyncRenderArea(uint32_t width, uint32_t height);
    void SyncManipulatorToView();
    void MatchFrame();
    void EnsureManipulator();
    void MatchViewControl();
    void ApplyTrackNode();
    void CaptureFrame();
    void PublishCameraSnapshot();

    QtSceneGraph* m_scene{};
    std::unique_ptr<MapRenderer> m_mapRenderer;
    std::unique_ptr<HdrPass> m_hdrPass;
    GpuFrames m_gpuFrames;
    vsg::ref_ptr<vsg::Viewer> m_viewer;
    vsg::ref_ptr<vsg::RenderGraph> m_renderGraph;
    vsg::ref_ptr<vsg::RenderGraph> m_hudGraph;
    vsg::ref_ptr<MapControl> m_manipulator;
    vsgCs::WorldNode* m_controlWorld{};
    std::uint64_t m_appliedHomeRevision{0};
    std::uint64_t m_appliedMapRevision{0};
    bool m_homeApplied{false};
    std::unique_ptr<RenderFrameState> m_frame;
    int m_surfaceWidth{}, m_surfaceHeight{};
    double m_rotateMjd{0.0};
    RenderQueue m_queue;
    std::mutex m_opMutex;
    std::deque<vsg::ref_ptr<vsg::Operation>> m_ops;
    std::mutex m_eventMutex;
    vsg::UIEvents m_pendingEvents;
    mutable std::mutex m_snapshotMutex;
    CameraSnapshot m_snapshot;
    std::thread m_thread;
    std::mutex m_lifecycleMutex;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_ready{false};
    bool m_testFailInitializationConsumed{false};
    bool m_testSceneDiagnostics{false};
};

#endif

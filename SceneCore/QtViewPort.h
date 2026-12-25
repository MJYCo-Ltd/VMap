#ifndef VMAP_QTVIEWPORT_H
#define VMAP_QTVIEWPORT_H

#include <SceneGraph/IViewPort.h>
#include <Inner/IOsgViewPoint.h>
#include <Inner/ThreadSafety/ObserverList.h>
#include "BusinessState.h"
#include <mutex>
#include <vsg/app/Viewer.h>

class QtSceneGraph;
class CViewHud;

class QtViewPort : public IViewPort, public IOsgViewPoint
{
public:
    explicit QtViewPort(QtSceneGraph* scene);
    ~QtViewPort() override;
    void SetTrackNode(ISceneNode* node) override;
    ISceneNode* GetTrackNode() const override;
    IViewHud* GetHud() override;
    void SetViewPoint(const SceneViewPoint& point, unsigned int) override;
    SceneViewPoint GetViewPoint() override;
    void SetTrackViewPoint(const SceneViewPoint& point) override;
    void HomeViewPoint() override;
    bool SubMessage(IViewPortMessageObserver* observer) override;
    bool UnSubMessage(IViewPortMessageObserver* observer) override;
    IOsgViewPoint* AsOsgViewPoint() override { return this; }
    void BeginCapture() override;
    void EndCapture() override;
    void BeginAvoidDrag() override {}
    void EndAvoidDrag() override {}
    vsg::Viewer* GetOsgView() override;

    void SetSurfaceSize(int width, int height);
    void RequestHome();
    ViewBusinessState Snapshot() const;
    CViewHud* hudImpl() const { return m_hud; }
    bool HandleHudClick(int x, int y);
    void DeliverCaptureImage(int width, int height, const unsigned char* rgba, int size);

private:
    void RequestRender();

    QtSceneGraph* m_scene{};
    mutable std::mutex m_stateMutex;
    ViewBusinessState m_state;
    ObserverList<IViewPortMessageObserver> m_observers;
    CViewHud* m_hud{};
};

#endif

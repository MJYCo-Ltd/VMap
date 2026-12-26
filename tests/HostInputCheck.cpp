#include "HostMouseInput.h"
#include <Qml/QtOsgItem.h>
#include <ISceneCore.h>
#include <QApplication>
#include <QQuickWindow>
#include <QWindow>
#include <QElapsedTimer>
#include <QThread>
#include <QEventLoop>
#include <QWidget>
#include <SceneGraph/IViewPort.h>
#include <atomic>
#include <thread>
#include <vsg/app/WindowTraits.h>
#include <iostream>
#include <stdexcept>

namespace
{
class TestWindow : public vsg::Inherit<vsg::Window, TestWindow>
{
public:
    TestWindow() : Inherit(vsg::WindowTraits::create()) {}
    const char* instanceExtensionSurfaceName() const override { return ""; }
protected:
    void _initSurface() override {}
};
void Require(bool value)
{
    if(!value) throw std::runtime_error("host input regression failed");
}

void WaitForPresentedFrame(ISceneGraph* scene, bool retryRun = false, QSize expectedPixels = {})
{
    struct Capture : IViewPortMessageObserver
    {
        std::atomic<bool> presented{false};
        const std::thread::id uiThread{std::this_thread::get_id()};
        bool offUi{false};
        QSize pixels;
        void CaptureImage(const RGBAData* data) override
        {
            if(presented.load()) return;
            if(data && data->pRGBAData && data->unWidth && data->unHeight &&
               data->unDataSize == unsigned(data->unWidth) * data->unHeight * 4)
            {
                offUi = std::this_thread::get_id() != uiThread;
                pixels = QSize(data->unWidth, data->unHeight);
                presented.store(true);
            }
        }
    } capture;
    auto* view = scene->GetMainWindow()->GetMainViewPoint();
    Require(view->SubMessage(&capture));
    view->BeginCapture();
    QElapsedTimer deadline;
    deadline.start();
    while(!capture.presented.load() && deadline.elapsed() < 30000)
    {
        view->BeginCapture(); // An idempotent Begin must not starve the mailbox.
        if(retryRun) scene->Run();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(10);
    }
    view->EndCapture();
    Require(view->UnSubMessage(&capture));
    Require(capture.presented.load());
    Require(capture.offUi);
    Require(expectedPixels.isEmpty() || capture.pixels == expectedPixels);
}
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    Require(CheckPC(argv));
    auto window = TestWindow::create(); // No native window or Vulkan surface.
    const Qt::MouseButton buttons[] = {Qt::LeftButton, Qt::MiddleButton, Qt::RightButton};
    const MouseButtonMask masks[] = {LEFT_MOUSE_BUTTON, MIDDLE_MOUSE_BUTTON, RIGHT_MOUSE_BUTTON};
    for(int index = 0; index != 3; ++index)
    {
        for(int kind = 0; kind != 4; ++kind)
        {
            int notifications = 0, events = 0;
            const auto held = kind == 2 ? Qt::MouseButtons(Qt::NoButton) : Qt::MouseButtons(buttons[index]);
            HostMouseInput::Dispatch(window.get(), held, buttons[index], -12, 34, kind,
                [&](MouseButtonMask mask, int x, int y, int type)
                {
                    ++notifications;
                    Require(mask == masks[index] && x == -12 && y == 34 && type == kind);
                },
                [&](vsg::ref_ptr<vsg::UIEvent> event)
                {
                    ++events;
                    auto* pointer = dynamic_cast<vsg::PointerEvent*>(event.get());
                    Require(pointer && pointer->x == -12 && pointer->y == 34);
                    Require(pointer->mask == HostMouseInput::ToVsgButtons(held));
                    if(kind == 0) Require(dynamic_cast<vsg::MoveEvent*>(event.get()));
                    else if(kind == 2)
                    {
                        auto* release = dynamic_cast<vsg::ButtonReleaseEvent*>(event.get());
                        Require(release && release->button == index + 1);
                    }
                    else
                    {
                        auto* press = dynamic_cast<vsg::ButtonPressEvent*>(event.get());
                        Require(press && press->button == index + 1);
                    }
                });
            Require(notifications == 1 && events == 1);
        }
    }
    // Release right while left and middle remain held: released identity and
    // current held set have deliberately different meanings.
    const auto held = Qt::LeftButton | Qt::MiddleButton;
    HostMouseInput::Dispatch(window.get(), held, Qt::RightButton, 1, 2, 2,
        [](MouseButtonMask mask, int, int, int) { Require(mask == RIGHT_MOUSE_BUTTON); },
        [](vsg::ref_ptr<vsg::UIEvent> event)
        {
            auto* release = dynamic_cast<vsg::ButtonReleaseEvent*>(event.get());
            Require(release && release->button == 3);
            Require(release->mask == (vsg::BUTTON_MASK_1 | vsg::BUTTON_MASK_2));
        });
    Require(HostMouseInput::ToMask(held | Qt::RightButton) ==
            (LEFT_MOUSE_BUTTON | MIDDLE_MOUSE_BUTTON | RIGHT_MOUSE_BUTTON));
#ifdef _WIN32
    const UINT messages[][3] = {
        {WM_LBUTTONDOWN, WM_LBUTTONUP, WM_LBUTTONDBLCLK},
        {WM_MBUTTONDOWN, WM_MBUTTONUP, WM_MBUTTONDBLCLK},
        {WM_RBUTTONDOWN, WM_RBUTTONUP, WM_RBUTTONDBLCLK}};
    for(int i = 0; i != 3; ++i)
        for(auto message : messages[i]) Require(HostMouseInput::NativeButton(message) == buttons[i]);
    Require(HostMouseInput::NativeButtons(MK_LBUTTON | MK_MBUTTON | MK_RBUTTON) ==
            (held | Qt::RightButton));
    Require(HostMouseInput::NativeButtons(0) == Qt::NoButton);
    Require(HostMouseInput::NativeButton(WM_MOUSEMOVE) == Qt::NoButton);
#endif
    {
        QQuickWindow quick;
        quick.resize(320, 240);
        {
            QtOsgItem item;
            item.setFrameRate(23);
            Require(!item.sceneGraph());
            item.setSize(QSizeF(320, 240));
            item.setParentItem(quick.contentItem());
            Require(item.sceneGraph());
            auto* host = item.sceneGraph()->GetMainWindow();
            Require(host && host->GetFrameRate() == 23);
            item.setFrameRate(41);
            Require(host->GetFrameRate() == 41);
            item.setFrameRate(0);
            Require(host->GetFrameRate() == 60);
            item.setFrameRate(-7);
            Require(host->GetFrameRate() == 60);
#ifdef _WIN32
            struct Observer : IWindowMessageObserver
            {
                int doubles = 0, releases = 0;
                MouseButtonMask last = UNKNOWN_BUTTON;
                void MouseDblClick(MouseButtonMask mask, int, int) override { ++doubles; last = mask; }
                void MouseUp(MouseButtonMask mask, int, int) override { ++releases; last = mask; }
            } observer;
            Require(host->SubMessage(&observer));
            const auto hwnd = reinterpret_cast<HWND>(host->ToWindow()->winId());
            Require(IsWindow(hwnd));
            const WPARAM nativeHeld[] = {MK_LBUTTON, MK_MBUTTON, MK_RBUTTON};
            for(int i = 0; i != 3; ++i)
            {
                SendMessageW(hwnd, messages[i][2], nativeHeld[i], MAKELPARAM(12, 34));
                Require(observer.doubles == i + 1 && observer.last == masks[i]);
                SendMessageW(hwnd, messages[i][1], 0, MAKELPARAM(12, 34));
                Require(observer.releases == i + 1 && observer.last == masks[i]);
            }
            Require(host->UnSubMessage(&observer));
#endif
        } // QtOsgItem deletes its running scene before the QQuickWindow.
        QCoreApplication::processEvents();
    }
    CloseSceneCore();
    if(qEnvironmentVariableIntValue("VMAP_TEST_SCENE_LIFECYCLE") == 1)
    {
        // Opt-in integration path uses the real Qt native surface, Vulkan
        // renderer and post-present capture callback, never a mocked renderer.
        QQuickWindow quick;
        quick.resize(320, 240);
        quick.show();
        QtOsgItem item;
        item.setSize(QSizeF(320, 240));
        qputenv("VMAP_TEST_RENDER_INIT_FAIL_ONCE", "1");
        item.setParentItem(quick.contentItem());
        Require(item.sceneGraph());
        WaitForPresentedFrame(item.sceneGraph(), true);
        qunsetenv("VMAP_TEST_RENDER_INIT_FAIL_ONCE");
        // End and Begin may both happen between render ticks. The first image
        // in the new session must use the resized host, not the old mailbox.
        item.setSize(QSizeF(384, 256));
        auto* captureWindow = item.sceneGraph()->GetMainWindow()->ToWindow();
        const QSize pixels(qRound(captureWindow->width() * captureWindow->devicePixelRatio()),
                           qRound(captureWindow->height() * captureWindow->devicePixelRatio()));
        WaitForPresentedFrame(item.sceneGraph(), false, pixels);
        CloseSceneCore(); // Manager cleanup must invalidate the live QML borrower.
        Require(!item.sceneGraph());
        item.setSize(QSizeF(300, 200));
        item.setFrameRate(30);
        QCoreApplication::processEvents();
        Require(!item.sceneGraph()); // Teardown events cannot recreate the core.
        CloseSceneCore();

        // A new item may deliberately recreate the core in this same process.
        QtOsgItem recreated;
        recreated.setSize(QSizeF(320, 240));
        recreated.setParentItem(quick.contentItem());
        Require(recreated.sceneGraph());
        WaitForPresentedFrame(recreated.sceneGraph());
        auto* manager = GetSceneCore()->GetSceneGraphManager();
        auto* scene = recreated.sceneGraph();
        Require(manager->DeleteSceneGraph(scene) && !scene && !recreated.sceneGraph());
        CloseSceneCore();

        manager = GetSceneCore()->GetSceneGraphManager();
        scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
        Require(scene);
        {
            QWidget widgetHost;
            auto* container = scene->GetMainWindow()->ToWidget();
            Require(container);
            container->setParent(&widgetHost);
            container->resize(640, 480);
            container->show();
            widgetHost.resize(640, 480);
            widgetHost.show();
            scene->Run();
            WaitForPresentedFrame(scene);
        } // QWidget deletes the native host before the manager deletes its scene.
        Require(manager->DeleteSceneGraph(scene) && !scene);
        CloseSceneCore();
    }
    CloseSceneCore();
    std::cout << "Host input conversion, dispatch and enabled lifecycle checks passed\n";
}

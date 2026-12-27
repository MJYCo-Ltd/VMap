#include "HostMouseInput.h"
#include "HudNodes.h"
#include "SatelliteNodes.h"
#include <Plot/IPlot.h>
#include <barrier>
#include <type_traits>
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

void CheckHudAndSatelliteState()
{
    static_assert(!std::is_reference_v<decltype(std::declval<IHudText>().Text())>);
    static_assert(!std::is_reference_v<decltype(std::declval<ISatellite>().GetSatelliteWgs84PV())>);
    auto* manager = GetSceneCore()->GetSceneGraphManager();
    auto* scene = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    auto* foreign = manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    Require(scene && foreign);
    {
        auto* view = scene->GetMainWindow()->GetMainViewPoint();
        auto make = [&]<typename T>(const char* type) -> T&
        {
            auto* node = dynamic_cast<T*>(scene->GetPlot()->CreateSceneNode(type));
            Require(node);
            return *node;
        };
        // Concurrent first access must publish exactly one HUD instance.
        std::barrier ready(3);
        IViewHud *first{}, *second{};
        std::thread left([&] { ready.arrive_and_wait(); first = view->GetHud(); });
        std::thread right([&] { ready.arrive_and_wait(); second = view->GetHud(); });
        ready.arrive_and_wait(); left.join(); right.join();
        Require(first == second && first == view->GetHud());
        auto* hud = static_cast<CViewHud*>(first);
        auto& outer = make.template operator()<IHudLayout>("IHudLayout");
        auto& inner = make.template operator()<IHudLayout>("IHudLayout");
        auto& shared = make.template operator()<IHudLayout>("IHudLayout");
        auto* foreignLayout = dynamic_cast<IHudLayout*>(foreign->GetPlot()->CreateSceneNode("IHudLayout"));
        Require(foreignLayout);
        auto& button = make.template operator()<IHudButton>("IHudButton");
        auto& hidden = make.template operator()<IHudButton>("IHudButton");
        button.SetText("nested");
        outer.SetLayoutType(IHudLayout::LAYOUT_VERTICAL);
        inner.SetLayoutType(IHudLayout::LAYOUT_HORIZONTAL);
        Require(!outer.AddHudNode(&outer));
        Require(!outer.AddHudNode(foreignLayout) && !hud->AddHudNode(foreignLayout));
        Require(outer.AddHudNode(&inner) && !outer.AddHudNode(&inner));
        Require(!inner.AddHudNode(&outer));
        Require(inner.AddHudNode(&button));
        Require(shared.AddHudNode(&button)); // Shared subtrees are valid.
        Require(inner.AddHudNode(&hidden));
        hidden.SetVisible(false);
        Require(hud->AddHudNode(&outer) && !hud->AddHudNode(&outer));
        auto tree = SnapshotHud(hud, 320, 240);
        Require(tree.size() == 1 && tree[0].children.size() == 1);
        const auto nested = tree[0].children[0].children[0].box;
        Require(tree[0].children[0].box.w == nested.w + 12.0f);
        struct Click : IHudButtonObserver
        {
            int clicks{};
            IHudLayout* owner{};
            void ButtonOnClick(const IHudButton* node) override
            {
                ++clicks;
                // User callbacks may mutate the tree after hit testing.
                Require(owner->RemoveHudNode(const_cast<IHudButton*>(node)));
            }
        } observer;
        observer.owner = &inner;
        Require(button.SubObserver(&observer));
        const int x = int(nested.x + nested.w * 0.5f);
        const int y = 240 - int(nested.y + nested.h * 0.5f);
        Require(hud->HandleClick(x, y, 320, 240) && observer.clicks == 1 && hud->CurrentHaveSelect());
        Require(inner.AddHudNode(&button));
        outer.SetVisible(false);
        Require(!hud->HandleClick(x, y, 320, 240) && observer.clicks == 1 && !hud->CurrentHaveSelect());
        outer.SetVisible(true);
        hud->SetVisible(false);
        Require(!hud->HandleClick(x, y, 320, 240) && observer.clicks == 1);
        hud->SetVisible(true);
        Require(button.UnSubObserver(&observer));
        // Capture retains copies, not references into mutable properties.
        const auto oldText = button.Text();
        button.SetText("changed");
        Require(oldText == "nested");
        for(int repeat = 0; repeat != 16; ++repeat)
        {
            auto& a = make.template operator()<IHudLayout>("IHudLayout");
            auto& b = make.template operator()<IHudLayout>("IHudLayout");
            std::barrier start(3);
            bool ab{}, ba{};
            std::thread t1([&] { start.arrive_and_wait(); ab = a.AddHudNode(&b); });
            std::thread t2([&] { start.arrive_and_wait(); ba = b.AddHudNode(&a); });
            start.arrive_and_wait(); t1.join(); t2.join();
            Require(ab != ba);
        }
        button.SetFontSize(0);
        const auto baseline = CHudNodeBase::Snapshot(&button).revision;
        std::atomic<bool> done{false};
        std::thread writer([&]
        {
            for(int i = 1; i <= 1000; ++i) button.SetFontSize(i);
            done = true;
        });
        do
        {
            const auto state = CHudNodeBase::Snapshot(&button);
            Require(state.fontSize == int(state.revision - baseline));
            Require(button.Text() == "changed");
        } while(!done.load());
        writer.join();
        Require(button.FontSize() == 1000);
        hud->Clear();

        auto& satellite = make.template operator()<ISatellite>("ISatellite");
        auto* impl = dynamic_cast<CSatelliteImpl*>(&satellite);
        Require(impl);
        satellite.SetECFOribit({Math::CVector(1.0, 2.0, 3.0, 0.0, 0.0, 0.0)});
        const auto pv = satellite.GetSatelliteWgs84PV();
        auto original = impl->Snapshot();
        satellite.SetECFOribit({Math::CVector(4.0, 5.0, 6.0, 0.0, 0.0, 0.0)});
        Require(pv(0) == 1.0 && original.orbitPoints->front().x == 1.0);
        SceneAttitude attitude;
        attitude.dYaw = 12.0;
        satellite.SetAttitude(attitude);
        satellite.SetSensorAttitude(7, attitude);
        const auto retained = satellite.GetAttitude();
        const auto sensor = satellite.GetSensorAttitude(7);
        attitude.dYaw = 24.0;
        satellite.SetAttitude(attitude);
        satellite.SetSensorAttitude(7, attitude);
        Require(retained.dYaw == 12.0 && sensor.dYaw == 12.0);
        satellite.SetFont(0, SceneColor(0, 0, 0, 1), SceneColor(0, 0, 0, 1));
        const auto version = impl->Snapshot().revision;
        done = false;
        std::thread satelliteWriter([&]
        {
            for(int i = 1; i <= 1000; ++i)
                satellite.SetFont(i, SceneColor(float(i), 0, 0, 1), SceneColor(0, float(i), 0, 1));
            done = true;
        });
        do
        {
            const auto state = impl->Snapshot();
            Require(state.fontSize == int(state.revision - version));
            Require(state.fontFill.fR == float(state.fontSize) && state.fontOut.fG == float(state.fontSize));
            Require(state.orbitPoints == impl->Snapshot().orbitPoints);
        } while(!done.load());
        satelliteWriter.join();
        const std::string longName(4096, 'n'), longPath(4096, 'p');
        satellite.SetName(longName);
        satellite.SetModelPath(longPath);
        done = false;
        std::thread properties([&]
        {
            for(int i = 0; i != 400; ++i)
            {
                satellite.SetName(i % 2 ? longName : "short");
                satellite.SetModelPath(i % 2 ? longPath : "model");
                satellite.SetOribitColor(SceneColor(float(i), 0, 0, 1));
                satellite.UpdateData(double(i));
            }
            done = true;
        });
        do
        {
            const auto state = impl->Snapshot();
            Require(state.name == longName || state.name == "short");
            Require(state.modelPath == longPath || state.modelPath == "model");
            Require(state.hasPosition && state.position.x == 4.0);
        } while(!done.load());
        properties.join();
        SatelliteFrameSnapshots frame;
        const auto& state = frame.State(impl);
        const auto revision = state.revision;
        satellite.SetName("next frame");
        Require(frame.State(impl).revision == revision);
        Require(impl->Snapshot().revision > revision);
        frame.clear();
        Require(frame.State(impl).name == "next frame");
    }
    Require(manager->DeleteSceneGraph(foreign) && !foreign);
    Require(manager->DeleteSceneGraph(scene) && !scene);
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
    CheckHudAndSatelliteState();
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

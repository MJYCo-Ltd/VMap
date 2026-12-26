#include "HostMouseInput.h"
#include <Qml/QtOsgItem.h>
#include <ISceneCore.h>
#include <QApplication>
#include <QQuickWindow>
#include <QWindow>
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
    CloseSceneCore();    std::cout << "Host input conversion and dispatch passed\n";
}

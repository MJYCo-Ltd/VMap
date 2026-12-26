#ifndef VMAP_HOST_MOUSE_INPUT_H
#define VMAP_HOST_MOUSE_INPUT_H

#include <SceneGraph/IWindow.h>
#include <Qt>
#include <vsg/ui/PointerEvent.h>
#ifdef _WIN32
#include <windows.h>
#endif

// Internal host adapter: button is the changed button; buttons is the held set.
namespace HostMouseInput
{
inline MouseButtonMask ToMask(Qt::MouseButtons buttons)
{
    int mask = UNKNOWN_BUTTON;
    if(buttons & Qt::LeftButton) mask |= LEFT_MOUSE_BUTTON;
    if(buttons & Qt::MiddleButton) mask |= MIDDLE_MOUSE_BUTTON;
    if(buttons & Qt::RightButton) mask |= RIGHT_MOUSE_BUTTON;
    return static_cast<MouseButtonMask>(mask);
}

inline vsg::ButtonMask ToVsgButtons(Qt::MouseButtons buttons)
{
    uint16_t mask = 0;
    if(buttons & Qt::LeftButton) mask |= vsg::BUTTON_MASK_1;
    if(buttons & Qt::MiddleButton) mask |= vsg::BUTTON_MASK_2;
    if(buttons & Qt::RightButton) mask |= vsg::BUTTON_MASK_3;
    return static_cast<vsg::ButtonMask>(mask);
}

inline uint32_t ToVsgButton(Qt::MouseButton button)
{
    if(button == Qt::LeftButton) return 1;
    if(button == Qt::MiddleButton) return 2;
    if(button == Qt::RightButton) return 3;
    return 0;
}

#ifdef _WIN32
inline Qt::MouseButtons NativeButtons(WPARAM buttons)
{
    Qt::MouseButtons result = Qt::NoButton;
    if(buttons & MK_LBUTTON) result |= Qt::LeftButton;
    if(buttons & MK_MBUTTON) result |= Qt::MiddleButton;
    if(buttons & MK_RBUTTON) result |= Qt::RightButton;
    return result;
}

inline Qt::MouseButton NativeButton(UINT message)
{
    switch(message)
    {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK: return Qt::LeftButton;
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK: return Qt::MiddleButton;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK: return Qt::RightButton;
    default: return Qt::NoButton;
    }
}
#endif

template<class Notify, class Push>
void Dispatch(vsg::Window* window, Qt::MouseButtons buttons, Qt::MouseButton button,
              int x, int y, int kind, Notify notify, Push push)
{
    notify(ToMask(kind == 0 ? buttons : Qt::MouseButtons(button)), x, y, kind);
    if(!window) return;
    const auto mask = ToVsgButtons(buttons);
    const auto time = vsg::clock::now();
    if(kind == 0) push(vsg::MoveEvent::create(window, time, x, y, mask));
    else if(kind == 1 || kind == 3)
        push(vsg::ButtonPressEvent::create(window, time, x, y, mask, ToVsgButton(button)));
    else if(kind == 2)
        push(vsg::ButtonReleaseEvent::create(window, time, x, y, mask, ToVsgButton(button)));
}
}
#endif

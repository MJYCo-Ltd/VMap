#include "QtWindow.h"
#include "QtSceneGraph.h"
#include "QtViewPort.h"
#include "QtRender.h"
#include "MapImpl.h"
#include "Tool.h"
#include "HudNodes.h"

#include <QMouseEvent>
#include <QWheelEvent>
#include <QKeyEvent>
#include <QExposeEvent>
#include <QResizeEvent>
#include <QPlatformSurfaceEvent>
#include <QCoreApplication>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vsg/app/WindowTraits.h>
#include <vsg/ui/PointerEvent.h>
#include <vsg/ui/KeyEvent.h>
#include <vsg/ui/ScrollWheelEvent.h>
#ifdef _WIN32
#include <windows.h>
#include <windowsx.h>
#endif

static vsg::ButtonMask ToVsgButtons(Qt::MouseButtons buttons)
{
    uint16_t mask = 0;
    if(buttons & Qt::LeftButton) mask |= vsg::BUTTON_MASK_1;
    if(buttons & Qt::MiddleButton) mask |= vsg::BUTTON_MASK_2;
    if(buttons & Qt::RightButton) mask |= vsg::BUTTON_MASK_3;
    return static_cast<vsg::ButtonMask>(mask);
}

static void PushPointer(QtRender* render, vsg::ref_ptr<vsg::UIEvent> event)
{
    if(render && event)
    {
        render->PushEvent(std::move(event));
    }
}

static MouseButtonMask ToMask(Qt::MouseButtons buttons)
{
    MouseButtonMask mask = UNKNOWN_BUTTON;
    if(buttons & Qt::LeftButton) mask = static_cast<MouseButtonMask>(mask | LEFT_MOUSE_BUTTON);
    if(buttons & Qt::MiddleButton) mask = static_cast<MouseButtonMask>(mask | MIDDLE_MOUSE_BUTTON);
    if(buttons & Qt::RightButton) mask = static_cast<MouseButtonMask>(mask | RIGHT_MOUSE_BUTTON);
    return mask;
}

VsgQtWindow::VsgQtWindow(QtSceneGraph* scene):
    m_scene(scene)
{
    setSurfaceType(QSurface::VulkanSurface);
}

void VsgQtWindow::exposeEvent(QExposeEvent*)
{
    if(isExposed())
    {
        emit initialized();
    }
}

void VsgQtWindow::resizeEvent(QResizeEvent* event)
{
    QWindow::resizeEvent(event);
    if(m_render)
    {
        const qreal ratio = devicePixelRatio();
        const int pixelWidth = std::max(1, static_cast<int>(std::lround(event->size().width() * ratio)));
        const int pixelHeight = std::max(1, static_cast<int>(std::lround(event->size().height() * ratio)));
        m_render->RequestResize(pixelWidth, pixelHeight);
    }
}

void VsgQtWindow::mousePressEvent(QMouseEvent* event)
{
#ifndef _WIN32
    if(m_scene && m_scene->mainQtWindow())
    {
        auto* window = m_scene->mainQtWindow();
        window->NotifyMouse(ToMask(event->buttons()), event->pos().x(), event->pos().y(), 1);
        if(window->graphicsWindow())
        {
            PushPointer(m_render, vsg::ButtonPressEvent::create(window->graphicsWindow(), vsg::clock::now(),
                event->pos().x(), event->pos().y(), ToVsgButtons(event->buttons()), 1));
        }
    }
#else
    Q_UNUSED(event);
#endif
}

void VsgQtWindow::mouseReleaseEvent(QMouseEvent* event)
{
#ifndef _WIN32
    if(m_scene && m_scene->mainQtWindow())
    {
        auto* window = m_scene->mainQtWindow();
        window->NotifyMouse(ToMask(event->buttons()), event->pos().x(), event->pos().y(), 2);
        if(window->graphicsWindow())
        {
            PushPointer(m_render, vsg::ButtonReleaseEvent::create(window->graphicsWindow(), vsg::clock::now(),
                event->pos().x(), event->pos().y(), ToVsgButtons(event->buttons()), 1));
        }
    }
#else
    Q_UNUSED(event);
#endif
}

void VsgQtWindow::mouseMoveEvent(QMouseEvent* event)
{
#ifndef _WIN32
    if(m_scene && m_scene->mainQtWindow())
    {
        auto* window = m_scene->mainQtWindow();
        window->NotifyMouse(ToMask(event->buttons()), event->pos().x(), event->pos().y(), 0);
        if(window->graphicsWindow())
        {
            PushPointer(m_render, vsg::MoveEvent::create(window->graphicsWindow(), vsg::clock::now(),
                event->pos().x(), event->pos().y(), ToVsgButtons(event->buttons())));
        }
    }
#else
    Q_UNUSED(event);
#endif
}

void VsgQtWindow::mouseDoubleClickEvent(QMouseEvent* event)
{
#ifndef _WIN32
    if(m_scene && m_scene->mainQtWindow())
    {
        m_scene->mainQtWindow()->NotifyMouse(ToMask(event->buttons()), event->pos().x(), event->pos().y(), 3);
    }
#else
    Q_UNUSED(event);
#endif
}

void VsgQtWindow::wheelEvent(QWheelEvent* event)
{
#ifndef _WIN32
    if(m_scene && m_scene->mainQtWindow() && m_scene->mainQtWindow()->graphicsWindow())
    {
        const auto delta = event->angleDelta();
        const vsg::vec3 motion(0.0f, delta.y() > 0 ? 1.0f : -1.0f, 0.0f);
        PushPointer(m_render,
                    vsg::ScrollWheelEvent::create(m_scene->mainQtWindow()->graphicsWindow(), vsg::clock::now(), motion));
    }
#else
    Q_UNUSED(event);
#endif
}

void VsgQtWindow::keyPressEvent(QKeyEvent* event)
{
    if(!m_scene || !m_scene->mainQtWindow()) return;
    const int key = event->key();
    // 观察者在 QtWindow 中派发
    Q_UNUSED(key);
}

void VsgQtWindow::keyReleaseEvent(QKeyEvent*)
{
}

QtWindow::QtWindow(QtSceneGraph* scene):
    m_scene(scene)
{
    m_window = new VsgQtWindow(scene);
    m_window->installEventFilter(this);
    m_window->resize(1280, 720);
    m_mainView = new QtViewPort(m_scene);
    m_mainView->SetSurfaceSize(1280, 720);
}

QtWindow::~QtWindow()
{
    ReleaseNativeSurface();
    if(m_window)
    {
        // QtSceneGraph has already deleted its renderer on this path. Do not
        // dispatch resize/input events through the scene while Qt tears down.
        m_window->m_scene = nullptr;
    }
    delete m_container.data();
    delete m_mainView;
    m_mainView = nullptr;
    if(m_window)
    {
        delete m_window.data();
    }
}

void QtWindow::SetFrameRate(int fps)
{
    m_fps = fps > 0 ? fps : 60;
}

IViewPort* QtWindow::GetMainViewPoint()
{
    return m_mainView;
}

IViewPort* QtWindow::CreateViewPoint()
{
    return m_mainView;
}

bool QtWindow::DeleteViewPoint(IViewPort*&)
{
    return false;
}

QWidget* QtWindow::ToWidget()
{
    if(!m_window)
    {
        return nullptr;
    }
    if(!m_container)
    {
        m_window->create();
        m_container = QWidget::createWindowContainer(m_window);
        m_container->setMinimumSize(640, 480);
        m_container->setMouseTracking(true);
        m_container->setFocusPolicy(Qt::StrongFocus);
        m_container->installEventFilter(this);
        m_window->requestActivate();
    }
    EnsureVsgWindow();
#ifdef _WIN32
    InstallNativeHook();
#endif
    return m_container;
}

QWindow* QtWindow::ToWindow()
{
    if(!m_window)
    {
        return nullptr;
    }
    m_window->create();
    EnsureVsgWindow();
#ifdef _WIN32
    InstallNativeHook();
#endif
    return m_window;
}

bool QtWindow::SubMessage(IWindowMessageObserver* observer)
{
    return m_observers.Add(observer, false);
}

bool QtWindow::UnSubMessage(IWindowMessageObserver* observer)
{
    return m_observers.Remove(observer);
}

bool QtWindow::eventFilter(QObject* watched, QEvent* event)
{
    if(watched == m_window && event->type() == QEvent::PlatformSurface &&
       static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed)
    {
        // This arrives before Qt destroys the native surface, including when a
        // parent owns the QML child window or the widget window container.
        ReleaseNativeSurface();
    }
#ifndef _WIN32
    if(watched == m_container || watched == m_window)
    {
        if(event->type() == QEvent::MouseMove || event->type() == QEvent::MouseButtonPress ||
           event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::MouseButtonDblClick)
        {
            auto* mouse = static_cast<QMouseEvent*>(event);
            int kind = 0;
            if(event->type() == QEvent::MouseButtonPress) kind = 1;
            else if(event->type() == QEvent::MouseButtonRelease) kind = 2;
            else if(event->type() == QEvent::MouseButtonDblClick) kind = 3;
            NotifyMouse(ToMask(mouse->buttons()), mouse->pos().x(), mouse->pos().y(), kind);
        }
    }
#else
    Q_UNUSED(watched);
    Q_UNUSED(event);
#endif
    return QObject::eventFilter(watched, event);
}

void QtWindow::NotifyMouse(MouseButtonMask mask, int x, int y, int kind)
{
    m_observers.Notify([&](IWindowMessageObserver* observer)
    {
        if(kind == 0) observer->MouseMove(mask, x, y);
        else if(kind == 1) observer->MouseDown(mask, x, y);
        else if(kind == 2) observer->MouseUp(mask, x, y);
        else observer->MouseDblClick(mask, x, y);
    });
    if(m_scene && m_scene->mapImpl())
    {
        if(kind == 0) m_scene->mapImpl()->HandleMouseMove(x, y);
        else if(kind == 1) m_scene->mapImpl()->HandleMouseDown(mask, x, y);
        else if(kind == 3) m_scene->mapImpl()->HandleMouseDblClick(mask, x, y);
    }
    bool hudConsumed = false;
    if(m_mainView && (kind == 1 || kind == 3) && (mask & LEFT_MOUSE_BUTTON))
    {
        hudConsumed = m_mainView->HandleHudClick(x, y);
    }
    if(!hudConsumed && m_scene && (kind == 1 || kind == 3) && (mask & LEFT_MOUSE_BUTTON))
    {
        if(auto* tool = dynamic_cast<CTool*>(m_scene->GetTool()))
        {
            tool->HandlePick(x, y, kind == 3 ? 2u : 1u);
        }
    }
}

bool QtWindow::NativePixelSize(int& width, int& height) const
{
#ifdef _WIN32
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd);
    if(!hwnd && m_window)
    {
        hwnd = reinterpret_cast<HWND>(m_window->winId());
    }
    RECT rect{};
    if(hwnd && GetClientRect(hwnd, &rect))
    {
        width = std::max(1, static_cast<int>(rect.right - rect.left));
        height = std::max(1, static_cast<int>(rect.bottom - rect.top));
        return true;
    }
#endif
    if(!m_window)
    {
        return false;
    }
    const qreal ratio = m_window->devicePixelRatio();
    width = std::max(1, static_cast<int>(std::lround(m_window->width() * ratio)));
    height = std::max(1, static_cast<int>(std::lround(m_window->height() * ratio)));
    return true;
}

void QtWindow::EnsureVsgWindow()
{
    if(m_scene)
    {
        m_render = m_scene->render();
        if(m_window)
        {
            m_window->m_render = m_render;
        }
    }
    if(m_graphics || !m_window)
    {
        return;
    }
    m_window->create();
    auto traits = vsg::WindowTraits::create();
    traits->windowTitle = "VMap";
    traits->width = static_cast<uint32_t>(std::max(1, m_window->width()));
    traits->height = static_cast<uint32_t>(std::max(1, m_window->height()));
    traits->swapchainPreferences.surfaceFormat = {VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    traits->nativeWindow = reinterpret_cast<HWND>(m_window->winId());
    m_graphics = vsg::Window::create(traits);
#ifdef _WIN32
    InstallNativeHook();
#endif
    if(!m_mainView)
    {
        m_mainView = new QtViewPort(m_scene);
    }
    m_mainView->SetSurfaceSize(m_window->width(), m_window->height());
}

void QtWindow::ReleaseNativeSurface()
{
    // The guarded renderer may already have been deleted by QtSceneGraph.
    // Stop joins its worker before any native handle or QWindow can disappear.
    if(m_render)
    {
        m_render->Stop();
    }
#ifdef _WIN32
    RemoveNativeHook();
#endif
    if(m_graphics)
    {
        // Qt owns the native window. Detach it before releasing VSG's wrapper
        // so its destructor cannot destroy Qt's HWND a second time.
        m_graphics->releaseWindow();
    }
    m_graphics = {};
}

#ifdef _WIN32
namespace
{
std::unordered_map<HWND, QtWindow*> g_nativeWindows;

MouseButtonMask NativeButtons(WPARAM wParam)
{
    MouseButtonMask mask = UNKNOWN_BUTTON;
    if(wParam & MK_LBUTTON) mask = static_cast<MouseButtonMask>(mask | LEFT_MOUSE_BUTTON);
    if(wParam & MK_MBUTTON) mask = static_cast<MouseButtonMask>(mask | MIDDLE_MOUSE_BUTTON);
    if(wParam & MK_RBUTTON) mask = static_cast<MouseButtonMask>(mask | RIGHT_MOUSE_BUTTON);
    return mask;
}

vsg::ButtonMask NativeVsgButtons(WPARAM wParam)
{
    uint16_t mask = 0;
    if(wParam & MK_LBUTTON) mask |= vsg::BUTTON_MASK_1;
    if(wParam & MK_MBUTTON) mask |= vsg::BUTTON_MASK_2;
    if(wParam & MK_RBUTTON) mask |= vsg::BUTTON_MASK_3;
    return static_cast<vsg::ButtonMask>(mask);
}

LRESULT CALLBACK VMapWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    // Teardown handling can remove the hook and its property. Preserve Qt's
    // procedure so this final native message still reaches the original owner.
    WNDPROC oldProc = reinterpret_cast<WNDPROC>(GetPropW(hwnd, L"VMapOldProc"));
    auto it = g_nativeWindows.find(hwnd);
    if(it != g_nativeWindows.end() && it->second)
    {
        it->second->HandleNativeMessage(msg, static_cast<unsigned long long>(wParam), static_cast<long long>(lParam));
    }
    if(oldProc)
    {
        return CallWindowProcW(oldProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
}

void QtWindow::InstallNativeHook()
{
    if(!m_window)
    {
        return;
    }
    HWND hwnd = reinterpret_cast<HWND>(m_window->winId());
    if(!hwnd)
    {
        return;
    }
    if(m_hwnd == hwnd && m_oldProc)
    {
        return;
    }
    RemoveNativeHook();
    m_hwnd = hwnd;
    g_nativeWindows[hwnd] = this;
    m_oldProc = reinterpret_cast<void*>(SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(VMapWindowProc)));
    SetPropW(hwnd, L"VMapOldProc", reinterpret_cast<HANDLE>(m_oldProc));
}

void QtWindow::RemoveNativeHook()
{
    HWND hwnd = reinterpret_cast<HWND>(m_hwnd);
    if(hwnd)
    {
        if(m_oldProc && IsWindow(hwnd))
        {
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(m_oldProc));
            RemovePropW(hwnd, L"VMapOldProc");
        }
        g_nativeWindows.erase(hwnd);
    }
    m_hwnd = nullptr;
    m_oldProc = nullptr;
}

void QtWindow::HandleNativeMessage(unsigned int msg, unsigned long long wParam, long long lParam)
{
    const WPARAM wp = static_cast<WPARAM>(wParam);
    const LPARAM lp = static_cast<LPARAM>(lParam);
    int x = GET_X_LPARAM(lp);
    int y = GET_Y_LPARAM(lp);
    int kind = -1;
    switch(msg)
    {
    case WM_DESTROY:
    case WM_NCDESTROY:
        ReleaseNativeSurface();
        return;
    case WM_MOUSEMOVE:
        kind = 0;
        break;
    case WM_LBUTTONDOWN:
    case WM_MBUTTONDOWN:
    case WM_RBUTTONDOWN:
        kind = 1;
        break;
    case WM_LBUTTONUP:
    case WM_MBUTTONUP:
    case WM_RBUTTONUP:
        kind = 2;
        break;
    case WM_LBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
        kind = 3;
        break;
    case WM_SIZE:
        if(m_render)
        {
            RECT rect{};
            HWND hwnd = reinterpret_cast<HWND>(m_hwnd);
            if(hwnd && GetClientRect(hwnd, &rect))
            {
                m_render->RequestResize(std::max(1, static_cast<int>(rect.right - rect.left)),
                                                 std::max(1, static_cast<int>(rect.bottom - rect.top)));
            }
        }
        return;
    case WM_MOUSEWHEEL:
    {
        POINT pt{x, y};
        HWND hwnd = reinterpret_cast<HWND>(m_hwnd);
        if(hwnd)
        {
            ScreenToClient(hwnd, &pt);
            x = pt.x;
            y = pt.y;
        }
        if(m_graphics)
        {
            const vsg::vec3 motion(0.0f, GET_WHEEL_DELTA_WPARAM(wp) > 0 ? 1.0f : -1.0f, 0.0f);
            PushPointer(m_render, vsg::ScrollWheelEvent::create(m_graphics.get(), vsg::clock::now(), motion));
        }
        NotifyMouse(NativeButtons(wp), x, y, 0);
        return;
    }
    default:
        return;
    }

    NotifyMouse(NativeButtons(wp), x, y, kind);
    if(!m_graphics)
    {
        return;
    }
    if(kind == 0)
    {
        PushPointer(m_render, vsg::MoveEvent::create(m_graphics.get(), vsg::clock::now(), x, y, NativeVsgButtons(wp)));
    }
    else if(kind == 1 || kind == 3)
    {
        PushPointer(m_render, vsg::ButtonPressEvent::create(m_graphics.get(), vsg::clock::now(), x, y, NativeVsgButtons(wp), 1));
    }
    else if(kind == 2)
    {
        PushPointer(m_render, vsg::ButtonReleaseEvent::create(m_graphics.get(), vsg::clock::now(), x, y, NativeVsgButtons(wp), 1));
    }
}
#endif


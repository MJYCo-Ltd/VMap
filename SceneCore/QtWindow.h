#ifndef VMAP_QTWINDOW_H
#define VMAP_QTWINDOW_H

#include <SceneGraph/IWindow.h>
#include <Detail/ObserverList.h>
#include <QWindow>
#include <QWidget>
#include <QEvent>
#include <QPointer>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>
#include <vsg/app/Window.h>
#include <vsg/app/WindowTraits.h>

class QtSceneGraph;
class QtViewPort;
class QtRender;

class VsgQtWindow : public QWindow
{
    Q_OBJECT
public:
    explicit VsgQtWindow(QtSceneGraph* scene);
    QtSceneGraph* scene() const { return m_scene; }

signals:
    void initialized();

protected:
    void exposeEvent(QExposeEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;

private:
    friend class QtWindow;
    QtSceneGraph* m_scene{};
    QPointer<QtRender> m_render;
};

class QtWindow : public QObject, public IWindow
{
    Q_OBJECT
public:
    explicit QtWindow(QtSceneGraph* scene);
    ~QtWindow() override;

    void SetFrameRate(int fps) override;
    int GetFrameRate() override { return m_fps.load(std::memory_order_relaxed); }
    IViewPort* GetMainViewPoint() override;
    IViewPort* CreateViewPoint() override;
    bool DeleteViewPoint(IViewPort*& view) override;
    QWidget* ToWidget() override;
    QWindow* ToWindow() override;
    bool SubMessage(IWindowMessageObserver* observer) override;
    bool UnSubMessage(IWindowMessageObserver* observer) override;

    VsgQtWindow* vsgWindow() const { return m_window; }
    QtSceneGraph* scene() const { return m_scene; }
    QtViewPort* mainView() const { return m_mainView; }
    void HandleQtMouse(QMouseEvent* event);
    void NotifyMouse(MouseButtonMask mask, int x, int y, int kind);
    void EnsureVsgWindow();
    void ReleaseGraphicsWindow();
    void RequestCapture(std::uint64_t revision);
    bool TakeCapture(std::uint64_t revision, std::vector<unsigned char>& rgba, int& width, int& height);
    void CancelCapture();
    vsg::ref_ptr<vsg::Window> graphicsWindow() const { return m_graphics; }
    bool NativePixelSize(int& width, int& height) const;
    bool eventFilter(QObject* watched, QEvent* event) override;
#ifdef _WIN32
    void HandleNativeMessage(unsigned int msg, unsigned long long wParam, long long lParam);
    void InstallNativeHook();
    void RemoveNativeHook();
#endif

private:
    void DispatchMouse(Qt::MouseButtons buttons, Qt::MouseButton button, int x, int y, int kind);
    void ReleaseNativeSurface();
    QtSceneGraph* m_scene{};
    QPointer<VsgQtWindow> m_window;
    QPointer<QWidget> m_container;
    QPointer<QtRender> m_render;
    QtViewPort* m_mainView{};
    vsg::ref_ptr<vsg::Window> m_graphics;
    ObserverList<IWindowMessageObserver> m_observers;
    std::atomic_int m_fps{60};
    std::mutex m_captureMutex;
    std::uint64_t m_captureGeneration{0};
    std::uint64_t m_captureRevision{0};
    bool m_capturePending{false};
    std::vector<unsigned char> m_capturedRgba;
    int m_captureWidth{0};
    int m_captureHeight{0};
#ifdef _WIN32
    void* m_hwnd{};
    void* m_oldProc{};
#endif
};

#endif

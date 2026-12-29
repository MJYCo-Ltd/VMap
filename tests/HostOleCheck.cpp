#include <ISceneCore.h>
#include <SceneGraph/IWindow.h>
#include <QApplication>
#include <QSurface>
#include <QWindow>
#include <QWidget>
#include <Windows.h>
#include <objbase.h>
#include <iostream>
#include <string_view>

int main(int argc, char** argv)
{
    APTTYPE apt{}; APTTYPEQUALIFIER qualifier{};
    const auto report = [&](const char* stage) {
        apt = APTTYPE_CURRENT;
        qualifier = APTTYPEQUALIFIER_NONE;
        const HRESULT hr = CoGetApartmentType(&apt, &qualifier);
        std::cout << stage << " HRESULT=0x" << std::hex << static_cast<unsigned long>(hr)
                  << " apartment=" << std::dec << static_cast<int>(apt)
                  << " qualifier=" << static_cast<int>(qualifier)
                  << " threadid=" << GetCurrentThreadId() << '\n';
        return hr;
    };
    const HRESULT entry = report("entry");
    if (entry != CO_E_NOTINITIALIZED || argc != 2) return 1;
    const std::string_view mode(argv[1]);
    if (mode != "control" && mode != "native" && mode != "widget" &&
        mode != "widget-control") return 1;
    bool ok = true;
    {
        QApplication app(argc, argv);
        const HRESULT inside = report("QApplication");
        ok = SUCCEEDED(inside) && (apt == APTTYPE_STA || apt == APTTYPE_MAINSTA) && CheckPC(argv);
        for (int round = 0; ok && round != 2; ++round)
        {
            if (mode == "control" || mode == "widget-control")
            {
                HWND hwnd = nullptr;
                auto* window = new QWindow;
                window->setSurfaceType(QSurface::VulkanSurface);
                window->create();
                hwnd = reinterpret_cast<HWND>(window->winId());
                DWORD pid = 0;
                ok = hwnd && IsWindow(hwnd) && !IsWindowVisible(hwnd) &&
                     GetWindowThreadProcessId(hwnd, &pid) == GetCurrentThreadId() &&
                     pid == GetCurrentProcessId();
                if (mode == "widget-control")
                {
                    QWidget* container = QWidget::createWindowContainer(window);
                    ok = ok && container;
                    delete container;
                }
                else delete window;
                const bool destroyed = hwnd && !IsWindow(hwnd);
                std::cout << mode << " round=" << round << " HWND=" << hwnd
                          << " destroyed=" << destroyed << '\n';
                ok = ok && destroyed;
                continue;
            }
            auto* core = GetSceneCore();
            auto* manager = core ? core->GetSceneGraphManager() : nullptr;
            auto* scene = manager ? manager->CreateSceneGraph(ISceneGraph::SCENEGRAPH_USER) : nullptr;
            if (!scene) { if (core) CloseSceneCore(); ok = false; break; }
            auto* host = scene->GetMainWindow();
            if (mode == "widget" && !host->ToWidget()) ok = false;
            auto* window = ok ? host->ToWindow() : nullptr;
            HWND hwnd = window ? reinterpret_cast<HWND>(window->winId()) : nullptr;
            if (ok)
            {
                DWORD pid = 0;
                ok = hwnd && IsWindow(hwnd) && !IsWindowVisible(hwnd) &&
                     GetWindowThreadProcessId(hwnd, &pid) == GetCurrentThreadId() &&
                     pid == GetCurrentProcessId() &&
                     host->ToWindow() == window && reinterpret_cast<HWND>(window->winId()) == hwnd;
            }
            ok = manager->DeleteSceneGraph(scene) && !scene && ok;
            CloseSceneCore();
            const bool destroyed = hwnd && !IsWindow(hwnd);
            std::cout << mode << " round=" << round << " HWND=" << hwnd
                      << " destroyed=" << destroyed << '\n';
            ok = ok && destroyed;
        }
    }
    const HRESULT exit = report("after QApplication");
    const bool clean = exit == CO_E_NOTINITIALIZED ||
        (exit == S_OK && apt == APTTYPE_MTA && qualifier == APTTYPEQUALIFIER_IMPLICIT_MTA) ||
        ((mode == "widget" || mode == "widget-control") &&
         exit == S_OK && apt == APTTYPE_MAINSTA && qualifier == APTTYPEQUALIFIER_NONE);
    // Qt's widget container can transiently report MAINSTA while still allowing a fresh MTA init.
    const HRESULT mta = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    std::cout << "CoInitializeEx(MTA) HRESULT=0x" << std::hex
              << static_cast<unsigned long>(mta) << std::dec
              << " threadid=" << GetCurrentThreadId() << '\n';
    bool mtaState = mta == S_OK;
    if (SUCCEEDED(mta))
    {
        const HRESULT initialized = report("after MTA init");
        mtaState = mtaState && initialized == S_OK && apt == APTTYPE_MTA &&
                   qualifier == APTTYPEQUALIFIER_NONE;
        CoUninitialize();
        const HRESULT released = report("after MTA release");
        mtaState = mtaState && (released == CO_E_NOTINITIALIZED ||
            (released == S_OK && apt == APTTYPE_MTA &&
             qualifier == APTTYPEQUALIFIER_IMPLICIT_MTA));
    }
    return ok && clean && mtaState ? 0 : 1;
}

#include <ISceneCore.h>
#include <vsg/io/ObjectFactory.h>
#include <Plot/Map/IMap.h>
#include <Plot/NodeCreate.h>
#include <Plot/SceneShape/IPoint.h>
#include <Inner/IOsgSceneNode.h>
#include <SceneGraph/IViewPort.h>
#include <SceneGraph/IWindow.h>
#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QWidget>
#include <atomic>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <set>
#include <thread>

namespace
{
int RunCheckedProcess(const QString& program)
{
    // Vulkan's native callback writes directly to stdout/stderr, bypassing the
    // Qt message handler. Keep both channels until the child fully exits so
    // shutdown errors also fail a direct invocation of this check.
    QProcess process;
    process.start(program, {"--scene-child"});
    if(!process.waitForStarted(10000))
    {
        std::fprintf(stderr, "Cannot start multi-scene check: %s\n", qPrintable(process.errorString()));
        return 1;
    }
    bool validationError = false;
    QElapsedTimer deadline;
    deadline.start();
    QByteArray stdoutTail, stderrTail;
    auto consume = [&](const QByteArray& bytes, FILE* output, QByteArray& tail) {
        std::fwrite(bytes.constData(), 1, bytes.size(), output);
        std::fflush(output);
        const auto text = tail + bytes.toLower();
        validationError |= text.contains("validation error") || text.contains("error /");
        tail = text.right(128);
    };
    while(process.state() != QProcess::NotRunning)
    {
        process.waitForReadyRead(100);
        consume(process.readAllStandardOutput(), stdout, stdoutTail);
        consume(process.readAllStandardError(), stderr, stderrTail);
        if(deadline.elapsed() > 150000)
        {
            std::fprintf(stderr, "Multi-scene child timed out\n");
            process.kill();
            process.waitForFinished(5000);
            return 1;
        }
    }
    consume(process.readAllStandardOutput(), stdout, stdoutTail);
    consume(process.readAllStandardError(), stderr, stderrTail);
    const bool passed = process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0 && !validationError;
    std::fprintf(stderr, "Multi-scene rendering, replacement and shutdown: %s (child exit %d, Vulkan errors %d)\n",
                 passed ? "PASS" : "FAIL", process.exitCode(), int(validationError));
    return passed ? 0 : 1;
}

// The existing terrain diagnostic and CaptureImage are emitted by the same
// render thread. Require both so a fallback globe cannot pass this check.
thread_local bool prepared = false;
thread_local bool terrainPrepared = false;
struct BudgetProbe
{
    std::mutex mutex;
    std::set<std::thread::id> terrainPresented;
    std::set<unsigned> devices;
    bool enabled{false}, entered{false}, restored{false}, premature{false};
    unsigned initialSamples{};
    unsigned long long managed{}, pressureFrame{}, restoreFrame{};
} budgetProbe;
struct ReleaseProbe
{
    std::mutex mutex;
    std::thread::id survivor;
    bool active{false}, passed{true};
    int frames{0}, phases{0};
    std::chrono::steady_clock::time_point previous;
    std::chrono::milliseconds largestGap{0};
} releaseProbe;

std::atomic<int> sceneViewReleasedCount{0};
std::atomic<int> sceneViewAliveCount{0};

void ObserveTile(QtMsgType, const QMessageLogContext&, const QString& message)
{
    if(message == QStringLiteral("VMap scene view: released"))
        sceneViewReleasedCount.fetch_add(1, std::memory_order_relaxed);
    else if(message == QStringLiteral("VMap scene view: alive"))
        sceneViewAliveCount.fetch_add(1, std::memory_order_relaxed);
    if(budgetProbe.enabled && message.startsWith("Tianditu terrain apply:"))
        terrainPrepared = message.section("vertices ", 1).toULongLong() > 0;
    if(budgetProbe.enabled && message.startsWith("Scene GPU budget:"))
    {
        static const QRegularExpression fields(
            "^Scene GPU budget: device (\\d+) frame (\\d+) pressure ([01]) managed estimate (\\d+).* test ([01])$");
        const auto match = fields.match(message);
        std::lock_guard lock(budgetProbe.mutex);
        if(!match.hasMatch()) budgetProbe.premature = true;
        else
        {
            budgetProbe.devices.insert(match.captured(1).toUInt());
            const auto frame = match.captured(2).toULongLong();
            const bool pressure = match.captured(3) == "1", test = match.captured(5) == "1";
            if(!budgetProbe.entered && !test) ++budgetProbe.initialSamples;
            if(test && pressure && !budgetProbe.entered)
            {
                budgetProbe.entered = true;
                budgetProbe.pressureFrame = frame;
                budgetProbe.managed = match.captured(4).toULongLong();
                budgetProbe.premature |= budgetProbe.terrainPresented.size() != 2 || !budgetProbe.managed;
            }
            if(budgetProbe.entered && !test && !pressure)
            {
                budgetProbe.restored = true;
                budgetProbe.restoreFrame = frame;
            }
        }
    }
    // Direct render-thread diagnostics remain observable while the UI is
    // synchronously joining the other scene. PrintWindow/CaptureImage cannot
    // establish this: their queued UI capture does not run during Close().
    if(message.startsWith("VMap scene presented:") || message.startsWith("VMap scene release:"))
    {
        std::lock_guard lock(releaseProbe.mutex);
        const auto now = std::chrono::steady_clock::now();
        if(message.startsWith("VMap scene release: begin"))
        {
            releaseProbe.active = true;
            releaseProbe.frames = 0;
            releaseProbe.largestGap = std::chrono::milliseconds(0);
            releaseProbe.previous = now;
        }
        else if(releaseProbe.active && (message.startsWith("VMap scene release: end") ||
                                       std::this_thread::get_id() == releaseProbe.survivor))
        {
            releaseProbe.largestGap = std::max(releaseProbe.largestGap,
                std::chrono::duration_cast<std::chrono::milliseconds>(now - releaseProbe.previous));
            releaseProbe.previous = now;
            if(message.startsWith("VMap scene presented:")) ++releaseProbe.frames;
            else
            {
                releaseProbe.active = false;
                ++releaseProbe.phases;
                releaseProbe.passed = releaseProbe.passed && releaseProbe.frames >= 10 &&
                    releaseProbe.largestGap <= std::chrono::milliseconds(500);
                std::fprintf(stderr, "Slow release %s: survivor frames %d maximum gap %lld ms\n",
                    qPrintable(message), releaseProbe.frames,
                    static_cast<long long>(releaseProbe.largestGap.count()));
            }
        }
        return;
    }
    if(message.startsWith("Earth tile prepare:")) prepared = true;
    std::fprintf(stderr, "%s\n", qPrintable(message));
}

struct MapWindow : IViewPortMessageObserver
{
    ISceneGraph* scene{};
    IViewPort* view{};
    std::atomic<bool> presented{false};
    std::thread::id worker;
    double longitude{};
    bool nearTerrain{false};
    IPoint* reclaimNode{};
    std::weak_ptr<void> reclaimLifetime;
    std::atomic<bool> reclaimRequested{false};
    bool protectedDuringCallback{false};

    bool Open(ISceneGraphManager& manager, int left, double center, bool closeRange = false)
    {
        scene = manager.CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
        if(!scene || !scene->GetMap() || !scene->GetMainWindow()) return false;
        auto* host = scene->GetMainWindow();
        auto* widget = host->ToWidget();
        view = host->GetMainViewPoint();
        if(!view || !widget || !view->SubMessage(this)) return false;
        widget->setGeometry(left, 60, 640, 480);
        widget->show();
        host->SetFrameRate(30);
        scene->GetMap()->SetEarthSelfRotate(false);
        reclaimNode = PlotCreate::Node<IPoint>(scene->GetPlot(), "IPoint");
        if(!reclaimNode || !scene->GetRoot()->AddSceneNode(reclaimNode)) return false;
        reclaimNode->AddPoint(ScenePos{});
        reclaimLifetime = dynamic_cast<IOsgSceneNode*>(reclaimNode)->GetLifetime();
        Move(center, closeRange);
        scene->Run();
        return true;
    }

    void Move(double center, bool closeRange = false)
    {
        longitude = center;
        nearTerrain = closeRange;
        SceneViewPoint point{};
        point.stPos.dX = center;
        point.stPos.dY = 0;
        point.fDistance = closeRange ? 12000.f : 10000000.f;
        point.fElev = 90.f;
        view->SetViewPoint(point, 0);
    }

    void CaptureImage(const RGBAData* image) override
    {
        if(!prepared || !image || !image->unWidth || !image->unHeight || !image->unDataSize) return;
        if(nearTerrain && !terrainPrepared) return;
        // Check the actual published camera, not the requested viewpoint.
        int x = image->unWidth / 2, y = image->unHeight / 2;
        ScenePos position{};
        if(!scene->GetMap()->ConvertCoord(x, y, position, 0) ||
            !(std::abs(position.dX - longitude) < 1.0 && std::abs(position.dY) < 1.0)) return;
        view->EndCapture();
        worker = std::this_thread::get_id();
        if(reclaimRequested.exchange(false))
        {
            scene->GetRoot()->RemoveSceneNode(reclaimNode);
            scene->GetPlot()->FreeNoUseSceneNode();
            protectedDuringCallback = !reclaimLifetime.expired();
            reclaimNode = nullptr;
        }
        if(nearTerrain)
        {
            std::lock_guard lock(budgetProbe.mutex);
            budgetProbe.terrainPresented.insert(worker);
        }
        presented.store(true);
    }

    bool Close(ISceneGraphManager& manager)
    {
        return view->UnSubMessage(this) && manager.DeleteSceneGraph(scene) && !scene;
    }
};

bool Wait(MapWindow& first, MapWindow* second = nullptr)
{
    first.presented.store(false);
    first.view->BeginCapture();
    if(second)
    {
        second->presented.store(false);
        second->view->BeginCapture();
    }
    QElapsedTimer deadline;
    deadline.start();
    while(!first.presented.load() || (second && !second->presented.load()))
    {
        if(deadline.elapsed() > 45000)
        {
            std::fprintf(stderr, "Timeout awaiting prepared earth and presented cameras at %.0f (%d), %.0f (%d)\n",
                first.longitude, int(first.presented.load()), second ? second->longitude : 0.0,
                int(second && second->presented.load()));
            return false;
        }
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return first.worker != std::this_thread::get_id() && (!second || first.worker != second->worker);
}

bool CloseSlow(MapWindow& closing, MapWindow& survivor, ISceneGraphManager& manager)
{
    {
        std::lock_guard lock(releaseProbe.mutex);
        releaseProbe.survivor = survivor.worker;
        releaseProbe.phases = 0;
        releaseProbe.passed = true;
    }
    qputenv("VMAP_TEST_SCENE_SLOW_RELEASE_MS", "1500");
    const bool closed = closing.Close(manager);
    qunsetenv("VMAP_TEST_SCENE_SLOW_RELEASE_MS");
    std::lock_guard lock(releaseProbe.mutex);
    return closed && releaseProbe.phases == 2 && releaseProbe.passed;
}

bool CheckSharedBudget(MapWindow& first, MapWindow& second)
{
    // Wait already proved nonempty local meshes and real presentations on two
    // different render threads. Keep both alive through the device-wide cycle.
    QElapsedTimer deadline;
    deadline.start();
    for(;;)
    {
        {
            std::lock_guard lock(budgetProbe.mutex);
            if(budgetProbe.premature || budgetProbe.devices.size() > 1 || budgetProbe.initialSamples > 1)
            {
                std::fprintf(stderr, "Shared GPU budget failed: premature %d devices %zu initial samples %u terrain viewers %zu bytes %llu\n",
                    int(budgetProbe.premature), budgetProbe.devices.size(), budgetProbe.initialSamples,
                    budgetProbe.terrainPresented.size(), budgetProbe.managed);
                return false;
            }
            if(budgetProbe.restored)
            {
                if(budgetProbe.initialSamples != 1 || budgetProbe.devices.size() != 1 ||
                    budgetProbe.restoreFrame <= budgetProbe.pressureFrame) return false;
                std::fprintf(stderr, "Shared GPU budget: two terrain viewers, device %u, managed %llu bytes, pressure frame %llu, restored frame %llu\n",
                    *budgetProbe.devices.begin(), budgetProbe.managed, budgetProbe.pressureFrame, budgetProbe.restoreFrame);
                break;
            }
        }
        if(deadline.elapsed() > 45000)
        {
            std::fprintf(stderr, "Timeout awaiting shared GPU pressure/recovery; use a bounded budget frame window after both terrain viewers are ready\n");
            return false;
        }
        QApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return Wait(first, &second);
}
}

int main(int argc, char** argv)
{
    budgetProbe.enabled = qEnvironmentVariableIntValue("VMAP_TEST_GPU_BUDGET_MB") > 0;
    if(budgetProbe.enabled)
    {
        if(!qEnvironmentVariableIsSet("VMAP_TEST_GPU_BUDGET_FIRST_FRAME")) qputenv("VMAP_TEST_GPU_BUDGET_FIRST_FRAME", "180");
        if(!qEnvironmentVariableIsSet("VMAP_TEST_GPU_BUDGET_LAST_FRAME")) qputenv("VMAP_TEST_GPU_BUDGET_LAST_FRAME", "240");
    }
    qputenv("VMAP_TEST_TIANDITU_OFFLINE", "1");
    qputenv("VMAP_TEST_CAMERA", "0"); // Enable tile timing without verbose camera tracing.
    qputenv("VMAP_TEST_SCENE_DIAGNOSTICS", "1");
    qputenv("VMAP_TEST_SCENE_ACQUIRE_TIMEOUT_ONCE", "1");
    QApplication app(argc, argv);
    app.setQuitOnLastWindowClosed(false);
    if(!app.arguments().contains("--scene-child")) return RunCheckedProcess(app.applicationFilePath());
    if(!CheckPC(argv)) return 2;
    auto previous = qInstallMessageHandler(ObserveTile);
    auto& manager = *GetSceneCore()->GetSceneGraphManager();
    auto& factoryMap = vsg::ObjectFactory::instance()->getCreateMap();
    const auto registeredBefore = factoryMap.count("vsgXchange::all") != 0;
    const auto factorySizeBefore = factoryMap.size();
    MapWindow first, second, replacement;
    const bool passed = [&] {
        if(!first.Open(manager, 20, 90, budgetProbe.enabled) ||
            !second.Open(manager, 690, -60, budgetProbe.enabled) || !Wait(first, &second)) return false;
        // Collect inside an active render callback: no self-wait, destruction
        // only after that frame leaves, then continue both streams and close.
        first.reclaimRequested.store(true);
        if(!Wait(first, &second) || !Wait(first, &second) ||
            !first.protectedDuringCallback || !first.reclaimLifetime.expired()) return false;
        if(budgetProbe.enabled)
        {
            if(!CheckSharedBudget(first, second)) return false;
            first.Move(90);
            second.Move(-60);
            if(!Wait(first, &second)) return false;
        }
        first.Move(15);
        if(!Wait(first, &second)) return false;
        second.Move(-110);
        if(!Wait(first, &second) || !CloseSlow(first, second, manager)) return false;
        second.Move(55);
        if(!Wait(second) || !replacement.Open(manager, 20, -35) || !Wait(replacement, &second)) return false;
        // Retire an imagery world while the other viewer keeps presenting.
        second.scene->GetMap()->SetLayerVisible("earth-image", false);
        second.Move(125);
        if(!Wait(replacement, &second) || !second.Close(manager)) return false;
        replacement.Move(-90);
        return Wait(replacement) && replacement.Close(manager);
    }();
    CloseSceneCore();
    qInstallMessageHandler(previous);
    const auto& factoryMapAfter = vsg::ObjectFactory::instance()->getCreateMap();
    const auto registeredAfter = factoryMapAfter.count("vsgXchange::all") != 0;
    const auto factorySizeAfter = factoryMapAfter.size();
    const bool registrationBeforeThreads =
        registeredBefore && registeredAfter && factorySizeBefore == factorySizeAfter;
    std::fprintf(stderr,
                 "ObjectFactory vsgXchange::all: before=%d size=%zu after=%d size=%zu; "
                 "stable-before-threads=%s\n",
                 registeredBefore ? 1 : 0, factorySizeBefore,
                 registeredAfter ? 1 : 0, factorySizeAfter,
                 registrationBeforeThreads ? "PASS" : "FAIL");
    const int releasedViews = sceneViewReleasedCount.load(std::memory_order_relaxed);
    const int aliveViews = sceneViewAliveCount.load(std::memory_order_relaxed);
    std::fprintf(stderr, "Multi-scene view destruction: released=%d, alive=%d (expected 3, 0)\n", releasedViews, aliveViews);
    const bool checksPassed = passed && registrationBeforeThreads && releasedViews == 3 && aliveViews == 0;
    std::fprintf(stderr, "Multi-scene behavior checks: %s\n", checksPassed ? "PASS" : "FAIL");
    return checksPassed ? 0 : 1;
}

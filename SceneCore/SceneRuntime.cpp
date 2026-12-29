#include "SceneRuntime.h"
#include "SharedGpuBudget.h"
#include "SceneTileset.h"
#include "GpuFrames.h"
#include "SceneGpu.h"
#include "OpThreadTaskProcessor.h"
#include <vsgCs/CsOverlay.h>
#include <vsgCs/Version.h>
#include <CesiumGltf/Schema.h>
#include <CesiumRasterOverlays/RasterOverlay.h>
#include <QCoreApplication>
#include <QScopeGuard>
#include <QDebug>
#include <curl/curl.h>
#include <algorithm>
#include <stdexcept>
#include <thread>
#include <chrono>
#include <utility>
#include <vsg/platform/win32/Win32_Window.h>

namespace
{
thread_local SceneRuntime* activeRuntime = nullptr;

// Only registration and curl's process lifetime are global. No viewer, asset
// accessor, options, shaders, credit system or callbacks are stored here.
struct Registration
{
    Registration()
    {
        if(vsgCs::Version::get() != "1.1.0")
            throw std::runtime_error("SceneRuntime requires the matching static vsgCs 1.1.0 library");
        vsgCs::startup();
        if(curl_global_init(CURL_GLOBAL_ALL) != CURLE_OK)
            throw std::runtime_error("Failed to initialize Cesium networking");
    }
    ~Registration() { curl_global_cleanup(); }
};

class SceneProcessor final : public vsgCs::OpThreadTaskProcessor
{
public:
    SceneProcessor() : OpThreadTaskProcessor(4), owner(SceneRuntime::Current()) {}

    void startTask(std::function<void()> task) override
    {
        // Scheduling may originate on a shared network thread with no TLS.
        OpThreadTaskProcessor::startTask([runtime = &owner, task = std::move(task)] {
            SceneRuntime::Scope scope(*runtime);
            task();
        });
    }
private:
    SceneRuntime& owner;
};

class SceneGraphicsEnvironment final : public vsg::Inherit<vsgCs::GraphicsEnvironment, SceneGraphicsEnvironment>
{
public:
    SceneGraphicsEnvironment(const vsg::ref_ptr<vsg::Options>& options, const vsgCs::DeviceFeatures& features,
                             const vsg::ref_ptr<vsg::Device>& device, const vsg::ref_ptr<vsg::TransferTask>& transfer)
        : Inherit(options, features, device)
    {
        // Access the protected contexts on the actual derived instance. Never
        // publish this scene's upload task through the shared logical device.
        for(auto& context : miniCompileTraversal->contexts)
        {
            context->transferTask = transfer;
            SceneGpu::IsolateStaging(*context);
        }
    }
};

// WindowTraits::device calls Window::share in the Win32 constructor. Qt creates
// both native hosts before either render thread may have selected a device, so
// defer that same VSG operation to setup, under DeviceGate.
class SceneWindow final : public vsg::Inherit<vsgWin32::Win32_Window, SceneWindow>
{
public:
    using Inherit::Inherit;
    using vsg::Window::share;

    VkResult AcquireNextImage()
    {
        if(std::exchange(testTimeout, false))
        {
            qInfo("VMap scene acquisition: injected timeout");
            return VK_TIMEOUT;
        }
        if(rebuild || !_swapchain || _swapchain->getExtent().width != _extent2D.width ||
           _swapchain->getExtent().height != _extent2D.height) return VK_ERROR_OUT_OF_DATE_KHR;
        auto& available = _availableSemaphores[_availableSemaphoreIndex];
        uint32_t imageIndex = 0;
        const auto result = _swapchain->acquireNextImage(16000000, available, {}, imageIndex);
        if(result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) return result;
        // VSG 1.1.18 only pairs the acquired image/semaphore for VK_SUCCESS.
        // SUBOPTIMAL also signals it: consume/present that image normally, then
        // rebuild on the next acquisition. Timeout advances neither index.
        available.swap(_frames[imageIndex].imageAvailableSemaphore);
        _availableSemaphoreIndex = (_availableSemaphoreIndex + 1) % _availableSemaphores.size();
        for(size_t i = _indices.size() - 1; i > 0; --i) _indices[i] = _indices[i - 1];
        _indices[0] = imageIndex;
        rebuild = result == VK_SUBOPTIMAL_KHR;
        return VK_SUCCESS;
    }

    void resize() override
    {
        vsgWin32::Win32_Window::resize();
        rebuild = false;
    }

private:
    bool rebuild = false;
    bool testTimeout = qEnvironmentVariableIntValue("VMAP_TEST_SCENE_ACQUIRE_TIMEOUT_ONCE") == 1;
};
}

struct SceneRuntime::State
{
    vsgCs::AsyncSystemWrapper async;
    vsg::ref_ptr<vsgCs::RuntimeEnvironment> env = vsgCs::RuntimeEnvironment::create();
    std::vector<vsg::ref_ptr<SceneTileset>> tracked;
    GpuFrames* frames = nullptr;
    vsg::Viewer* viewer = nullptr;
    std::shared_ptr<SharedGpuBudget> gpuBudget;
    std::vector<CesiumAsync::SharedFuture<void>> retiring;
    bool asyncStopped = false;
};

SceneRuntime::Scope::Scope(SceneRuntime& runtime) : previous(std::exchange(activeRuntime, &runtime)) {}
SceneRuntime::Scope::~Scope() { activeRuntime = previous; }

SceneRuntime& SceneRuntime::Current()
{
    if(!activeRuntime) throw std::logic_error("vsgCs operation outside its owning scene");
    return *activeRuntime;
}

SceneRuntime::SceneRuntime() : binding(*this)
{
    static Registration registration;
    vsgCs::setMainThread();
    state = std::make_unique<State>();
}

SceneRuntime::~SceneRuntime()
{
    StopAsync();
}

void SceneRuntime::StopAsync()
{
    if(state->asyncStopped) return;
    {
        std::shared_lock gate(DeviceGate());
        state->async.asyncSystem.dispatchMainThreadTasks();
    }
    // Join without a device lock, before the renderer releases its last Viewer.
    state->async.taskProcessor->stop();
    state->asyncStopped = true;
}

std::shared_ptr<vsgCs::OpThreadTaskProcessor> SceneRuntime::CreateProcessor()
{
    return std::make_shared<SceneProcessor>();
}

vsgCs::AsyncSystemWrapper& SceneRuntime::Async() { return state->async; }
vsg::ref_ptr<vsgCs::RuntimeEnvironment> SceneRuntime::Environment() const { return state->env; }

std::shared_mutex& SceneRuntime::DeviceGate()
{
    static std::shared_mutex gate;
    return gate;
}

vsg::ref_ptr<vsg::Window> SceneRuntime::CreateVsgWindow(const vsg::ref_ptr<vsg::WindowTraits>& traits)
{
    return SceneWindow::create(traits);
}

VkResult SceneRuntime::AcquireNextImage(vsg::Window& window)
{
    return static_cast<SceneWindow&>(window).AcquireNextImage();
}

vsg::ref_ptr<vsg::CommandGraph> SceneRuntime::Initialize(const vsg::ref_ptr<vsg::Window>& window,
                                                        vsg::Viewer& viewer, GpuFrames& frames)
{
    state->frames = &frames;
    state->viewer = &viewer;
    auto& env = state->env;
    env->options = vsg::Options::create();
    env->options->sharedObjects = vsg::SharedObjects::create();
    env->options->paths.push_back((QCoreApplication::applicationDirPath() + "/share/vsgCs").toStdString());
    env->options->paths.push_back("share/vsgCs");
    const auto extraPaths = vsg::getEnvPaths("VSG_FILE_PATH");
    env->options->paths.insert(env->options->paths.end(), extraPaths.begin(), extraPaths.end());

    // Installed VSG supports one logical device. Retain it only as long as
    // there is a live owner, and give every surface a separate GraphicsEnvironment.
    static vsg::observer_ptr<vsg::Device> device;
    static vsgCs::DeviceFeatures features;
    env->traits = window->traits();
    vsg::ref_ptr<vsg::CommandGraph> graph;
    {
        std::unique_lock gate(DeviceGate());
        if(auto shared = device.ref_ptr())
        {
            static_cast<SceneWindow&>(*window).share(shared);
            env->features = features;
        }
        else
        {
            features = env->prepareFeaturesAndExtensions(window);
            device = window->getOrCreateDevice();
        }
        const auto gpu = window->getDevice();
#ifdef _WIN32
        constexpr uint32_t nvidiaVendorId = 0x10de;
        const auto& properties = gpu->getPhysicalDevice()->getProperties();
        auto& presentMode = window->traits()->swapchainPreferences.presentMode;
        if(properties.vendorID == nvidiaVendorId &&
           properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
           presentMode == VK_PRESENT_MODE_FIFO_KHR)
        {
            // FIFO showed long frame gaps on this machine. Keep application frame
            // limiting; VSG falls back to FIFO when MAILBOX is unsupported.
            presentMode = VK_PRESENT_MODE_MAILBOX_KHR;
        }
#endif
        // Create the swapchain while native device idle and queue access are
        // excluded. Scene construction and shader preparation follow unlocked.
        window->getOrCreateSwapchain();
        graph = vsg::CommandGraph::create(window);
        // RecordAndSubmitTask temporarily publishes a device-wide transfer task.
        // Clear it even if task assignment throws part way through initialization.
        auto clearTransfer = qScopeGuard([gpu] { gpu->transferTask.reset(); });
        viewer.assignRecordAndSubmitTaskAndPresentation({graph});
    }
    {
        std::shared_lock gate(DeviceGate());
        env->genv = SceneGraphicsEnvironment::create(env->options, env->features, window->getDevice(),
                                                   viewer.recordAndSubmitTasks.front()->transferTask);
        // Preserve RuntimeEnvironment::initGraphicsEnvironment's vsgCs 1.1.0
        // vsgXchange defaults when constructing the scene-specific subclass.
        if(env->options->shaderSets.find("pbr") == env->options->shaderSets.end())
        {
            env->options->shaderSets["pbr"] = env->genv->shaderFactory->getShaderSet(vsgCs::MODEL, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
            env->options->setValue("generate_sharp_normals", true);
            env->options->setValue("sRGBTextures", true);
        }
    }

    state->gpuBudget = SharedGpuBudget::For(window->getDevice());

    // Cesium's default depots coalesce futures even across AsyncSystems.
    // A surviving scene must never need a closed scene's callback queue.
    auto& assets = env->getTilesetExternals()->pSharedAssetSystem;
    assets.emplace();
    auto load = [](const auto& async, const auto& accessor, const auto& key) {
        return key.load(async, accessor);
    };
    assets->pImage.emplace(load);
    assets->pExternalMetadataSchema.emplace(load);
    pbr = vsg::createPhysicsBasedRenderingShaderSet();
    sky = vsg::createFlatShadedShaderSet();
    return graph;
}

void SceneRuntime::Track(const vsg::ref_ptr<SceneTileset>& tileset)
{
    if(std::find(state->tracked.begin(), state->tracked.end(), tileset) == state->tracked.end())
        state->tracked.push_back(tileset);
}

void SceneRuntime::RetireWorld(SceneTileset* keep)
{
    auto tracked = state->tracked;
    for(const auto& node : tracked)
        if(node.get() != keep) RetireTileset(node.get());
}

void SceneRuntime::RetireTileset(SceneTileset* tileset)
{
    const auto found = std::find_if(state->tracked.begin(), state->tracked.end(),
        [tileset](const auto& node) { return node.get() == tileset; });
    if(found == state->tracked.end()) return;
    auto node = *found;
    state->frames->Drain();
    node->lifetime.reset();
    node->_viewUpdateResult = nullptr;
    for(const auto& overlay : node->_overlays)
        state->retiring.push_back(overlay->getOverlay()->getAsyncDestructionCompleteEvent(state->async.asyncSystem));
    if(node->_tileset) state->retiring.push_back(node->_tileset->getAsyncDestructionCompleteEvent());
    node->_overlays.clear();
    node->_tileset.reset();
    state->tracked.erase(found);
}

void SceneRuntime::Update()
{
    if(state->gpuBudget && state->viewer->getFrameStamp())
        state->gpuBudget->Tick(state->viewer->getFrameStamp()->frameCount);
    state->env->update();
    if(!state->retiring.empty())
    {
        state->async.asyncSystem.dispatchMainThreadTasks();
        std::erase_if(state->retiring, [](const auto& done) { return done.isReady(); });
    }
}

void SceneRuntime::ShutdownWorlds()
{
    {
        std::shared_lock gate(DeviceGate());
        RetireWorld();
    }
    // Main-thread continuations may still compile/upload while retiring. Only
    // their dispatch needs the shared device gate; never hold it while waiting
    // for IO/CPU workers, because other windows acquire it for their swapchains.
    for(auto& done : state->retiring)
    {
        while(!done.isReady())
        {
            bool dispatched;
            {
                std::shared_lock gate(DeviceGate());
                dispatched = state->async.asyncSystem.dispatchOneMainThreadTask();
            }
            if(!dispatched) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        done.wait();
    }
    state->retiring.clear();
    StopAsync();
}

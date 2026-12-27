#pragma once

#include <vsg/core/ref_ptr.h>
#include <vsg/vk/vulkan.h>
#include <memory>
#include <shared_mutex>

namespace vsg { class CommandGraph; class Viewer; class Window; class WindowTraits; class ShaderSet; }
namespace vsgCs { class RuntimeEnvironment; class AsyncSystemWrapper; class OpThreadTaskProcessor; }
class SceneTileset;
class GpuFrames;

// Owned by RenderLoop, including failed setup and teardown. A worker must be
// joined by its renderer and bind the originating runtime for the entire job.
class SceneRuntime final
{
public:
    class Scope final
    {
    public:
        explicit Scope(SceneRuntime& runtime);
        ~Scope();
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
    private:
        SceneRuntime* previous;
    };

    SceneRuntime();
    ~SceneRuntime();
    static SceneRuntime& Current();
    static std::shared_mutex& DeviceGate();
    static vsg::ref_ptr<vsg::Window> CreateVsgWindow(const vsg::ref_ptr<vsg::WindowTraits>& traits);
    static VkResult AcquireNextImage(vsg::Window& window);
    static std::shared_ptr<vsgCs::OpThreadTaskProcessor> CreateProcessor();
    vsg::ref_ptr<vsgCs::RuntimeEnvironment> Environment() const;
    vsgCs::AsyncSystemWrapper& Async();
    vsg::ref_ptr<vsg::CommandGraph> Initialize(const vsg::ref_ptr<vsg::Window>& window,
                                               vsg::Viewer& viewer, GpuFrames& frames);
    void Track(const vsg::ref_ptr<SceneTileset>& tileset);
    void RetireWorld(SceneTileset* keep = nullptr);
    void RetireTileset(SceneTileset* tileset);
    void Update();
    void ShutdownWorlds();

    vsg::ref_ptr<vsg::ShaderSet> pbr, sky, earth;
private:
    void StopAsync();
    struct State;
    Scope binding;
    std::unique_ptr<State> state;
};

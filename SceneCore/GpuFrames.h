#ifndef VMAP_GPUFRAMES_H
#define VMAP_GPUFRAMES_H

#include <vsg/core/Exception.h>
#include <vsg/vk/Fence.h>
#include <array>
#include <memory>
#include <vector>

namespace vsg { class Viewer; }

// Render-thread only. VSG owns the submission fences. Each successful submit
// pins the commands (and their buffers, sets and pipelines) until that frame
// completes, even if a mutable parent removes or replaces them on the next tick.
class GpuFrames
{
public:
    GpuFrames();
    ~GpuFrames();
    void Begin();
    uint32_t WriteSlot() const { return m_next; }
    void Submit(vsg::Viewer& viewer);

    void Drain();

    // Shutdown also covers partial/failed submissions with no usable fence.
    // Called only after the outer render loop has quiesced the device.
    void Clear();

private:
    using Resources = std::vector<vsg::ref_ptr<vsg::Object>>;
    struct Slot
    {
        vsg::ref_ptr<vsg::Fence> fence;
        Resources resources;

    };
    void Retire(uint32_t index);
    struct Timing;
    std::unique_ptr<Timing> m_timing;
    bool m_timingChecked{false};
    std::array<Slot, 2> m_slots;
    uint32_t m_next{0};
};

#endif

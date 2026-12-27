#include "GpuFrames.h"
#include <vsg/all.h>
#include <vsgCs/TilesetNode.h>
#include <QString>
#include <QtGlobal>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>
#ifdef MemoryBarrier
#undef MemoryBarrier
#endif

namespace
{
// These commands live outside render passes, in the existing main graph only.
// Changing their query index affects the next recording, never an in-flight buffer.
class GpuTimestamp : public vsg::Inherit<vsg::Command, GpuTimestamp>
{
public:
    vsg::ref_ptr<vsg::QueryPool> pool;
    uint32_t query{0};
    bool begin{false};
    mutable bool recorded{false};

    void record(vsg::CommandBuffer& buffer) const override
    {
        if(begin) vkCmdResetQueryPool(buffer, *pool, query, 2);
        vkCmdWriteTimestamp(buffer, begin ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                            *pool, query);
        recorded = true;
    }
};
}

struct GpuFrames::Timing
{
    using Clock = std::chrono::steady_clock;
    struct Pending
    {
        bool valid{false};
        uint64_t frame{0};
        Clock::time_point submitted;
    };
    struct Sample
    {
        uint64_t frame;
        int64_t submitUs;
        uint64_t ticks;
        double milliseconds;
    };
    static constexpr size_t maximumSamples = 65536;
    vsg::ref_ptr<vsg::Device> device;
    vsg::ref_ptr<vsg::QueryPool> pool;
    vsg::ref_ptr<vsg::CommandGraph> graph;
    vsg::ref_ptr<GpuTimestamp> begin, end;
    std::array<Pending, 2> pending;
    std::vector<Sample> samples;
    Clock::time_point epoch{Clock::now()};
    uint32_t validBits{0};
    double periodNs{0.0};
    uint64_t submitted{0}, invalid{0};
    bool overflow{false};

    explicit Timing(vsg::RecordAndSubmitTask& task)
    {
        device = task.device;
        auto* physical = device->getPhysicalDevice();
        const auto& families = physical->getQueueFamilyProperties();
        const auto family = task.queue->queueFamilyIndex();
        if(family >= families.size()) return;
        validBits = families[family].timestampValidBits;
        periodNs = physical->getProperties().limits.timestampPeriod;
        if(validBits == 0 || validBits > 64 || !std::isfinite(periodNs) || periodNs <= 0.0) return;
        graph = task.commandGraphs.front();
        pool = vsg::QueryPool::create(device.get(), 0, VK_QUERY_TYPE_TIMESTAMP, 4, 0);
        begin = GpuTimestamp::create();
        end = GpuTimestamp::create();
        begin->pool = end->pool = pool;
        begin->begin = true;
        graph->children.insert(graph->children.begin(), begin);
        graph->addChild(end);
        samples.reserve(maximumSamples);
    }

    void Read(uint32_t index)
    {
        auto& sample = pending[index];
        if(!sample.valid) return;
        sample.valid = false;
        // The caller already retired this slot's fence, or quiesced the device.
        // Availability is checked explicitly; never add a query WAIT or device wait.
        uint64_t values[4]{};
        const auto result = vkGetQueryPoolResults(*device, *pool, index * 2, 2, sizeof(values), values,
                                                  2 * sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        const auto mask = validBits == 64 ? UINT64_MAX : (uint64_t{1} << validBits) - 1;
        const auto ticks = (values[2] - values[0]) & mask;
        const double milliseconds = static_cast<double>(ticks) * periodNs / 1e6;
        const auto ageNs = std::chrono::duration<double, std::nano>(Clock::now() - sample.submitted).count();
        // More than one counter wrap cannot be distinguished. Reject rather than
        // manufacture a small duration on devices exposing short timestamp counters.
        const bool ambiguous = ageNs >= std::ldexp(periodNs, static_cast<int>(validBits));
        if(result != VK_SUCCESS || !values[1] || !values[3] || ticks == 0 ||
           !std::isfinite(milliseconds) || milliseconds <= 0.0 || ambiguous)
        {
            ++invalid;
            return;
        }
        if(samples.size() == maximumSamples) { overflow = true; return; }
        samples.push_back({sample.frame, std::chrono::duration_cast<std::chrono::microseconds>(sample.submitted - epoch).count(),
                           ticks, milliseconds});
    }
};

GpuFrames::GpuFrames() = default;
GpuFrames::~GpuFrames() = default;

void GpuFrames::Retire(uint32_t index)
{
    auto& slot = m_slots[index];
    if(!slot.fence) return;
    const auto result = slot.fence->wait(UINT64_MAX);
    if(result != VK_SUCCESS) throw vsg::Exception{"Frame fence wait failed", result};
    if(m_timing) m_timing->Read(index);
    // Exactly the completion path used by RecordAndSubmitTask::start().
    // Release command buffers here, before VSG rotates to this fence again.
    slot.fence->resetFenceAndDependencies();
    slot.fence = {};
    slot.resources.clear();
}

void GpuFrames::Begin() { Retire(m_next); }

void GpuFrames::Drain()
{
    for(uint32_t index = 0; index < m_slots.size(); ++index) Retire(index);
}

void GpuFrames::Clear()
{
    if(m_timing)
    {
        auto& timing = *m_timing;
        // Clear is called after the existing outer device-idle shutdown. Do not
        // wait for/reset fences here: a partially failed submission may lack one.
        for(uint32_t index = 0; index < m_slots.size(); ++index) timing.Read(index);
        if(timing.graph)
        {
            auto& children = timing.graph->children;
            std::erase(children, timing.begin);
            std::erase(children, timing.end);
        }
        std::sort(timing.samples.begin(), timing.samples.end(), [](const auto& a, const auto& b) { return a.frame < b.frame; });
        std::fprintf(stderr, "VMap gpu times: begin count %zu overflow %d supported %d submitted %llu invalid %llu bits %u period_ns %.17g scope main-command-graph\n",
                     timing.samples.size(), int(timing.overflow), int(bool(timing.pool)),
                     static_cast<unsigned long long>(timing.submitted), static_cast<unsigned long long>(timing.invalid),
                     timing.validBits, timing.periodNs);
        if(!timing.pool) std::fprintf(stderr, "VMap gpu times: unavailable graphics-queue timestamps\n");
        for(const auto& sample : timing.samples)
            std::fprintf(stderr, "VMap gpu: frame %llu submit_us %lld ticks %llu ms %.9f\n",
                         static_cast<unsigned long long>(sample.frame), static_cast<long long>(sample.submitUs),
                         static_cast<unsigned long long>(sample.ticks), sample.milliseconds);
        std::fprintf(stderr, "VMap gpu times: end count %zu overflow %d\n", timing.samples.size(), int(timing.overflow));
        std::fflush(stderr);
        m_timing.reset();
    }
    m_slots = {};
    m_next = 0;
    m_timingChecked = false;
}

void GpuFrames::Submit(vsg::Viewer& viewer)
{
    // SetupViewer assigns one graphics task, with VSG's single-threaded
    // record/submit path. Viewer::recordAndSubmit discards submit's VkResult,
    // which would leave an unsignalled fence in circulation on failure.
    auto& task = *viewer.recordAndSubmitTasks.front();
    if(viewer.getFrameStamp()->frameCount == 0)
    {
        // Keep transfers on the graphics queue, including frames where VSG
        // skipped a transfer and its consumer semaphore was not refreshed.
        task.transferTask->transferQueue = task.queue;
        task.earlyTransferConsumerCompletedSemaphore->pipelineStageFlags() = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        task.lateTransferConsumerCompletedSemaphore->pipelineStageFlags() = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
        auto& graph = *task.commandGraphs.front();
        constexpr auto depth = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        // Native shadows are recorded earlier (submitOrder -1). Their pixels
        // are sampled at unrelated screen coordinates, not by framebuffer region.
        graph.children.insert(graph.children.begin(), vsg::PipelineBarrier::create(
            depth, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0,
            vsg::MemoryBarrier::create(VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT)));
        graph.addChild(vsg::PipelineBarrier::create(VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT | depth, 0));
    }
    if(!m_timingChecked)
    {
        m_timingChecked = true;
        if(qEnvironmentVariable("VMAP_TEST_GPU_TIMES") == "1") m_timing = std::make_unique<Timing>(task);
    }
    const auto submittedAt = m_timing ? Timing::Clock::now() : Timing::Clock::time_point{};
    if(m_timing && m_timing->pool)
    {
        m_timing->begin->query = m_next * 2;
        m_timing->end->query = m_next * 2 + 1;
        m_timing->begin->recorded = m_timing->end->recorded = false;
    }
    struct RetainCommands : vsg::Visitor
    {
        explicit RetainCommands(GpuFrames::Resources& refs) : retained(refs) {}
        GpuFrames::Resources& retained;
        void apply(vsg::Command& command) override { retained.emplace_back(&command); }
        void apply(vsg::Group& group) override { group.traverse(*this); }
        void apply(vsg::Node& node) override
        {
            // vsgCs protects tile commands for three frames and SceneRuntime
            // drains before retiring a world. Its generic visitor would also
            // enter unready tiles skipped by ReadyEarthTileset during recording.
            if(!dynamic_cast<vsgCs::TilesetNode*>(&node)) node.traverse(*this);
        }
    } retain(m_slots[m_next].resources);
    for(auto& graph : task.commandGraphs)
    {
        graph->reset();
        graph->accept(retain);
    }
    const auto result = task.submit(vsg::ref_ptr<vsg::FrameStamp>(viewer.getFrameStamp()));
    if(result != VK_SUCCESS) throw vsg::Exception{"Frame submission failed", result};
    auto fence = task.fence();
    if(viewer.getFrameStamp()->frameCount == task.index(0) &&
       qEnvironmentVariableIntValue("VMAP_TEST_SCENE_DIAGNOSTICS") == 1)
        std::fprintf(stderr, "VMap frame fence: task %p frame %llu fence 0x%llx\n",
                     static_cast<void*>(&task), static_cast<unsigned long long>(viewer.getFrameStamp()->frameCount),
                     static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(fence->vk())));
    if(!fence->hasDependencies()) throw std::runtime_error("Frame submitted without a command buffer");
    m_slots[m_next].fence = std::move(fence);
    if(m_timing && m_timing->pool)
    {
        ++m_timing->submitted;
        if(m_timing->begin->recorded && m_timing->end->recorded)
            m_timing->pending[m_next] = {true, viewer.getFrameStamp()->frameCount, submittedAt};
        else ++m_timing->invalid;
    }
    m_next ^= 1;
}

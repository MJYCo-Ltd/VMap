#pragma once

#include <QByteArray>
#include <QDebug>
#include <QtGlobal>
#include <chrono>
#include <cstdint>

// Opt-in diagnostics only. State stays in the rendering DLL and on its render
// thread; the test observes completed frames through the Qt message handler.
namespace MatchMetrics
{
inline bool Enabled()
{
    static const bool enabled = qEnvironmentVariableIntValue("VMAP_TEST_MATCH_BENCH") == 1;
    return enabled;
}
struct Counters
{
    std::uint64_t children{}, requests{}, labels{}, records{}, textures{}, compiles{};
};
inline thread_local Counters counters;
inline bool Target(const void* node)
{
    static const auto target = qEnvironmentVariable("VMAP_TEST_MATCH_BENCH_GROUP").toULongLong();
    return Enabled() && target != 0 && reinterpret_cast<std::uintptr_t>(node) == target;
}
using Clock = std::chrono::steady_clock;
inline double Microseconds(Clock::time_point start)
{
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count();
}
// CPU boundary: after image acquisition, before UpdateRender, through record /
// submit. Excludes fence wait, acquisition, present, capture and logging. It is
// host elapsed time (including any blocking inside those calls), not GPU time.
class Frame
{
public:
    explicit Frame(std::uint64_t frame): m_frame(frame), m_before(counters)
    {
        if(Enabled()) m_start = Clock::now();
    }
    void Submitted()
    {
        if(Enabled()) m_cpu = Microseconds(m_start);
    }
    void Report() const
    {
        if(!Enabled()) return;
        qInfo("VMap match bench frame: %llu match_us=%.3f constrain_us=%.3f cpu_us=%.3f children=%llu requests=%llu label_quads=%llu top_records=%llu texture_quads=%llu compile=%llu compile_total=%llu texture_total=%llu label_total=%llu",
            static_cast<unsigned long long>(m_frame), matchUs, constrainUs, m_cpu,
            static_cast<unsigned long long>(counters.children - m_before.children),
            static_cast<unsigned long long>(counters.requests - m_before.requests),
            static_cast<unsigned long long>(counters.labels - m_before.labels),
            static_cast<unsigned long long>(counters.records - m_before.records),
            static_cast<unsigned long long>(counters.textures - m_before.textures),
            static_cast<unsigned long long>(counters.compiles - m_before.compiles),
            static_cast<unsigned long long>(counters.compiles),
            static_cast<unsigned long long>(counters.textures),
            static_cast<unsigned long long>(counters.labels));
    }
    double matchUs{}, constrainUs{};
private:
    std::uint64_t m_frame;
    Counters m_before;
    Clock::time_point m_start;
    double m_cpu{};
};
}

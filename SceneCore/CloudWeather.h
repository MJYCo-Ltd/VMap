#pragma once

#include <QByteArray>
#include <QtGlobal>
#include <memory>

struct GfsFrame;

// Internal, process-wide observation source. Acquire only after a consumer's first frame.
class CloudWeather
{
public:
    static constexpr int Width = 2048;
    static constexpr int Height = 768;
    struct Frame
    {
        qint64 observedUtc = 0; // Unix seconds, independent of simulation time.
        QByteArray cells;      // RG8, north 60 to south 60, west 180 to east 180.
    };
    static std::shared_ptr<CloudWeather> Acquire();
    std::shared_ptr<const Frame> Latest() const;
    std::shared_ptr<const GfsFrame> LatestGfs() const;
    void AddConsumer();
    void RemoveConsumer();
    ~CloudWeather();
private:
    CloudWeather();
    struct State;
    std::shared_ptr<State> state;
};

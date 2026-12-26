#pragma once

#include "NoaaGfs.h"

#include <atomic>
#include <functional>
#include <memory>
#include <QString>

class QObject;
class QNetworkAccessManager;

// Runs entirely on CloudWeather's worker, using its network and subscription lifetime.
class GfsForecast
{
public:
    GfsForecast(QObject* worker, QNetworkAccessManager* network, const QString& path,
                bool offline, std::atomic_bool& cancelled,
                std::atomic<std::shared_ptr<const GfsFrame>>& latest,
                std::function<bool()> active);
    ~GfsForecast();
    void Check();
    void Pause();
    void Stop();
private:
    struct State;
    std::unique_ptr<State> state;
};

bool FreshGfsFrame(const GfsFrame& frame);

#pragma once

#include "CloudWeather.h"
#include <atomic>

// Call on the weather worker; observedUtc is the UTC time from the object key.
std::shared_ptr<const CloudWeather::Frame> DecodeNoaaGmgsi(
    const QByteArray& bytes, qint64 observedUtc, const std::atomic_bool& stopped);

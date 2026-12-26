#pragma once
#include <QDateTime>

namespace WeatherProductPolicy {
inline bool fresh(qint64 timestamp, qint64 now = QDateTime::currentSecsSinceEpoch())
{
    if (timestamp <= 0) return false;
    return timestamp > now ? quint64(timestamp) - quint64(now) <= 300 :
                             quint64(now) - quint64(timestamp) <= 12 * 3600;
}
inline bool validGfsTime(qint64 cycle, qint64 valid)
{
    return cycle > 0 && cycle % (6 * 3600) == 0 && valid >= cycle &&
           valid % 3600 == 0 && valid - cycle <= 384 * 3600;
}
}

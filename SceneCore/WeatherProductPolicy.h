#pragma once
#include "ProductIoPolicy.h"
#include "WeatherTimePolicy.h"
#include <QCryptographicHash>
#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <array>

namespace WeatherProductPolicy {
// Nonempty relative overrides disable disk caching; memory snapshots remain independent.
inline QString cachePath(const char* environment, const QString& fallback)
{
    const auto path = qEnvironmentVariable(environment);
    if (path.isEmpty()) return fallback;
    // Qt can classify "C:cache" as absolute on Windows, although it depends on
    // the drive's current directory. Require a separator after a drive prefix.
    if (path.size() >= 2 && path[1] == QLatin1Char(':') &&
        (path.size() == 2 || (path[2] != QLatin1Char('/') && path[2] != QLatin1Char('\\'))))
        return {};
    return QFileInfo(path).isAbsolute() ? path : QString();
}

template<size_t N>
QByteArray metadata(quint32 magic, quint32 version, const std::array<qint64, N>& times, quint32 length)
{
    QByteArray bytes;
    QDataStream stream(&bytes, QIODevice::WriteOnly);
    stream.setByteOrder(QDataStream::BigEndian);
    stream << magic << version;
    for (const auto time : times) stream << time;
    stream << length;
    return bytes;
}
inline QByteArray checksum(const QByteArray& header, const QByteArray& payload)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(header);
    hash.addData(payload);
    return hash.result();
}

template<size_t N>
bool readEnvelope(const QString& path, quint32 magic, quint32 version,
                  std::array<qint64, N>& times, QByteArray& payload, qsizetype length)
{
    constexpr qint64 MetadataBytes = 12 + 8 * N;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() != MetadataBytes + 32 + length)
        return false;
    const auto header = file.read(MetadataBytes);
    QDataStream stream(header);
    stream.setByteOrder(QDataStream::BigEndian);
    quint32 actualMagic = 0, actualVersion = 0, actualLength = 0;
    stream >> actualMagic >> actualVersion;
    for (auto& time : times) stream >> time;
    stream >> actualLength;
    if (stream.status() != QDataStream::Ok || actualMagic != magic ||
        actualVersion != version || actualLength != length)
        return false;
    const auto expected = file.read(32);
    payload = file.read(length);
    return payload.size() == length && checksum(header, payload) == expected;
}

template<size_t N>
bool writeEnvelope(const QString& path, quint32 magic, quint32 version,
                   const std::array<qint64, N>& times, const QByteArray& payload)
{
    const auto header = metadata(magic, version, times, quint32(payload.size()));
    const auto digest = checksum(header, payload);
    return ProductIoPolicy::writeAtomic(path, [&](QSaveFile& file) {
        return file.write(header) == header.size() && file.write(digest) == digest.size() &&
               file.write(payload) == payload.size();
    });
}
}

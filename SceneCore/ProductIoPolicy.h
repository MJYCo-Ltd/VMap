#pragma once
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include "ProductLimits.h"

namespace ProductIoPolicy {
inline void cancel(QNetworkReply*& identity, QObject* worker)
{
    auto* reply = identity;
    identity = nullptr;
    if (!reply) return;
    QObject::disconnect(reply, nullptr, worker, nullptr);
    reply->abort();
    reply->deleteLater();
}
inline bool receive(QNetworkReply* reply, QByteArray& bytes, qint64 limit)
{
    const auto length = reply->header(QNetworkRequest::ContentLengthHeader);
    if ((length.isValid() && length.toLongLong() > limit) ||
        bytes.size() > limit || reply->bytesAvailable() > limit - bytes.size())
        return false;
    if (reply->isOpen()) bytes.append(reply->readAll());
    return bytes.size() <= limit;
}
inline void abortLater(QNetworkReply* reply)
{
    QMetaObject::invokeMethod(reply, [reply] { if (!reply->isFinished()) reply->abort(); }, Qt::QueuedConnection);
}
inline void configure(QNetworkRequest& request, int timeout, const QByteArray& agent)
{
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(timeout);
    request.setRawHeader("User-Agent", agent);
}
inline bool accepted(const QNetworkReply* reply, int status)
{
    return reply->url().scheme() == QStringLiteral("https") &&
        reply->error() == QNetworkReply::NoError &&
        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == status &&
        !reply->attribute(QNetworkRequest::RedirectionTargetAttribute).isValid();
}
template<class Writer>
inline bool writeAtomic(const QString& path, Writer writer)
{
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    return file.open(QIODevice::WriteOnly) && writer(file) && file.commit();
}
inline bool save(const QString& path, const QByteArray& bytes)
{
    return writeAtomic(path, [&](QSaveFile& file) { return file.write(bytes) == bytes.size(); });
}
}

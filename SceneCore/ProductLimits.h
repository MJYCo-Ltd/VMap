#pragma once
#include <QtGlobal>
namespace ProductIoPolicy {
// Online budgets are tighter than the independent offline decoder input limits.
constexpr qint64 MiB = 1024 * 1024;
constexpr qint64 GfsIndexDownload = 2 * MiB;
constexpr qint64 GfsFieldDownload = 12 * MiB;
constexpr qint64 GfsTotalDownload = 64 * MiB;
constexpr qint64 GfsIndexDecode = 4 * MiB;
constexpr qint64 GfsMessageDecode = 16 * MiB;
constexpr qint64 GmgsiListingDownload = 2 * MiB;
constexpr qint64 GmgsiDataDownload = 20 * MiB;
constexpr qint64 GmgsiDecode = 128 * MiB;
}

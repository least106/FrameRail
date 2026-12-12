#pragma once
#include "model/Project.h"
#include <QColorSpace>
#include <QImage>
#include <atomic>
#include <memory>

namespace cut {
constexpr qint64 stillImagePixelLimit = 32000000;
constexpr qint64 stillImageFileLimit = 128LL * 1024 * 1024;
constexpr qint64 stillImageCacheLimit = 256LL * 1024 * 1024;
struct StillImage { QImage pixels; ImageInfo info; };
// Call from a worker. The cache includes live graph references; pinned images
// cannot be evicted to conceal memory use. Decode/conversion is single-flight.
std::shared_ptr<const StillImage> decodedStillImage(const QString& path, const std::atomic_bool* cancelled = nullptr);
std::shared_ptr<const StillImage> fittedStillImage(const QString& path, QSize canvas);
Asset probeStillImage(const QString& path, const std::atomic_bool* cancelled = nullptr, bool reload = false);
bool isStillImagePath(const QString& path);
QColorSpace bt709ImageColorSpace();
struct StillImageCacheStats { qint64 bytes = 0; quint64 decodes = 0; };
StillImageCacheStats stillImageCacheStats();
void clearUnusedStillImages();
}

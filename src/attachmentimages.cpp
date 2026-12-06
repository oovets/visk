#include "attachmentimages.h"

#include "backend.h"

#include <QBuffer>
#include <QCache>
#include <QImageReader>
#include <QMutex>
#include <QPointer>
#include <QQuickImageProvider>

#include <utility>

namespace {

constexpr qsizetype cacheBytes = 24 * 1024 * 1024;
constexpr qsizetype maxEncodedBytes = 12 * 1024 * 1024;
constexpr qint64 maxPixels = 26000000;
constexpr int maxDimension = 16384;
constexpr int thumbnailEdge = 640;
constexpr int maxActive = 3;
constexpr int maxQueued = 32;
constexpr int maxFailures = 128;

bool boundedSize(const QSize &size) {
    return !size.isEmpty() && size.width() <= maxDimension && size.height() <= maxDimension
        && qint64(size.width()) * size.height() <= maxPixels;
}

QSize thumbnailSize(const QSize &size) {
    if (size.width() <= thumbnailEdge && size.height() <= thumbnailEdge)
        return size;
    return size.scaled(thumbnailEdge, thumbnailEdge, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
}

QImage thumbnail(const QByteArray &bytes) {
    QBuffer buffer;
    buffer.setData(bytes);
    buffer.open(QIODevice::ReadOnly);

    // Choose the decoder from the bytes and allow raster formats only.
    static const QList<QByteArray> rasterFormats{
        "avif", "bmp", "gif", "heic", "heif", "jpeg", "jpg", "png", "tif", "tiff", "webp",
    };
    const auto format = QImageReader::imageFormat(&buffer).toLower();
    if (!rasterFormats.contains(format) || !buffer.seek(0))
        return {};

    QImageReader reader(&buffer, format);
    reader.setAutoDetectImageFormat(false);
    reader.setAutoTransform(true);
    const auto dimensions = reader.size();
    if (!boundedSize(dimensions))
        return {};
    const auto target = thumbnailSize(dimensions);
    if (target != dimensions)
        reader.setScaledSize(target);

    auto image = reader.read();
    if (image.isNull() || !boundedSize(image.size()))
        return {};
    const auto outputSize = thumbnailSize(image.size());
    if (outputSize != image.size())
        image = image.scaled(outputSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

}

struct AttachmentImages::Cache {
    QMutex mutex;
    QCache<QString, QImage> images{cacheBytes};
};

class AttachmentImages::Provider : public QQuickImageProvider {
public:
    explicit Provider(std::shared_ptr<Cache> cache) : QQuickImageProvider(Image), m_cache(std::move(cache)) {}

    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override {
        QImage image;
        {
            QMutexLocker lock(&m_cache->mutex);
            if (const auto *cached = m_cache->images.object(id))
                image = *cached;
        }
        if (size)
            *size = image.size();
        if (!image.isNull() && !requestedSize.isEmpty()
            && (image.width() > requestedSize.width() || image.height() > requestedSize.height())) {
            return image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        return image;
    }

private:
    const std::shared_ptr<Cache> m_cache;
};

AttachmentImages::AttachmentImages(Backend &backend, QObject *parent)
    : QObject(parent), m_backend(backend), m_cache(std::make_shared<Cache>()), m_chatId(backend.chatId()) {
    m_workers.setMaxThreadCount(1);
    m_workers.setExpiryTimeout(7500);
    connect(&backend, &Backend::configuredChanged, this, &AttachmentImages::reset);
    connect(&backend, &Backend::chatChanged, this, [this] {
        const auto chat = m_backend.chatId();
        if (m_chatId == chat)
            return;
        m_chatId = chat;
        discardQueued();
        m_failureOrder.clear();
        m_failures.clear();
    });
}

AttachmentImages::~AttachmentImages() {
    // The worker posts back to this object, so join it before QObject teardown.
    m_workers.clear();
    m_workers.waitForDone();
    QMutexLocker lock(&m_cache->mutex);
    m_cache->images.clear();
}

QQuickImageProvider *AttachmentImages::createProvider() const {
    return new Provider(m_cache);
}

void AttachmentImages::request(const QString &id) {
    if (id.isEmpty() || id.size() > 512 || m_pending.contains(id) || m_failures.contains(id)
        || m_queued.size() >= maxQueued || !source(id).isEmpty()) {
        return;
    }
    m_pending.insert(id);
    m_queued.enqueue(id);
    startQueued();
}

QUrl AttachmentImages::source(const QString &id) const {
    if (id.isEmpty() || id.size() > 512)
        return {};
    const auto cacheKey = key(id);
    QMutexLocker lock(&m_cache->mutex);
    if (!m_cache->images.contains(cacheKey))
        return {};
    return QUrl("image://attachments/" + cacheKey);
}

bool AttachmentImages::failed(const QString &id) const {
    return m_failures.contains(id);
}

void AttachmentImages::reset() {
    ++m_generation;
    m_active = 0;
    m_queued.clear();
    m_pending.clear();
    m_failureOrder.clear();
    m_failures.clear();
    m_workers.clear();
    QMutexLocker lock(&m_cache->mutex);
    m_cache->images.clear();
}

void AttachmentImages::discardQueued() {
    while (!m_queued.isEmpty())
        m_pending.remove(m_queued.dequeue());
}

void AttachmentImages::startQueued() {
    while (m_active < maxActive && !m_queued.isEmpty()) {
        const auto id = m_queued.dequeue();
        const auto generation = m_generation;
        ++m_active;
        const bool started = m_backend.fetchImage(id, [guard = QPointer<AttachmentImages>(this), id, generation](QByteArray bytes) {
            if (!guard || guard->m_generation != generation)
                return;
            if (bytes.isEmpty() || bytes.size() > maxEncodedBytes)
                guard->complete(id, generation, {});
            else
                guard->decode(id, generation, std::move(bytes));
        });
        if (!started) {
            --m_active;
            m_pending.remove(id);
        }
    }
}

void AttachmentImages::decode(const QString &id, quint64 generation, QByteArray bytes) {
    m_workers.start([this, id, generation, bytes = std::move(bytes)] {
        auto image = thumbnail(bytes);
        QMetaObject::invokeMethod(this, [this, id, generation, image = std::move(image)]() mutable {
            complete(id, generation, std::move(image));
        }, Qt::QueuedConnection);
    });
}

void AttachmentImages::complete(const QString &id, quint64 generation, QImage image) {
    if (generation != m_generation)
        return;
    --m_active;
    m_pending.remove(id);
    if (image.isNull()) {
        m_failures.insert(id);
        m_failureOrder.enqueue(id);
        while (m_failureOrder.size() > maxFailures)
            m_failures.remove(m_failureOrder.dequeue());
    } else {
        const auto cost = image.sizeInBytes();
        QMutexLocker lock(&m_cache->mutex);
        m_cache->images.insert(key(id), new QImage(std::move(image)), cost);
    }
    startQueued();
    emit changed(id);
}

QString AttachmentImages::key(const QString &id) const {
    // Keep the provider URL independent of attachment syntax and account changes.
    return QString::number(m_generation) + '/' + QString::fromLatin1(id.toUtf8().toHex());
}

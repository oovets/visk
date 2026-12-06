#include "attachmentimages.h"

#include "attachmentmedia.h"
#include "backend.h"

#include <QBuffer>
#include <QCache>
#include <QImageReader>
#include <QMutex>
#include <QNetworkReply>
#include <QQuickImageProvider>

#include <utility>

namespace {

constexpr qsizetype cacheBytes = 24 * 1024 * 1024;
constexpr qsizetype maxEncodedBytes = 12 * 1024 * 1024;
constexpr qsizetype maxFullEncodedBytes = 48 * 1024 * 1024;
constexpr qsizetype maxFullDecodedBytes = 256 * 1024 * 1024;
constexpr qint64 maxThumbnailSourcePixels = 26000000;
constexpr qint64 maxFullPixels = 50000000;
constexpr int maxDimension = 16384;
constexpr int thumbnailEdge = 640;
constexpr int maxActive = 3;
constexpr int maxQueued = 32;
constexpr int maxFailures = 128;

enum class DecodeSize { Thumbnail, Full };

bool boundedSize(const QSize &size, qint64 pixelLimit) {
    return !size.isEmpty() && size.width() <= maxDimension && size.height() <= maxDimension
        && qint64(size.width()) * size.height() <= pixelLimit;
}

QSize thumbnailSize(const QSize &size) {
    if (size.width() <= thumbnailEdge && size.height() <= thumbnailEdge)
        return size;
    return size.scaled(thumbnailEdge, thumbnailEdge, Qt::KeepAspectRatio).expandedTo(QSize(1, 1));
}

QImage decodeRaster(const QByteArray &bytes, DecodeSize output) {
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
    const auto pixelLimit = output == DecodeSize::Full ? maxFullPixels : maxThumbnailSourcePixels;
    const auto dimensions = reader.size();
    if (!boundedSize(dimensions, pixelLimit))
        return {};
    if (output == DecodeSize::Thumbnail) {
        const auto target = thumbnailSize(dimensions);
        if (target != dimensions)
            reader.setScaledSize(target);
    }

    auto image = reader.read();
    if (image.isNull() || !boundedSize(image.size(), pixelLimit))
        return {};
    if (output == DecodeSize::Full)
        return image.sizeInBytes() <= maxFullDecodedBytes ? image : QImage();

    const auto outputSize = thumbnailSize(image.size());
    if (outputSize != image.size())
        image = image.scaled(outputSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    return image.convertToFormat(QImage::Format_ARGB32_Premultiplied);
}

}

struct AttachmentImages::Cache {
    QMutex mutex;
    QCache<QString, QImage> images{cacheBytes};
    QString fullKey;
    QImage fullImage;
};

class AttachmentImages::Provider : public QQuickImageProvider {
public:
    explicit Provider(std::shared_ptr<Cache> cache) : QQuickImageProvider(Image), m_cache(std::move(cache)) {}

    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override {
        QImage image;
        const bool full = id.startsWith("full/");
        {
            QMutexLocker lock(&m_cache->mutex);
            if (full && id == m_cache->fullKey)
                image = m_cache->fullImage;
            else if (const auto *cached = m_cache->images.object(id))
                image = *cached;
        }
        if (size)
            *size = image.size();
        if (!full && !image.isNull() && !requestedSize.isEmpty()
            && (image.width() > requestedSize.width() || image.height() > requestedSize.height())) {
            return image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        }
        return image;
    }

private:
    const std::shared_ptr<Cache> m_cache;
};

AttachmentImages::AttachmentImages(Backend &backend, AttachmentMedia *media, QObject *parent)
    : QObject(parent), m_backend(backend), m_media(media), m_cache(std::make_shared<Cache>()), m_paneIds(backend.paneIds()) {
    m_workers.setMaxThreadCount(1);
    m_workers.setExpiryTimeout(7500);
    connect(&backend, &Backend::configuredChanged, this, &AttachmentImages::reset);
    connect(&backend, &Backend::panesChanged, this, &AttachmentImages::updateOpenConversations);
}

AttachmentImages::~AttachmentImages() {
    cancelFull();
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
    m_fullDecodingRevision = 0;
    closeFull();
    QMutexLocker lock(&m_cache->mutex);
    m_cache->images.clear();
}

void AttachmentImages::updateOpenConversations() {
    const auto paneIds = m_backend.paneIds();
    if (paneIds == m_paneIds)
        return;
    m_paneIds = paneIds;

    for (auto it = m_queued.begin(); it != m_queued.end();) {
        if (hasPreview(*it)) {
            ++it;
        } else {
            m_pending.remove(*it);
            it = m_queued.erase(it);
        }
    }
    m_failureOrder.clear();
    m_failures.clear();
    if (!m_fullId.isEmpty() && !m_backend.hasImageAttachment(m_fullId))
        closeFull();
}

void AttachmentImages::startQueued() {
    while (m_active < maxActive && !m_queued.isEmpty()) {
        const auto id = m_queued.dequeue();
        const auto generation = m_generation;
        ++m_active;
        auto finished = [guard = QPointer<AttachmentImages>(this), id, generation](QByteArray bytes) {
            if (!guard || guard->m_generation != generation)
                return;
            if (bytes.isEmpty() || bytes.size() > maxEncodedBytes)
                guard->complete(id, generation, {});
            else
                guard->decode(id, generation, std::move(bytes));
        };
        const bool video = m_backend.attachmentInfo(id).value("kind") == "video";
        const bool started = video ? m_media && m_media->poster(id, std::move(finished))
                                   : m_backend.fetchImage(id, std::move(finished));
        if (!started && generation == m_generation && m_pending.contains(id)) {
            --m_active;
            m_pending.remove(id);
            // A video without a poster frame still shows as a video, so say
            // there is none rather than leave the tile loading.
            if (video) {
                recordFailure(id);
                emit changed(id);
            }
        }
    }
}

void AttachmentImages::decode(const QString &id, quint64 generation, QByteArray bytes) {
    m_workers.start([this, id, generation, bytes = std::move(bytes)] {
        auto image = decodeRaster(bytes, DecodeSize::Thumbnail);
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
        recordFailure(id);
    } else {
        const auto cost = image.sizeInBytes();
        QMutexLocker lock(&m_cache->mutex);
        m_cache->images.insert(key(id), new QImage(std::move(image)), cost);
    }
    startQueued();
    emit changed(id);
}

void AttachmentImages::recordFailure(const QString &id) {
    m_failures.insert(id);
    m_failureOrder.enqueue(id);
    while (m_failureOrder.size() > maxFailures)
        m_failures.remove(m_failureOrder.dequeue());
}

bool AttachmentImages::hasPreview(const QString &id) const {
    return m_backend.hasImageAttachment(id) || m_backend.attachmentInfo(id).value("kind") == "video";
}

QString AttachmentImages::key(const QString &id) const {
    // Keep the provider URL independent of attachment syntax and account changes.
    return QString::number(m_generation) + '/' + QString::fromLatin1(id.toUtf8().toHex());
}

void AttachmentImages::openFull(const QString &id) {
    if (id.isEmpty() || id.size() > 512) {
        closeFull();
        return;
    }
    if (id == m_fullId && !m_fullFailed)
        return;

    cancelFull();
    m_fullId = id;
    emit fullChanged();
    startFullRequest();
}

void AttachmentImages::closeFull() {
    if (m_fullId.isEmpty())
        return;
    m_fullId.clear();
    cancelFull();
    emit fullChanged();
}

void AttachmentImages::cancelFull() {
    ++m_fullRevision;
    if (auto cancel = std::exchange(m_cancelFullRequest, {}))
        cancel();
    m_fullSource = QUrl();
    m_fullFailed = false;
    QMutexLocker lock(&m_cache->mutex);
    m_cache->fullImage = QImage();
    m_cache->fullKey.clear();
}

void AttachmentImages::startFullRequest() {
    if (m_fullId.isEmpty() || m_cancelFullRequest || m_fullDecodingRevision != 0)
        return;
    const auto revision = m_fullRevision.load();
    m_cancelFullRequest = m_backend.fetchFullImage(m_fullId, [guard = QPointer<AttachmentImages>(this), revision](QByteArray bytes) {
        if (!guard || revision != guard->m_fullRevision)
            return;
        guard->m_cancelFullRequest = {};
        if (bytes.isEmpty() || bytes.size() > maxFullEncodedBytes)
            guard->failFull();
        else
            guard->decodeFull(revision, std::move(bytes));
    });
    if (!m_cancelFullRequest)
        failFull();
}

void AttachmentImages::decodeFull(quint64 revision, QByteArray bytes) {
    m_fullDecodingRevision = revision;
    m_workers.start([this, revision, bytes = std::move(bytes)] {
        QImage image;
        if (revision == m_fullRevision.load())
            image = decodeRaster(bytes, DecodeSize::Full);
        if (revision != m_fullRevision.load())
            image = QImage();
        QMetaObject::invokeMethod(this, [this, revision, image = std::move(image)]() mutable {
            completeFull(revision, std::move(image));
        }, Qt::QueuedConnection);
    }, 1);
}

void AttachmentImages::completeFull(quint64 revision, QImage image) {
    if (m_fullDecodingRevision != revision)
        return;
    m_fullDecodingRevision = 0;
    if (revision != m_fullRevision) {
        // A superseded decode cannot be interrupted. Start only the current request now.
        startFullRequest();
        return;
    }
    if (image.isNull()) {
        failFull();
        return;
    }
    const auto cacheKey = "full/" + QString::number(revision);
    {
        QMutexLocker lock(&m_cache->mutex);
        m_cache->fullKey = cacheKey;
        m_cache->fullImage = std::move(image);
    }
    m_fullSource = QUrl("image://attachments/" + cacheKey);
    emit fullChanged();
}

void AttachmentImages::failFull() {
    m_fullFailed = true;
    emit fullChanged();
}

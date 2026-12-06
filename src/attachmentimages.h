#pragma once

#include <QObject>
#include <QPointer>
#include <QQueue>
#include <QSet>
#include <QStringList>
#include <QThreadPool>
#include <QUrl>

#include <atomic>
#include <functional>
#include <memory>

class AttachmentMedia;
class Backend;
class QImage;
class QQuickImageProvider;

class AttachmentImages : public QObject {
    Q_OBJECT
    Q_PROPERTY(QUrl fullSource READ fullSource NOTIFY fullChanged)
    Q_PROPERTY(bool fullFailed READ fullFailed NOTIFY fullChanged)

public:
    // Video tiles get their poster frame from media; without it they get none.
    explicit AttachmentImages(Backend &backend, AttachmentMedia *media = nullptr, QObject *parent = nullptr);
    ~AttachmentImages() override;

    QQuickImageProvider *createProvider() const;
    Q_INVOKABLE void request(const QString &id);
    Q_INVOKABLE QUrl source(const QString &id) const;
    Q_INVOKABLE bool failed(const QString &id) const;
    QUrl fullSource() const { return m_fullSource; }
    bool fullFailed() const { return m_fullFailed; }
    Q_INVOKABLE void openFull(const QString &id);
    Q_INVOKABLE void closeFull();

signals:
    void changed(const QString &id);
    void fullChanged();

private:
    struct Cache;
    class Provider;

    void reset();
    void updateOpenConversations();
    void startQueued();
    void decode(const QString &id, quint64 generation, QByteArray bytes);
    void complete(const QString &id, quint64 generation, QImage image);
    void recordFailure(const QString &id);
    bool hasPreview(const QString &id) const;
    QString key(const QString &id) const;
    void cancelFull();
    void startFullRequest();
    void decodeFull(quint64 revision, QByteArray bytes);
    void completeFull(quint64 revision, QImage image);
    void failFull();

    Backend &m_backend;
    const QPointer<AttachmentMedia> m_media;
    const std::shared_ptr<Cache> m_cache;
    QStringList m_paneIds;
    QQueue<QString> m_queued;
    QSet<QString> m_pending;
    QQueue<QString> m_failureOrder;
    QSet<QString> m_failures;
    quint64 m_generation = 0;
    int m_active = 0;
    std::function<void()> m_cancelFullRequest;
    QString m_fullId;
    QUrl m_fullSource;
    std::atomic<quint64> m_fullRevision{0};
    quint64 m_fullDecodingRevision = 0;
    bool m_fullFailed = false;
    QThreadPool m_workers;
};

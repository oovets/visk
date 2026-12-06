#pragma once

#include <QObject>
#include <QQueue>
#include <QSet>
#include <QThreadPool>
#include <QUrl>

#include <memory>

class Backend;
class QImage;
class QQuickImageProvider;

class AttachmentImages : public QObject {
    Q_OBJECT

public:
    explicit AttachmentImages(Backend &backend, QObject *parent = nullptr);
    ~AttachmentImages() override;

    QQuickImageProvider *createProvider() const;
    Q_INVOKABLE void request(const QString &id);
    Q_INVOKABLE QUrl source(const QString &id) const;
    Q_INVOKABLE bool failed(const QString &id) const;

signals:
    void changed(const QString &id);

private:
    struct Cache;
    class Provider;

    void reset();
    void discardQueued();
    void startQueued();
    void decode(const QString &id, quint64 generation, QByteArray bytes);
    void complete(const QString &id, quint64 generation, QImage image);
    QString key(const QString &id) const;

    Backend &m_backend;
    const std::shared_ptr<Cache> m_cache;
    QString m_chatId;
    QQueue<QString> m_queued;
    QSet<QString> m_pending;
    QQueue<QString> m_failureOrder;
    QSet<QString> m_failures;
    quint64 m_generation = 0;
    int m_active = 0;
    QThreadPool m_workers;
};

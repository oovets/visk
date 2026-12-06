#pragma once

#include <QHash>
#include <QObject>
#include <QStringList>
#include <QUrl>

#include <functional>
#include <memory>

class Backend;
class QTemporaryDir;

// Downloads video and audio attachments, from BlueBubbles or through the
// Telegram helper, into a private folder that is removed with the app, checks
// each with ffprobe, and hands the file to the player and to ffmpeg for a
// poster frame.
class AttachmentMedia : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString id READ id NOTIFY changed)
    Q_PROPERTY(QString kind READ kind NOTIFY changed)
    Q_PROPERTY(QString name READ name NOTIFY changed)
    Q_PROPERTY(QUrl source READ source NOTIFY changed)
    Q_PROPERTY(bool loading READ loading NOTIFY changed)
    Q_PROPERTY(bool failed READ failed NOTIFY changed)
    Q_PROPERTY(bool tooLarge READ tooLarge NOTIFY changed)
    Q_PROPERTY(qreal progress READ progress NOTIFY progressChanged)

public:
    explicit AttachmentMedia(Backend &backend, QObject *parent = nullptr,
                             const QString &ffmpeg = QStringLiteral("ffmpeg"),
                             const QString &ffprobe = QStringLiteral("ffprobe"));
    ~AttachmentMedia() override;

    QString id() const { return m_id; }
    QString kind() const { return m_kind; }
    QString name() const { return m_name; }
    QUrl source() const { return m_source; }
    bool loading() const { return !m_id.isEmpty() && m_source.isEmpty() && !m_failed; }
    bool failed() const { return m_failed; }
    bool tooLarge() const { return m_tooLarge; }
    qreal progress() const { return m_progress; }

    Q_INVOKABLE void open(const QString &id);
    Q_INVOKABLE void close();

    // Starts a poster frame for a video small enough to fetch unasked. Returns
    // false when there will be none, and calls finished with PNG bytes, or
    // nothing when it failed.
    bool poster(const QString &id, std::function<void(QByteArray)> finished);

    static constexpr qint64 posterDownloadLimit = 64 * 1024 * 1024;
    static constexpr qint64 playbackDownloadLimit = 512 * 1024 * 1024;

signals:
    void changed();
    void progressChanged();

private:
    using Waiter = std::function<void(bool)>;
    struct Entry {
        QString path;
        std::function<void()> cancel;
        QHash<quint64, Waiter> waiters;
        qint64 bytes = 0;
        quint64 used = 0;
        bool ready = false;
        bool hasVideo = false;
    };

    quint64 fetch(const QString &id, Waiter done);
    void forget(const QString &id, quint64 token);
    void downloaded(const QString &id, bool ok);
    void probed(const QString &id, bool ok, bool hasVideo);
    void finish(const QString &id, bool ok);
    void evict();
    void reset();
    void updateOpenConversations();
    void setProgress(qreal progress);

    Backend &m_backend;
    const QString m_ffmpeg;
    const QString m_ffprobe;
    std::unique_ptr<QTemporaryDir> m_dir;
    QHash<QString, Entry> m_entries;
    quint64 m_nextToken = 0;
    quint64 m_downloads = 0;
    quint64 m_clock = 0;
    quint64 m_generation = 0;
    QString m_id;
    QString m_kind;
    QString m_name;
    QUrl m_source;
    quint64 m_playerToken = 0;
    qreal m_progress = 0;
    bool m_failed = false;
    bool m_tooLarge = false;
};

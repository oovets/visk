#include "attachmentmedia.h"

#include "backend.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QProcess>
#include <QStandardPaths>
#ifdef Q_OS_MACOS
#include <QMimeDatabase>
#endif
#include <QTemporaryDir>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace {

constexpr qint64 cacheLimit = 1024LL * 1024 * 1024;
constexpr qint64 posterOutputLimit = 12 * 1024 * 1024;
constexpr int probeTimeout = 15000;
constexpr int posterTimeout = 20000;
constexpr int posterEdge = 640;

// Media arrives from other people. Only these demuxers may read it, and only
// from the downloaded file, so a playlist dressed up as a video cannot make
// ffmpeg or the player fetch a URL or read another local file.
const QString allowedFormats = QStringLiteral("mov,matroska,mp3,ogg,wav,caf,aac,flac,amr");

QStringList guardedInput(const QString &path) {
    return {"-protocol_whitelist", "file", "-format_whitelist", allowedFormats, "-i", path};
}

QString mediaTool(const QString &program) {
#ifdef Q_OS_MACOS
    if (program == u"ffmpeg" || program == u"ffprobe") {
        const auto onPath = QStandardPaths::findExecutable(program);
        if (!onPath.isEmpty())
            return onPath;
        // Finder launches do not inherit Homebrew's shell PATH.
        const auto brewed = QStandardPaths::findExecutable(program, {"/opt/homebrew/bin", "/usr/local/bin"});
        if (!brewed.isEmpty())
            return brewed;
    }
#endif
    return program;
}

// Runs a tool with a deadline and hands back its standard output, or nothing
// when it failed, ran too long or printed more than the limit.
void runTool(QObject *context, const QString &program, const QStringList &arguments, int timeout,
             qint64 outputLimit, std::function<void(bool, QByteArray)> finished) {
    auto *process = new QProcess(context);
    process->setProcessChannelMode(QProcess::SeparateChannels);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardErrorFile(QProcess::nullDevice());
    auto output = std::make_shared<QByteArray>();
    auto done = std::make_shared<bool>(false);
    const auto complete = [process, done, finished](bool ok, QByteArray bytes) {
        if (*done)
            return;
        *done = true;
        process->deleteLater();
        finished(ok, std::move(bytes));
    };
    QObject::connect(process, &QProcess::readyReadStandardOutput, process, [process, output, outputLimit] {
        output->append(process->readAllStandardOutput());
        if (output->size() > outputLimit)
            process->kill();
    });
    QObject::connect(process, &QProcess::finished, process, [process, output, outputLimit, complete](int code, QProcess::ExitStatus status) {
        output->append(process->readAllStandardOutput());
        const bool ok = status == QProcess::NormalExit && code == 0 && output->size() <= outputLimit;
        complete(ok, ok ? std::move(*output) : QByteArray());
    });
    QObject::connect(process, &QProcess::errorOccurred, process, [complete](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            complete(false, {});
    });
    QTimer::singleShot(timeout, process, [process] { process->kill(); });
    process->start(program, arguments);
}

}

AttachmentMedia::AttachmentMedia(Backend &backend, QObject *parent, const QString &ffmpeg, const QString &ffprobe)
    : QObject(parent), m_backend(backend), m_ffmpeg(mediaTool(ffmpeg)), m_ffprobe(mediaTool(ffprobe)) {
    connect(&backend, &Backend::configuredChanged, this, &AttachmentMedia::reset);
    connect(&backend, &Backend::panesChanged, this, &AttachmentMedia::updateOpenConversations);
}

AttachmentMedia::~AttachmentMedia() {
    // Aborting a download can call back at once; the new generation makes
    // those callbacks ignore this half-destroyed object.
    ++m_generation;
    for (auto &entry : m_entries)
        if (auto cancel = std::exchange(entry.cancel, {}))
            cancel();
}

void AttachmentMedia::open(const QString &id) {
    if (id == m_id && !m_failed)
        return;
    close();
    const auto info = m_backend.attachmentInfo(id);
    const auto kind = info.value("kind").toString();
    if (kind != "video" && kind != "audio")
        return;
    m_id = id;
    m_kind = kind;
    m_name = info.value("name").toString();
    m_progress = 0;
    m_failed = false;
    m_tooLarge = info.value("size").toLongLong() > playbackDownloadLimit;
    if (m_tooLarge || !info.value("playable").toBool()) {
        m_failed = true;
        emit changed();
        emit progressChanged();
        return;
    }
    emit changed();
    emit progressChanged();

    // A file that failed before is tried again when it is opened again.
    if (const auto entry = m_entries.constFind(id); entry != m_entries.cend() && !entry->ready && !entry->cancel)
        m_entries.erase(entry);
    m_playerToken = fetch(id, [this, id](bool ok) {
        if (id != m_id)
            return;
        m_playerToken = 0;
        const auto entry = m_entries.constFind(id);
        if (ok && entry != m_entries.cend()) {
            m_source = QUrl::fromLocalFile(entry->path);
            setProgress(1);
        } else {
            m_failed = true;
        }
        emit changed();
    });
}

void AttachmentMedia::close() {
    if (m_id.isEmpty())
        return;
    const auto id = std::exchange(m_id, {});
    if (const auto token = std::exchange(m_playerToken, 0))
        forget(id, token);
    m_kind.clear();
    m_name.clear();
    m_source = QUrl();
    m_failed = false;
    m_tooLarge = false;
    m_progress = 0;
    emit changed();
    emit progressChanged();
    evict();
}

bool AttachmentMedia::poster(const QString &id, std::function<void(QByteArray)> finished) {
    const auto info = m_backend.attachmentInfo(id);
    const auto size = info.value("size").toLongLong();
    if (info.value("kind") != "video" || !info.value("playable").toBool() || size <= 0 || size > posterDownloadLimit)
        return false;

    const auto generation = m_generation;
    const QPointer<AttachmentMedia> guard(this);
    fetch(id, [guard, id, generation, finished = std::move(finished)](bool ok) mutable {
        if (!guard || guard->m_generation != generation)
            return;
        const auto entry = guard->m_entries.constFind(id);
        if (!ok || entry == guard->m_entries.cend() || !entry->hasVideo) {
            finished({});
            return;
        }
        auto arguments = QStringList{"-nostdin", "-v", "error"} + guardedInput(entry->path);
        arguments << "-frames:v" << "1"
                  << "-vf" << QString("scale=w='min(%1,iw)':h='min(%1,ih)':force_original_aspect_ratio=decrease").arg(posterEdge)
                  << "-f" << "image2pipe" << "-c:v" << "png" << "-";
        runTool(guard, guard->m_ffmpeg, arguments, posterTimeout, posterOutputLimit,
                [guard, generation, finished = std::move(finished)](bool ok, QByteArray png) {
            if (guard && guard->m_generation == generation)
                finished(ok ? std::move(png) : QByteArray());
        });
    });
    return true;
}

quint64 AttachmentMedia::fetch(const QString &id, Waiter done) {
    const auto token = ++m_nextToken;
    auto entry = m_entries.find(id);
    if (entry != m_entries.end()) {
        entry->used = ++m_clock;
        if (entry->ready) {
            done(true);
            return 0;
        }
        if (entry->cancel) {
            entry->waiters.insert(token, std::move(done));
            return token;
        }
        // It failed before; poster requests do not retry on their own.
        done(false);
        return 0;
    }

    if (!m_dir) {
        // Private messages: keep them out of /tmp and remove them when Visk quits.
        const auto base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        QDir().mkpath(base);
        m_dir = std::make_unique<QTemporaryDir>(base + "/media-XXXXXX");
        if (!m_dir->isValid())
            m_dir.reset();
    }
    if (!m_dir) {
        done(false);
        return 0;
    }

    Entry fresh;
    fresh.used = ++m_clock;
    // A canceled download may still be winding down in the Telegram helper,
    // so a new one never reuses its file name.
    fresh.path = m_dir->filePath(QString::fromLatin1(
        QCryptographicHash::hash(id.toUtf8(), QCryptographicHash::Sha256).toHex()) + '-' + QString::number(++m_downloads));
    entry = m_entries.insert(id, std::move(fresh));
    entry->waiters.insert(token, std::move(done));

    const QPointer<AttachmentMedia> guard(this);
    const auto generation = m_generation;
    auto cancel = m_backend.downloadAttachment(id, entry->path, playbackDownloadLimit,
                                               [guard, id, generation](bool ok) {
        if (guard && guard->m_generation == generation)
            guard->downloaded(id, ok);
    }, [guard, id, generation](qint64 received, qint64 total) {
        if (guard && guard->m_generation == generation && id == guard->m_id && total > 0)
            guard->setProgress(qBound(0.0, qreal(received) / qreal(total), 0.99));
    });
    entry = m_entries.find(id);
    if (!cancel) {
        finish(id, false);
        return 0;
    }
    entry->cancel = std::move(cancel);
    return token;
}

void AttachmentMedia::forget(const QString &id, quint64 token) {
    auto entry = m_entries.find(id);
    if (entry == m_entries.end() || !entry->waiters.remove(token) || !entry->waiters.isEmpty() || !entry->cancel)
        return;
    // Nobody waits for this download any more: stop it rather than fetch a
    // large video for nothing.
    auto cancel = std::exchange(entry->cancel, {});
    const auto path = entry->path;
    m_entries.erase(entry);
    cancel();
    QFile::remove(path);
}

void AttachmentMedia::downloaded(const QString &id, bool ok) {
    auto entry = m_entries.find(id);
    if (entry == m_entries.end())
        return;
    entry->bytes = QFileInfo(entry->path).size();
    if (!ok || entry->bytes <= 0) {
        finish(id, false);
        return;
    }

    const auto path = entry->path;
    const auto generation = m_generation;
    const QPointer<AttachmentMedia> guard(this);
#ifdef Q_OS_MACOS
    const auto probeFields = QStringLiteral("stream=codec_type:format=format_name:format_tags=major_brand");
#else
    const auto probeFields = QStringLiteral("stream=codec_type");
#endif
    auto arguments = QStringList{"-v", "error", "-protocol_whitelist", "file", "-format_whitelist", allowedFormats,
                                 "-show_entries", probeFields, "-of", "json", path};
    runTool(this, m_ffprobe, arguments, probeTimeout, 1024 * 1024, [guard, id, generation](bool ok, QByteArray json) {
        if (!guard || guard->m_generation != generation)
            return;
        auto entry = guard->m_entries.find(id);
        if (entry == guard->m_entries.end())
            return;
        bool hasVideo = false;
        bool hasAudio = false;
        const auto probe = QJsonDocument::fromJson(json).object();
        const auto streams = probe.value("streams").toArray();
        for (const auto &stream : streams) {
            const auto type = stream.toObject().value("codec_type").toString();
            hasVideo = hasVideo || type == "video";
            hasAudio = hasAudio || type == "audio";
        }
        ok = ok && (hasVideo || hasAudio);
#ifdef Q_OS_MACOS
        // AVFoundation needs a file extension. Use the probed contents, since
        // the attachment's supplied name may be missing or wrong.
        if (ok) {
            auto suffix = QMimeDatabase().mimeTypeForFile(entry->path, QMimeDatabase::MatchContent).preferredSuffix();
            const auto format = probe.value("format").toObject();
            const auto brand = format.value("tags").toObject().value("major_brand").toString().trimmed();
            if (format.value("format_name").toString().startsWith("mov,")) {
                if (brand.isEmpty() || brand == u"qt")
                    suffix = QStringLiteral("mov");
                else if (brand.startsWith("3g"))
                    suffix = brand.startsWith("3g2") ? QStringLiteral("3g2") : QStringLiteral("3gp");
                else
                    suffix = hasVideo ? QStringLiteral("mp4") : QStringLiteral("m4a");
            }
            if (!suffix.isEmpty()) {
                const auto typedPath = entry->path + '.' + suffix;
                if (QFile::rename(entry->path, typedPath))
                    entry->path = typedPath;
            }
        }
#endif
        entry->hasVideo = hasVideo;
        guard->finish(id, ok);
    });
}

void AttachmentMedia::finish(const QString &id, bool ok) {
    auto entry = m_entries.find(id);
    if (entry == m_entries.end())
        return;
    entry->cancel = {};
    entry->ready = ok;
    if (!ok)
        QFile::remove(entry->path);
    const auto waiters = std::exchange(entry->waiters, {});
    for (const auto &waiter : waiters)
        waiter(ok);
    evict();
}

void AttachmentMedia::evict() {
    qint64 total = 0;
    QList<std::pair<quint64, QString>> candidates;
    for (auto entry = m_entries.cbegin(); entry != m_entries.cend(); ++entry) {
        total += entry->bytes;
        if (entry->ready && entry.key() != m_id)
            candidates.append({entry->used, entry.key()});
    }
    std::sort(candidates.begin(), candidates.end());
    for (const auto &[used, id] : std::as_const(candidates)) {
        if (total <= cacheLimit)
            break;
        const auto entry = m_entries.constFind(id);
        total -= entry->bytes;
        QFile::remove(entry->path);
        m_entries.erase(entry);
    }
}

void AttachmentMedia::reset() {
    ++m_generation;
    m_playerToken = 0;
    close();
    for (auto &entry : m_entries)
        if (auto cancel = std::exchange(entry.cancel, {}))
            cancel();
    m_entries.clear();
    m_dir.reset();
}

void AttachmentMedia::updateOpenConversations() {
    if (!m_id.isEmpty() && m_backend.attachmentInfo(m_id).isEmpty())
        close();
}

void AttachmentMedia::setProgress(qreal progress) {
    if (qFuzzyCompare(progress + 1, m_progress + 1))
        return;
    m_progress = progress;
    emit progressChanged();
}

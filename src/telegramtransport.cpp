#include "telegramtransport.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPointer>
#include <QProcessEnvironment>

#include <algorithm>
#include <limits>
#include <utility>

namespace {

constexpr int startupTimeout = 60000;
constexpr int responseTimeout = 40000;
constexpr int attachmentTimeout = 70000;
// The helper gives up on a save after 30 minutes; this is its backstop.
constexpr int saveTimeout = 31 * 60 * 1000;
constexpr qsizetype readChunk = 64 * 1024;
constexpr qsizetype maxRequestFrame = 64 * 1024;
constexpr qsizetype maxQueuedBytes = 256 * 1024;
// A 48 MiB image occupies 64 MiB in base64, plus the JSON envelope.
constexpr qsizetype maxResponseFrame = 64 * 1024 * 1024 + 1024;
constexpr qsizetype maxRequests = 64;

} // namespace

TelegramTransport::TelegramTransport(QObject *parent)
    : TelegramTransport(QString(), parent) {}

TelegramTransport::TelegramTransport(QString executable, QObject *parent)
    : QObject(parent), m_executable(std::move(executable)) {
    m_process.setStandardErrorFile(QProcess::nullDevice());
    m_startTimeout.setSingleShot(true);
    m_requestTimeout.setSingleShot(true);
    connect(&m_process, &QProcess::readyReadStandardOutput, this, &TelegramTransport::readOutput);
    connect(&m_process, &QProcess::finished, this, [this] {
        processFinished(QStringLiteral("unavailable"));
    });
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            processFinished(QStringLiteral("helper_missing"));
        else if (error == QProcess::ReadError || error == QProcess::WriteError)
            fail(QStringLiteral("unavailable"));
    });
    connect(&m_startTimeout, &QTimer::timeout, this, [this] { fail(QStringLiteral("timeout")); });
    connect(&m_requestTimeout, &QTimer::timeout, this, &TelegramTransport::expireRequests);
}

TelegramTransport::~TelegramTransport() {
    m_process.disconnect(this);
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(1000);
    }
}

QString TelegramTransport::bundledExecutable() {
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("visk-telegram"));
}

void TelegramTransport::start() {
    if (m_running)
        return;
    if (m_process.state() != QProcess::NotRunning) {
        m_startQueued = true;
        return;
    }

    m_startQueued = false;
    const auto executable = m_executable.isEmpty() ? bundledExecutable() : m_executable;
    const QFileInfo program(executable);
    if (!program.isAbsolute() || !program.isFile() || !program.isExecutable()) {
        emit disconnected(QStringLiteral("helper_missing"));
        return;
    }

    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove(QStringLiteral("BB_PASSWORD"));
    environment.remove(QStringLiteral("BB_SERVER_URL"));
    m_process.setProcessEnvironment(environment);
    ++m_generation;
    m_running = true;
    m_startTimeout.start(startupTimeout);
    m_process.start(executable, {QStringLiteral("serve")});
}

void TelegramTransport::stop() {
    m_startQueued = false;
    reset(QStringLiteral("unavailable"));
}

void TelegramTransport::request(const QString &method, QJsonObject args, Completion done) {
    if (!m_available || m_process.state() != QProcess::Running) {
        failLater(std::move(done), QStringLiteral("unavailable"));
        return;
    }
    if (m_requests.size() >= maxRequests) {
        failLater(std::move(done), QStringLiteral("busy"));
        return;
    }

    do {
        if (m_nextId == std::numeric_limits<int>::max())
            m_nextId = 0;
        ++m_nextId;
    } while (m_requests.contains(m_nextId));
    args.insert(QStringLiteral("id"), m_nextId);
    args.insert(QStringLiteral("method"), method);
    auto frame = QJsonDocument(args).toJson(QJsonDocument::Compact);
    if (method.isEmpty() || frame.size() >= maxRequestFrame) {
        failLater(std::move(done), QStringLiteral("invalid_request"));
        return;
    }
    frame.append('\n');
    if (m_process.bytesToWrite() > maxQueuedBytes - frame.size()) {
        failLater(std::move(done), QStringLiteral("busy"));
        return;
    }

    const int timeout = method == u"saveAttachment" ? saveTimeout
                      : method == u"attachment" ? attachmentTimeout : responseTimeout;
    m_requests.insert(m_nextId, {QDeadlineTimer(timeout), std::move(done)});
    if (m_process.write(frame) != frame.size()) {
        fail(QStringLiteral("unavailable"));
        return;
    }
    armDeadline();
}

void TelegramTransport::reset(const QString &error) {
    ++m_generation;
    m_running = false;
    m_available = false;
    m_startTimeout.stop();
    m_requestTimeout.stop();
    m_partialFrame.clear();
    if (m_process.state() != QProcess::NotRunning)
        m_process.kill();

    auto requests = std::exchange(m_requests, {});
    for (auto &request : requests)
        failLater(std::move(request.done), error);
}

void TelegramTransport::fail(const QString &error) {
    if (!m_running)
        return;
    reset(error);
    emit disconnected(error);
}

void TelegramTransport::processFinished(const QString &error) {
    const auto generation = m_generation;
    QPointer<TelegramTransport> guard(this);
    readOutput();
    if (!guard)
        return;
    if (generation == m_generation)
        fail(error);
    if (guard && !m_running && m_startQueued)
        start();
}

void TelegramTransport::readOutput() {
    const auto generation = m_generation;
    QPointer<TelegramTransport> guard(this);
    while (m_running && m_process.bytesAvailable() > 0) {
        const auto chunk = m_process.read(readChunk);
        if (chunk.isEmpty())
            return;

        for (qsizetype offset = 0; offset < chunk.size();) {
            const auto newline = chunk.indexOf('\n', offset);
            const auto end = newline < 0 ? chunk.size() : newline;
            const auto length = end - offset;
            if (m_partialFrame.size() > maxResponseFrame - length) {
                fail(QStringLiteral("protocol_error"));
                return;
            }
            m_partialFrame.append(chunk.constData() + offset, length);
            if (newline < 0)
                break;

            handleFrame(std::exchange(m_partialFrame, {}));
            if (!guard || generation != m_generation)
                return;
            offset = newline + 1;
        }
    }
}

void TelegramTransport::handleFrame(const QByteArray &frame) {
    const auto document = QJsonDocument::fromJson(frame);
    if (!document.isObject()) {
        fail(QStringLiteral("protocol_error"));
        return;
    }
    const auto message = document.object();
    const auto event = message.value(QStringLiteral("event")).toString();
    if (event == u"ready") {
        const auto available = message.value(QStringLiteral("available"));
        if (!available.isBool()) {
            fail(QStringLiteral("protocol_error"));
            return;
        }
        m_startTimeout.stop();
        if (!available.toBool()) {
            stop();
            emit ready(false, message.value(QStringLiteral("error")).toString(QStringLiteral("unavailable")));
        } else if (!m_available) {
            m_available = true;
            emit ready(true, {});
        }
        return;
    }
    if (!m_available)
        return;
    const auto data = message.value(QStringLiteral("data"));
    if (!event.isEmpty()) {
        emit eventReceived(event, data.toObject());
        return;
    }

    const auto id = message.value(QStringLiteral("id")).toInt();
    const auto request = m_requests.find(id);
    if (request == m_requests.end())
        return;
    auto done = std::move(request->done);
    m_requests.erase(request);
    armDeadline();
    auto error = message.value(QStringLiteral("error")).toString();
    if (error.isEmpty() && data.isUndefined())
        error = QStringLiteral("protocol_error");
    if (done)
        done(data, std::move(error));
}

void TelegramTransport::armDeadline() {
    if (m_requests.isEmpty()) {
        m_requestTimeout.stop();
        return;
    }
    qint64 earliest = saveTimeout;
    for (const auto &request : std::as_const(m_requests))
        earliest = std::min(earliest, request.deadline.remainingTime());
    m_requestTimeout.start(static_cast<int>(earliest));
}

void TelegramTransport::expireRequests() {
    for (auto it = m_requests.begin(); it != m_requests.end();) {
        if (it->deadline.hasExpired()) {
            auto done = std::move(it->done);
            it = m_requests.erase(it);
            failLater(std::move(done), QStringLiteral("timeout"));
        } else {
            ++it;
        }
    }
    armDeadline();
}

void TelegramTransport::failLater(Completion done, QString error) {
    if (done)
        QTimer::singleShot(0, this, [done = std::move(done), error = std::move(error)] { done({}, error); });
}

#pragma once

#include <QByteArray>
#include <QDeadlineTimer>
#include <QHash>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>

#include <functional>

class TelegramTransport final : public QObject {
    Q_OBJECT

public:
    using Completion = std::function<void(QJsonValue, QString)>;

    explicit TelegramTransport(QObject *parent = nullptr);
    explicit TelegramTransport(QString executable, QObject *parent = nullptr);
    ~TelegramTransport() override;

    static QString bundledExecutable();
    void start();
    void stop();
    bool running() const { return m_running || m_startQueued; }
    void request(const QString &method, QJsonObject args, Completion done);

signals:
    void ready(bool available, const QString &error);
    void eventReceived(const QString &event, const QJsonObject &data);
    void disconnected(const QString &error);

private:
    struct Request {
        QDeadlineTimer deadline;
        Completion done;
    };

    void reset(const QString &error);
    void fail(const QString &error);
    void processFinished(const QString &error);
    void readOutput();
    void handleFrame(const QByteArray &frame);
    void armDeadline();
    void expireRequests();
    void failLater(Completion done, QString error);

    QString m_executable;
    QProcess m_process;
    QTimer m_startTimeout;
    QTimer m_requestTimeout;
    QHash<int, Request> m_requests;
    QByteArray m_partialFrame;
    quint64 m_generation = 0;
    int m_nextId = 0;
    bool m_running = false;
    bool m_startQueued = false;
    bool m_available = false;
};

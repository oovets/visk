#pragma once

#include <QByteArray>
#include <QObject>
#include <QUrl>

#include <memory>

class WebSocketTransport final : public QObject {
    Q_OBJECT

public:
    explicit WebSocketTransport(QObject *parent = nullptr);
    ~WebSocketTransport() override;

    void open(const QUrl &url);
    void close();
    void send(const QByteArray &packet);

signals:
    void packetReceived(const QByteArray &packet);
    void disconnected(bool rejected);

private:
    struct State;
    std::unique_ptr<State> m_state;
};

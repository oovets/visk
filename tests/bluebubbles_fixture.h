#pragma once

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUrlQuery>

class BlueBubblesFixture : public QTcpServer {
public:
    static constexpr auto chatId = "iMessage;-;test@example.invalid";
    static constexpr auto password = "test+pass&word%";

    BlueBubblesFixture() {
        connect(this, &QTcpServer::newConnection, this, [this] {
            auto *socket = nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, bytes = QByteArray()]() mutable {
                bytes += socket->readAll();
                const qsizetype headerEnd = bytes.indexOf("\r\n\r\n");
                if (headerEnd < 0)
                    return;
                const QList<QByteArray> headers = bytes.left(headerEnd).split('\n');
                qsizetype size = 0;
                for (const auto &header : headers)
                    if (header.toLower().startsWith("content-length:"))
                        size = header.mid(15).trimmed().toInt();
                if (bytes.size() < headerEnd + 4 + size)
                    return;
                const auto request = headers.first().trimmed().split(' ');
                route(socket, request.value(0), QUrl::fromEncoded(request.value(1)),
                      bytes.mid(headerEnd + 4, size));
            });
        });
    }

    QString url() const { return QString("http://127.0.0.1:%1").arg(serverPort()); }
    bool canPublish() const { return !m_poll.isNull(); }
    QJsonObject sent;
    int sends = 0;
    bool failSend = false;
    bool gotPong = false;

    void publish(const QString &id, const QString &text) {
        const QJsonObject entry{{"guid", id}, {"chatGuid", chatId}, {"text", text},
                                {"dateCreated", 1700000009000LL}, {"isFromMe", false}};
        const auto packet = QJsonDocument(QJsonArray{"new-message", entry}).toJson(QJsonDocument::Compact);
        answer(m_poll, QByteArray("2\x1e") + "42" + packet);
        m_poll.clear();
    }

private:
    static void answer(QTcpSocket *socket, const QByteArray &body, const QByteArray &status = "200 OK") {
        socket->write("HTTP/1.1 " + status + "\r\nConnection: close\r\nContent-Type: application/json\r\nContent-Length: "
                      + QByteArray::number(body.size()) + "\r\n\r\n" + body);
        socket->disconnectFromHost();
    }

    void route(QTcpSocket *socket, const QByteArray &method, const QUrl &url, const QByteArray &body) {
        const QUrlQuery query(url);
        const QString path = url.path();
        if (query.queryItemValue("guid", QUrl::FullyDecoded) != password
            && query.queryItemValue("password", QUrl::FullyDecoded) != password) {
            answer(socket, "{}", "401 Unauthorized");
        } else if (path == "/api/v1/chat/query" && method == "POST") {
            answer(socket, R"({"status":200,"data":{"chats":[{"guid":"iMessage;-;test@example.invalid",
                "displayName":"Test conversation","lastMessage":{"text":"Hello","dateCreated":1700000008000}}]}})");
        } else if (path == QString("/api/v1/chat/%1/message").arg(chatId) && method == "GET") {
            answer(socket, R"({"status":200,"data":[{"guid":"initial","text":"Hello","dateCreated":1700000008000,
                "isFromMe":false,"handle":{"address":"test@example.invalid"}}]})");
        } else if (path == "/api/v1/message/text" && method == "POST") {
            ++sends;
            sent = QJsonDocument::fromJson(body).object();
            const QJsonObject entry{{"guid", "sent"}, {"text", sent.value("message")},
                                    {"dateCreated", 1700000010000LL}, {"isFromMe", true}};
            if (failSend)
                answer(socket, "{}", "500 Internal Server Error");
            else
                answer(socket, QJsonDocument(QJsonObject{{"status", 200}, {"data", entry}}).toJson());
        } else if (path == "/socket.io/" && method == "GET" && !query.hasQueryItem("sid")) {
            answer(socket, R"(0{"sid":"engine","upgrades":[],"pingInterval":25000,"pingTimeout":20000})");
        } else if (path == "/socket.io/" && method == "POST" && body == "40") {
            answer(socket, "ok");
            if (m_poll) {
                answer(m_poll, R"(40{"sid":"socket"})");
                m_poll.clear();
            } else {
                m_connectRequested = true;
            }
        } else if (path == "/socket.io/" && method == "GET" && m_connectRequested) {
            answer(socket, R"(40{"sid":"socket"})");
            m_connectRequested = false;
        } else if (path == "/socket.io/" && method == "GET") {
            m_poll = socket;
        } else if (path == "/socket.io/" && method == "POST" && body == "3") {
            gotPong = true;
            answer(socket, "ok");
        } else if (path == "/api/v1/contact/query") {
            answer(socket, R"({"status":200,"data":[]})");
        } else if (path == "/api/v1/ping") {
            answer(socket, R"({"status":200,"data":"pong"})");
        } else {
            answer(socket, "{}", "404 Not Found");
        }
    }

    QPointer<QTcpSocket> m_poll;
    bool m_connectRequested = false;
};

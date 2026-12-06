#pragma once

#include <QCryptographicHash>
#include <QHash>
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
            socket->setReadBufferSize(64 * 1024);
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, this, [this, socket, bytes = QByteArray(), upgraded = false]() mutable {
                bytes += socket->readAll();
                if (bytes.size() > 64 * 1024) {
                    socket->abort();
                    return;
                }
                if (upgraded) {
                    readFrames(socket, bytes);
                    return;
                }
                const qsizetype headerEnd = bytes.indexOf("\r\n\r\n");
                if (headerEnd < 0)
                    return;
                const QList<QByteArray> headers = bytes.left(headerEnd).split('\n');
                QHash<QByteArray, QByteArray> fields;
                for (const auto &header : headers) {
                    const auto colon = header.indexOf(':');
                    if (colon >= 0)
                        fields.insert(header.left(colon).trimmed().toLower(), header.mid(colon + 1).trimmed());
                }
                const qsizetype size = fields.value("content-length").toInt();
                if (size < 0 || size > 64 * 1024) {
                    socket->abort();
                    return;
                }
                if (bytes.size() < headerEnd + 4 + size)
                    return;
                const auto request = headers.first().trimmed().split(' ');
                const auto url = QUrl::fromEncoded(request.value(1));
                if (url.path() == "/socket.io/") {
                    ++socketRequests;
                    webSocketTarget = request.value(1);
                    upgraded = upgrade(socket, request.value(0), QUrlQuery(url), fields);
                    if (upgraded) {
                        bytes.remove(0, headerEnd + 4 + size);
                        readFrames(socket, bytes);
                    }
                } else {
                    route(socket, request.value(0), url, bytes.mid(headerEnd + 4, size));
                    bytes.clear();
                }
            });
        });
    }

    QString url() const { return QString("http://127.0.0.1:%1").arg(serverPort()); }
    bool canPublish() const { return !m_webSocket.isNull() && m_namespaceJoined; }
    void dropLiveSocket() { m_webSocket->abort(); }
    QJsonArray chats{conversation(chatId, "Test conversation", message("initial", "Hello", 1700000008000LL))};
    QJsonArray contacts;
    QList<QJsonObject> contactQueries;
    QHash<QString, QJsonArray> history{{chatId, {message("initial", "Hello", 1700000008000LL)}}};
    QHash<QString, int> historyRequests;
    QHash<QString, QJsonObject> lookupMessages;
    QHash<QString, int> lookupRequests;
    QHash<QString, QUrlQuery> lookupQueries;
    QHash<QString, QByteArray> attachmentBodies;
    QHash<QString, QByteArray> fullAttachmentBodies;
    QHash<QString, int> attachmentRequests;
    QUrlQuery attachmentQuery;
    QJsonArray recentMessages;
    QJsonObject recentRequest;
    QJsonObject sent;
    QByteArray webSocketTarget;
    int socketRequests = 0;
    int recentRequests = 0;
    int sends = 0;
    int pongs = 0;
    bool failSend = false;
    bool deferSend = false;

    static QJsonObject message(const QString &id, const QString &text, qint64 time = 1700000009000LL) {
        return {{"guid", id}, {"text", text}, {"dateCreated", time}, {"isFromMe", false}};
    }

    static QJsonObject conversation(const QString &id, const QString &title, const QJsonObject &latest = {}) {
        return {{"guid", id}, {"displayName", title}, {"lastMessage", latest}};
    }

    void publish(const QString &id, const QString &text) {
        auto entry = message(id, text);
        entry.insert("chatGuid", chatId);
        publish(entry);
    }

    void publish(const QJsonObject &entry, const QString &event = "new-message") {
        Q_ASSERT(canPublish());
        const auto packet = QJsonDocument(QJsonArray{event, entry}).toJson(QJsonDocument::Compact);
        sendFrame(m_webSocket, "42" + packet);
        sendFrame(m_webSocket, "2");
    }

    void completeSend() {
        Q_ASSERT(m_sendReply);
        const QJsonObject entry{{"guid", QString("sent-%1").arg(sends)}, {"text", sent.value("message")},
                                {"dateCreated", 1700000010000LL + sends}, {"isFromMe", true},
                                {"tempGuid", sent.value("tempGuid")}};
        if (failSend)
            answer(m_sendReply, "{}", "500 Internal Server Error");
        else
            answerJson(m_sendReply, entry);
        m_sendReply.clear();
    }

private:
    static void answerJson(QTcpSocket *socket, const QJsonValue &data) {
        answer(socket, QJsonDocument(QJsonObject{{"status", 200}, {"data", data}}).toJson());
    }

    static void answer(QTcpSocket *socket, const QByteArray &body, const QByteArray &status = "200 OK",
                       const QByteArray &contentType = "application/json") {
        socket->write("HTTP/1.1 " + status + "\r\nConnection: close\r\nContent-Type: " + contentType + "\r\nContent-Length: "
                      + QByteArray::number(body.size()) + "\r\n\r\n" + body);
        socket->disconnectFromHost();
    }

    bool upgrade(QTcpSocket *socket, const QByteArray &method, const QUrlQuery &query,
                 const QHash<QByteArray, QByteArray> &headers) {
        if (query.queryItemValue("guid", QUrl::FullyDecoded) != password) {
            answer(socket, "{}", "401 Unauthorized");
            return false;
        }
        const auto key = headers.value("sec-websocket-key");
        if (method != "GET" || query.queryItemValue("transport") != "websocket" || query.queryItemValue("EIO") != "4"
            || headers.value("upgrade").toLower() != "websocket"
            || !headers.value("connection").toLower().contains("upgrade")
            || headers.value("sec-websocket-version") != "13" || QByteArray::fromBase64(key).size() != 16) {
            answer(socket, "{}", "400 Bad Request");
            return false;
        }
        const auto accept = QCryptographicHash::hash(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11",
                                                     QCryptographicHash::Sha1).toBase64();
        socket->write("HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n"
                      "Sec-WebSocket-Accept: " + accept + "\r\n\r\n");
        m_webSocket = socket;
        m_namespaceJoined = false;
        sendFrame(socket, R"(0{"sid":"engine","upgrades":[],"pingInterval":25000,"pingTimeout":20000})");
        return true;
    }

    static void sendFrame(QTcpSocket *socket, const QByteArray &payload, char opcode = '\x01') {
        Q_ASSERT(payload.size() <= 65535);
        QByteArray frame(1, static_cast<char>(0x80 | opcode));
        if (payload.size() < 126) {
            frame.append(static_cast<char>(payload.size()));
        } else {
            frame.append(char(126));
            frame.append(static_cast<char>(payload.size() >> 8));
            frame.append(static_cast<char>(payload.size() & 0xFF));
        }
        socket->write(frame + payload);
    }

    void readFrames(QTcpSocket *socket, QByteArray &bytes) {
        while (bytes.size() >= 2) {
            const auto flags = quint8(bytes[0]);
            const auto header = quint8(bytes[1]);
            const auto length = header & 0x7F;
            // This fixture receives only tiny, complete client frames such as "40" and "3".
            if ((flags & 0xF0) != 0x80 || (header & 0x80) == 0 || length > 125) {
                socket->abort();
                return;
            }
            if (bytes.size() < 6 + length)
                return;
            auto payload = bytes.mid(6, length);
            for (qsizetype i = 0; i < payload.size(); ++i)
                payload[i] = char(payload.at(i) ^ bytes.at(2 + i % 4));
            bytes.remove(0, 6 + length);

            const auto opcode = flags & 0x0F;
            if (opcode == 8) {
                sendFrame(socket, payload, '\x08');
                socket->disconnectFromHost();
                return;
            }
            if (opcode == 9) {
                sendFrame(socket, payload, '\x0A');
            } else if (opcode == 1 && socket == m_webSocket) {
                if (payload == "40") {
                    m_namespaceJoined = true;
                    sendFrame(socket, R"(40{"sid":"socket"})");
                } else if (payload == "3") {
                    ++pongs;
                }
            }
        }
    }

    void route(QTcpSocket *socket, const QByteArray &method, const QUrl &url, const QByteArray &body) {
        const QUrlQuery query(url);
        const QString path = url.path();
        const QString chatPrefix = "/api/v1/chat/";
        const QString historySuffix = "/message";
        const QString messagePrefix = "/api/v1/message/";
        const QString attachmentPrefix = "/api/v1/attachment/";
        const QString downloadSuffix = "/download";
        if (query.queryItemValue("guid", QUrl::FullyDecoded) != password
            && query.queryItemValue("password", QUrl::FullyDecoded) != password) {
            answer(socket, "{}", "401 Unauthorized");
        } else if (path == "/api/v1/chat/query" && method == "POST") {
            answerJson(socket, QJsonObject{{"chats", chats}});
        } else if (path == "/api/v1/message/query" && method == "POST") {
            ++recentRequests;
            recentRequest = QJsonDocument::fromJson(body).object();
            answerJson(socket, recentMessages);
        } else if (method == "GET" && path.startsWith(chatPrefix) && path.endsWith(historySuffix)) {
            const auto id = path.sliced(chatPrefix.size(), path.size() - chatPrefix.size() - historySuffix.size());
            ++historyRequests[id];
            answerJson(socket, history.value(id));
        } else if (method == "GET" && path.startsWith(messagePrefix)) {
            const auto id = path.sliced(messagePrefix.size());
            ++lookupRequests[id];
            lookupQueries.insert(id, query);
            if (lookupMessages.contains(id))
                answerJson(socket, lookupMessages.value(id));
            else
                answer(socket, "{}", "404 Not Found");
        } else if (method == "GET" && path.startsWith(attachmentPrefix) && path.endsWith(downloadSuffix)) {
            const auto id = path.sliced(attachmentPrefix.size(), path.size() - attachmentPrefix.size() - downloadSuffix.size());
            ++attachmentRequests[id];
            attachmentQuery = query;
            const auto &bodies = query.hasQueryItem("width") || !fullAttachmentBodies.contains(id)
                ? attachmentBodies : fullAttachmentBodies;
            if (bodies.contains(id))
                answer(socket, bodies.value(id), "200 OK", "image/png");
            else
                answer(socket, "{}", "404 Not Found");
        } else if (path == "/api/v1/message/text" && method == "POST") {
            ++sends;
            sent = QJsonDocument::fromJson(body).object();
            m_sendReply = socket;
            if (!deferSend)
                completeSend();
        } else if (path == "/api/v1/contact/query" && method == "POST") {
            // Like the server, avatars only come when extraProperties asks for them.
            const auto request = QJsonDocument::fromJson(body).object();
            contactQueries.append(request);
            const bool avatars = request.value("extraProperties").toArray().contains("contactThumbnailImage");
            QJsonArray answered;
            for (const auto &value : contacts) {
                auto contact = value.toObject();
                if (!avatars)
                    contact.remove("avatar");
                answered.append(contact);
            }
            answerJson(socket, QJsonObject{{"data", answered}});
        } else if (path == "/api/v1/ping") {
            answer(socket, R"({"status":200,"data":"pong"})");
        } else {
            answer(socket, "{}", "404 Not Found");
        }
    }

    QPointer<QTcpSocket> m_webSocket;
    QPointer<QTcpSocket> m_sendReply;
    bool m_namespaceJoined = false;
};

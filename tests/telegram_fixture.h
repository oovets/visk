#pragma once

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <iostream>
#include <string>

namespace TelegramFixture {

constexpr auto chatId = "tg:123:u456";
constexpr auto previewId = "tg:123:u456:7";
constexpr auto originalId = "tg:123:u456:6";
constexpr auto sentId = "tg:123:u456:8";
constexpr auto incomingId = "tg:123:u456:9";
constexpr auto attachmentId = "tgfile:123:u456:7";
constexpr auto videoId = "tgfile:123:u456:6";
// The clip saveAttachment copies, named by the test that starts the fixture.
constexpr auto videoVariable = "VISK_TELEGRAM_FIXTURE_VIDEO";

inline QByteArray photo() {
    return QByteArray::fromBase64("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGMILd/9"
                                  "HwAFMwKHGoerqgAAAABJRU5ErkJggg==");
}

inline QJsonObject message(const QString &id, const QString &text, qint64 time, bool fromMe = false) {
    return {{"guid", id}, {"chatGuid", chatId}, {"text", text}, {"dateCreated", time},
            {"isFromMe", fromMe}, {"handle", QJsonObject{{"address", "u456"}, {"firstName", "Astrid"}}}};
}

inline void write(const QJsonObject &object) {
    std::cout << QJsonDocument(object).toJson(QJsonDocument::Compact).toStdString() << std::endl;
}

inline int serve() {
    auto original = message(originalId, "Original Telegram message", 1764500000000LL);
    original.insert("attachments", QJsonArray{QJsonObject{{"guid", videoId}, {"mimeType", "video/mp4"}, {"transferName", "clip.mp4"}}});
    auto latest = message(previewId, "Telegram history", 1764500001000LL);
    latest.insert("reactionCounts", QJsonObject{{"👍", 2}});
    latest.insert("threadOriginatorGuid", originalId);
    latest.insert("replyQuote", "Selected quote");
    latest.insert("attachments", QJsonArray{QJsonObject{{"guid", attachmentId}, {"mimeType", "image/png"}, {"preview", true}}});
    QJsonArray history{latest, original};
    write({{"event", "ready"}, {"available", true}});

    for (std::string line; std::getline(std::cin, line);) {
        const auto request = QJsonDocument::fromJson(QByteArray::fromStdString(line)).object();
        const auto id = request.value("id");
        const auto method = request.value("method").toString();
        const auto chat = request.value("chatGuid").toString();
        if (method == "chats") {
            write({{"id", id}, {"data", QJsonArray{QJsonObject{{"guid", chatId}, {"chatIdentifier", "u456"},
                                                                  {"displayName", "Astrid"}, {"style", 45},
                                                                  {"unreadCount", 0}, {"lastMessage", latest},
                                                                  {"photoId", "77"}}}}});
        } else if (method == "chatPhoto" && chat == chatId) {
            write({{"id", id}, {"data", QJsonObject{{"base64", QString::fromLatin1(photo().toBase64())},
                                                    {"mimeType", "image/png"}, {"photoId", "77"}}}});
        } else if (method == "messages" && chat == chatId) {
            write({{"id", id}, {"data", history}});
        } else if (method == "send" && chat == chatId) {
            const auto time = QDateTime::currentMSecsSinceEpoch();
            const auto echo = message(sentId, request.value("text").toString(), time, true);
            auto sent = echo;
            if (const auto parent = request.value("replyToGuid").toString(); !parent.isEmpty())
                sent.insert("threadOriginatorGuid", parent);
            latest = message(incomingId, "Telegram live update", time + 1);
            history = QJsonArray{latest, sent, history.first(), original};
            write({{"id", id}, {"data", QJsonValue::Null}});
            // The provider's short send update lacks a reply header. History carries it.
            write({{"event", "new-message"}, {"data", echo}});
            write({{"event", "new-message"}, {"data", latest}});
        } else if (method == "markRead" && chat == chatId) {
            write({{"id", id}, {"data", QJsonValue::Null}});
        } else if (method == "saveAttachment" && request.value("attachmentGuid").toString() == videoId) {
            QFile source(qEnvironmentVariable(videoVariable));
            QFile target(request.value("path").toString());
            const auto bytes = source.open(QIODevice::ReadOnly) ? source.readAll() : QByteArray();
            if (bytes.isEmpty() || bytes.size() > request.value("limit").toInteger()
                || !target.open(QIODevice::WriteOnly | QIODevice::NewOnly) || target.write(bytes) != bytes.size()) {
                write({{"id", id}, {"error", "request_failed"}});
                continue;
            }
            target.close();
            write({{"event", "progress"}, {"data", QJsonObject{{"path", target.fileName()}, {"received", bytes.size()},
                                                                 {"total", bytes.size()}}}});
            write({{"id", id}, {"data", QJsonObject{{"mimeType", "video/mp4"}, {"bytes", bytes.size()}}}});
        } else if (method == "cancelSave") {
            write({{"id", id}, {"data", QJsonValue::Null}});
        } else if (method == "attachment" && request.value("attachmentGuid").toString() == attachmentId) {
            write({{"id", id}, {"data", QJsonObject{{"base64", QString::fromLatin1(photo().toBase64())}}}});
        } else {
            write({{"id", id}, {"error", "not_found"}});
        }
    }

    return 0;
}

} // namespace TelegramFixture

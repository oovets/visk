#include "backend.h"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSslError>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>
#include <utility>

namespace {

constexpr int requestTimeout = 15000;
constexpr int messageLimit = 64;
constexpr int chatLimit = 50;
constexpr qint64 responseLimit = 16 * 1024 * 1024;
constexpr char packetSeparator = '\x1e';

int httpStatus(const QNetworkReply *reply) {
    return reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
}

bool succeeded(const QNetworkReply *reply) {
    const int status = httpStatus(reply);
    return reply->error() == QNetworkReply::NoError && status >= 200 && status < 300;
}

bool rejected(const QNetworkReply *reply) {
    return httpStatus(reply) == 401 || httpStatus(reply) == 403;
}

QJsonValue arrayResult(const QJsonObject &root, const QString &name) {
    const QJsonValue data = root.value("data");
    if (data.isArray())
        return data;
    const QJsonObject nested = data.toObject();
    for (const auto &candidate : {nested.value("data"), nested.value(name), root.value(name)}) {
        if (candidate.isArray())
            return candidate;
    }
    return {};
}

bool appError(const QJsonObject &result) {
    return result.value("status").toInt() >= 400;
}

QByteArray json(const QJsonObject &body) {
    return QJsonDocument(body).toJson(QJsonDocument::Compact);
}

qint64 createdAt(const QJsonObject &message) {
    return message.value("dateCreated").toInteger();
}

void applyFields(QJsonObject &target, const QJsonObject &update) {
    for (auto it = update.constBegin(); it != update.constEnd(); ++it)
        target.insert(it.key(), it.value());
}

bool isReaction(const QJsonObject &message) {
    return !message.value("associatedMessageGuid").toString().isEmpty();
}

} // namespace

Backend::Backend(QObject *parent) : QObject(parent) {
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &Backend::startFeed);
}

Backend::~Backend() {
    for (auto *reply : m_requests)
        reply->disconnect(this);
}

QString Backend::error() const {
    switch (m_error) {
    case Error::InvalidAddress: return tr("Invalid server address.");
    case Error::Chats: return tr("Could not connect to BlueBubbles.");
    case Error::Password: return tr("BlueBubbles rejected the password.");
    case Error::Messages: return tr("Could not load messages.");
    case Error::Send: return tr("Could not send the message.");
    case Error::None: return {};
    }
    return {};
}

void Backend::setError(Error error) {
    if (m_error == error)
        return;
    m_error = error;
    emit errorChanged();
}

void Backend::setLive(bool live) {
    if (m_live == live)
        return;
    m_live = live;
    emit liveChanged();
}

bool Backend::openConnection(const QString &url, const QString &password) {
    const QUrl server(url.trimmed(), QUrl::StrictMode);
    if (!server.isValid() || server.host().isEmpty()
        || (server.scheme() != "http" && server.scheme() != "https")
        || server.authority().contains('@') || server.hasQuery() || server.hasFragment()
        || password.isEmpty()) {
        setError(Error::InvalidAddress);
        return false;
    }

    ++m_connection;
    stopFeed();
    const auto previous = std::exchange(m_requests, {});
    for (auto *reply : previous)
        reply->abort();

    m_server = server;
    m_password = password;
    m_chats.clear();
    m_chatData.clear();
    m_contacts.clear();
    m_sendErrors.clear();
    m_loadingChats = false;
    m_reloadChats = false;
    m_contactsRequested = false;
    m_retryDelay = 1000;
    if (std::exchange(m_sending, false)) {
        emit sendingChanged();
        emit sendFinished(false);
    }
    closeChat();
    emit configuredChanged();
    emit chatsChanged();
    loadChats();
    return true;
}

void Backend::openChat(const QString &id) {
    if (!m_chatData.contains(id) || m_chatId == id)
        return;
    ++m_historyRevision;
    m_chatId = id;
    m_chatTitle = chatName(m_chatData.value(id).details);
    m_messageData.clear();
    m_messages.clear();
    m_loadingHistory = false;
    m_reloadHistory = false;
    setError(m_sendErrors.value(id, Error::None));
    emit chatChanged();
    emit messagesChanged();
    loadMessages();
}

void Backend::closeChat() {
    ++m_historyRevision;
    m_chatId.clear();
    m_chatTitle.clear();
    m_messageData.clear();
    m_messages.clear();
    m_loadingHistory = false;
    m_reloadHistory = false;
    setError(Error::None);
    emit chatChanged();
    emit messagesChanged();
    emit loadingChanged();
}

void Backend::refresh() {
    if (!configured())
        return;
    setError(Error::None);
    if (m_chatId.isEmpty())
        loadChats();
    else
        loadMessages();
    if (!live() && !m_chatId.isEmpty() && !m_feedRead)
        startFeed();
}

void Backend::retranslate() {
    rebuildChats();
    rebuildMessages();
    emit errorChanged();
}

QUrl Backend::endpoint(const QString &path) const {
    QUrl result = m_server;
    QString prefix = result.path(QUrl::FullyEncoded);
    while (prefix.endsWith('/'))
        prefix.chop(1);
    result.setPath(prefix + path, QUrl::StrictMode);
    QUrlQuery query;
    query.addQueryItem("guid", QString::fromLatin1(QUrl::toPercentEncoding(m_password)));
    result.setQuery(query);
    return result;
}

QNetworkReply *Backend::request(const QUrl &url, const QByteArray &method, const QByteArray &body,
                               const QByteArray &contentType, int timeout, ReplyHandler handler) {
    QNetworkRequest req(url);
    req.setTransferTimeout(timeout);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
    req.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    req.setAttribute(QNetworkRequest::CacheSaveControlAttribute, false);

    QNetworkReply *reply;
    if (method == "POST") {
        req.setHeader(QNetworkRequest::ContentTypeHeader, contentType);
        reply = m_network.post(req, body);
    } else {
        reply = m_network.get(req);
    }

    m_requests.insert(reply);
    connect(reply, &QNetworkReply::downloadProgress, this, [reply](qint64 received, qint64) {
        if (received > responseLimit)
            reply->abort();
    });
    if (qEnvironmentVariable("BB_INSECURE_TLS") == "1") {
        connect(reply, &QNetworkReply::sslErrors, reply, [reply](const QList<QSslError> &) {
            reply->ignoreSslErrors();
        });
    }
    connect(reply, &QNetworkReply::finished, this, [this, reply, generation = m_connection, handler] {
        m_requests.remove(reply);
        reply->deleteLater();
        if (generation == m_connection)
            handler(reply);
    });
    return reply;
}

void Backend::loadChats() {
    if (m_loadingChats) {
        m_reloadChats = true;
        return;
    }
    m_loadingChats = true;
    emit loadingChanged();
    const QByteArray body = json({
        {"with", QJsonArray{"lastmessage", "participants"}},
        {"sort", "lastmessage"},
        {"limit", chatLimit},
    });
    request(endpoint("/api/v1/chat/query"), "POST", body, "application/json", requestTimeout,
            [this, revision = m_activity](QNetworkReply *reply) {
        m_loadingChats = false;
        emit loadingChanged();
        const auto root = QJsonDocument::fromJson(reply->readAll()).object();
        const auto results = arrayResult(root, "chats");
        const bool denied = rejected(reply) || root.value("status") == 401 || root.value("status") == 403;
        if (!succeeded(reply) || !results.isArray() || appError(root)) {
            if (m_chatId.isEmpty())
                setError(denied ? Error::Password : Error::Chats);
        } else {
            QHash<QString, Chat> chats;
            qsizetype order = 0;
            for (const auto &value : results.toArray()) {
                const auto data = value.toObject();
                const QString id = data.value("guid").toString();
                if (id.isEmpty())
                    continue;

                Chat entry = {data, data.value("lastMessage").toObject(), 0, order++};
                const auto existing = m_chatData.constFind(id);
                if (existing != m_chatData.cend() &&
                    (existing->activity > revision || createdAt(existing->latest) > createdAt(entry.latest))) {
                    entry.latest = existing->latest;
                    entry.activity = existing->activity;
                }
                chats.insert(id, entry);
            }
            // Keep a selected conversation and activity received while the response was in flight.
            for (auto it = m_chatData.cbegin(); it != m_chatData.cend(); ++it) {
                if ((it.key() == m_chatId || it->activity > revision) && !chats.contains(it.key()))
                    chats.insert(it.key(), it.value());
            }
            m_chatData = std::move(chats);
            if (m_error == Error::Chats || m_error == Error::Password)
                setError(Error::None);
            rebuildChats();
            rebuildMessages();
            if (!std::exchange(m_contactsRequested, true))
                loadContacts();
        }
        if (denied)
            stopFeed();
        else if (!m_feedRead && !m_retry.isActive())
            startFeed();
        if (std::exchange(m_reloadChats, false))
            loadChats();
    });
}

void Backend::loadContacts() {
    request(endpoint("/api/v1/contact/query"), "POST", "{}", "application/json", requestTimeout,
            [this](QNetworkReply *reply) {
        if (!succeeded(reply))
            return;

        const auto contacts = arrayResult(QJsonDocument::fromJson(reply->readAll()).object(), "contacts").toArray();
        for (const auto &value : contacts) {
            const auto contact = value.toObject();
            const auto name = contact.value("displayName").toString();
            if (name.isEmpty())
                continue;
            for (const auto &list : {QStringLiteral("phoneNumbers"), QStringLiteral("emails")}) {
                for (const auto &item : contact.value(list).toArray()) {
                    const auto address = item.toObject().value("address").toString().toCaseFolded();
                    if (!address.isEmpty())
                        m_contacts.insert(address, name);
                }
            }
        }
        rebuildChats();
        rebuildMessages();
    });
}

void Backend::loadMessages() {
    if (m_chatId.isEmpty())
        return;
    if (m_loadingHistory) {
        m_reloadHistory = true;
        return;
    }
    m_loadingHistory = true;
    emit loadingChanged();

    const QString chatPath = "/api/v1/chat/" + QString::fromLatin1(QUrl::toPercentEncoding(m_chatId));
    QUrl url = endpoint(chatPath + "/message");
    QUrlQuery query(url);
    query.addQueryItem("limit", QString::number(messageLimit));
    query.addQueryItem("with", "attachments");
    url.setQuery(query);

    request(url, "GET", {}, {}, requestTimeout,
            [this, selection = m_historyRevision, revision = m_activity](QNetworkReply *reply) {
        if (selection != m_historyRevision)
            return;
        m_loadingHistory = false;
        emit loadingChanged();

        const auto root = QJsonDocument::fromJson(reply->readAll()).object();
        const auto results = arrayResult(root, "messages");
        if (!succeeded(reply) || !results.isArray() || appError(root)) {
            setError(rejected(reply) || root.value("status") == 401 ? Error::Password : Error::Messages);
        } else {
            for (const auto &value : results.toArray()) {
                auto message = value.toObject();
                const auto id = message.value("guid").toString();
                if (id.isEmpty() || isReaction(message))
                    continue;
                const auto existing = m_messageData.constFind(id);
                quint64 activity = 0;
                if (existing != m_messageData.cend() && existing->activity > revision) {
                    applyFields(message, existing->data);
                    activity = existing->activity;
                }
                m_messageData[id] = {message, activity};
            }
            if (m_error == Error::Messages)
                setError(Error::None);
            rebuildMessages();
        }
        if (std::exchange(m_reloadHistory, false))
            loadMessages();
    });
}

void Backend::send(const QString &text) {
    if (m_chatId.isEmpty() || m_sending || text.trimmed().isEmpty())
        return;
    m_sending = true;
    emit sendingChanged();
    m_sendErrors.remove(m_chatId);
    setError(Error::None);
    const auto payload = json({
        {"chatGuid", m_chatId},
        {"message", text},
        {"method", "apple-script"},
        {"tempGuid", QUuid::createUuid().toString(QUuid::WithoutBraces)},
    });
    request(endpoint("/api/v1/message/text"), "POST", payload, "application/json", requestTimeout,
            [this, chat = m_chatId](QNetworkReply *reply) {
        m_sending = false;
        emit sendingChanged();
        const auto result = QJsonDocument::fromJson(reply->readAll()).object();
        const auto message = result.value("data").toObject();
        const bool hasMessage = !message.value("guid").toString().isEmpty();
        const int status = result.value("status").toInt();
        const bool ok = succeeded(reply) && !appError(result) && (hasMessage || (status >= 200 && status < 300));
        if (!ok) {
            const auto failure = rejected(reply) || status == 401 || status == 403 ? Error::Password : Error::Send;
            m_sendErrors.insert(chat, failure);
            if (m_chatId == chat)
                setError(failure);
        } else {
            if (hasMessage) {
                receiveMessage(message, chat);
            } else {
                if (m_chatId == chat)
                    loadMessages();
                loadChats();
            }
        }
        emit sendFinished(ok);
    });
}

QString Backend::handleName(const QJsonObject &handle) const {
    const auto name = handle.value("firstName").toString();
    if (!name.isEmpty())
        return name;
    const auto address = handle.value("address").toString();
    return m_contacts.value(address.toCaseFolded(), address);
}

QString Backend::chatName(const QJsonObject &chat) const {
    const auto participants = chat.value("participants").toArray();
    QStringList names;
    for (const auto &participant : participants) {
        const auto name = handleName(participant.toObject());
        if (!name.isEmpty() && !names.contains(name))
            names.append(name);
    }
    if (participants.size() == 1 && !names.isEmpty() && names.first() != participants.first().toObject().value("address").toString())
        return names.first();
    if (const auto name = chat.value("displayName").toString(); !name.isEmpty())
        return name;
    if (!names.isEmpty()) {
        while (names.size() > 3)
            names.removeLast();
        return names.join(", ");
    }
    if (const auto identifier = chat.value("chatIdentifier").toString(); !identifier.isEmpty())
        return identifier;
    return tr("Unknown conversation");
}

QString Backend::messageText(const QJsonObject &message) const {
    const auto text = message.value("text").toString();
    if (!text.trimmed().isEmpty())
        return text;
    if (message.value("hasAttachments").toBool() || !message.value("attachments").toArray().isEmpty())
        return tr("Attachment");
    return {};
}

void Backend::rebuildChats() {
    QList<QString> keys = m_chatData.keys();
    std::sort(keys.begin(), keys.end(), [this](const QString &a, const QString &b) {
        const auto &first = m_chatData.value(a);
        const auto &second = m_chatData.value(b);
        const auto firstDate = createdAt(first.latest);
        const auto secondDate = createdAt(second.latest);
        if (firstDate != secondDate)
            return firstDate > secondDate;
        return first.order != second.order ? first.order < second.order : a < b;
    });
    QVariantList chats;
    for (const auto &id : keys) {
        if (chats.size() >= chatLimit)
            break;
        const auto entry = m_chatData.value(id);
        chats.append(QVariantMap{
            {"id", id},
            {"title", chatName(entry.details)},
            {"preview", messageText(entry.latest)},
        });
    }
    if (m_chats != chats) {
        m_chats = std::move(chats);
        emit chatsChanged();
    }
    if (!m_chatId.isEmpty()) {
        const QString title = chatName(m_chatData.value(m_chatId).details);
        if (title != m_chatTitle) {
            m_chatTitle = title;
            emit chatChanged();
        }
    }
}

void Backend::rebuildMessages() {
    QList<QString> keys = m_messageData.keys();
    std::sort(keys.begin(), keys.end(), [this](const QString &a, const QString &b) {
        const auto first = createdAt(m_messageData.value(a).data);
        const auto second = createdAt(m_messageData.value(b).data);
        return first != second ? first < second : a < b;
    });
    while (keys.size() > messageLimit)
        m_messageData.remove(keys.takeFirst());

    const auto details = m_chatData.value(m_chatId).details;
    const bool group = details.value("participants").toArray().size() > 1 || m_chatId.startsWith("iMessage;+;");
    QVariantList messages;
    for (const auto &id : keys) {
        const auto message = m_messageData.value(id).data;
        const auto text = messageText(message);
        if (text.isEmpty())
            continue;
        const bool mine = message.value("isFromMe").toBool();
        const auto date = createdAt(message);
        messages.append(QVariantMap{
            {"id", id},
            {"text", text},
            {"sender", group && !mine ? handleName(message.value("handle").toObject()) : QString()},
            {"mine", mine},
            {"time", date > 0 ? QDateTime::fromMSecsSinceEpoch(date) : QDateTime()},
        });
    }
    if (m_messages != messages) {
        m_messages = std::move(messages);
        emit messagesChanged();
    }
}

void Backend::receiveMessage(const QJsonObject &message, const QString &chatId) {
    const auto id = message.value("guid").toString();
    if (chatId.isEmpty() || id.isEmpty() || isReaction(message))
        return;

    ++m_activity;
    if (chatId == m_chatId) {
        auto &stored = m_messageData[id];
        applyFields(stored.data, message);
        stored.activity = m_activity;
        rebuildMessages();
    }
    auto chat = m_chatData.find(chatId);
    if (chat == m_chatData.end()) {
        loadChats();
        return;
    }

    if (chat->latest.value("guid").toString() == id || createdAt(message) >= createdAt(chat->latest)) {
        if (chat->latest.value("guid").toString() == id)
            applyFields(chat->latest, message);
        else
            chat->latest = message;
        chat->activity = m_activity;
        rebuildChats();
    }
}

QUrl Backend::feedUrl() const {
    QUrl url = endpoint("/socket.io/");
    QUrlQuery query(url);
    query.addQueryItem("EIO", "4");
    query.addQueryItem("transport", "polling");
    if (!m_feedSession.isEmpty())
        query.addQueryItem("sid", QString::fromLatin1(m_feedSession.toPercentEncoding()));
    url.setQuery(query);
    return url;
}

void Backend::startFeed() {
    if (!configured())
        return;
    stopFeed();
    readFeed();
}

void Backend::readFeed() {
    m_feedRead = request(feedUrl(), "GET", {}, {}, m_feedSession.isEmpty() ? requestTimeout : m_feedTimeout,
                         [this, revision = m_feedRevision](QNetworkReply *reply) {
        if (revision != m_feedRevision)
            return;
        m_feedRead.clear();
        if (rejected(reply)) {
            stopFeed();
            return;
        }
        if (!succeeded(reply)) {
            retryFeed();
            return;
        }

        const QByteArray payload = reply->readAll();
        if (payload.isEmpty() || (m_feedSession.isEmpty() && !payload.startsWith('0'))) {
            retryFeed();
            return;
        }
        for (const auto &packet : payload.split(packetSeparator)) {
            handleFeedPacket(packet);
            if (revision != m_feedRevision)
                return;
        }
        readFeed();
    });
}

void Backend::writeFeed(const QByteArray &packet) {
    if (!m_feedQueue.isEmpty())
        m_feedQueue.append(packetSeparator);
    m_feedQueue.append(packet);
    flushFeed();
}

void Backend::flushFeed() {
    if (m_feedWrite || m_feedQueue.isEmpty())
        return;
    const auto data = std::exchange(m_feedQueue, {});
    m_feedWrite = request(feedUrl(), "POST", data, "text/plain;charset=UTF-8", requestTimeout,
                          [this, revision = m_feedRevision](QNetworkReply *reply) {
        if (revision != m_feedRevision)
            return;
        m_feedWrite.clear();
        if (!succeeded(reply) || reply->readAll() != "ok") {
            retryFeed();
            return;
        }
        flushFeed();
    });
}

void Backend::handleFeedPacket(const QByteArray &packet) {
    if (packet.startsWith('0') && m_feedSession.isEmpty()) {
        const auto response = QJsonDocument::fromJson(packet.mid(1)).object();
        m_feedSession = response.value("sid").toString().toUtf8();
        if (m_feedSession.isEmpty()) {
            retryFeed();
            return;
        }
        const auto interval = response.value("pingInterval").toInteger(25000);
        const auto timeout = response.value("pingTimeout").toInteger(20000);
        m_feedTimeout = static_cast<int>(std::clamp<qint64>(
            std::clamp<qint64>(interval, 0, 180000) + std::clamp<qint64>(timeout, 0, 180000) + 5000,
            5000, 240000));
        writeFeed("40");
    } else if (packet.startsWith('2')) {
        writeFeed("3" + packet.mid(1));
    } else if (packet.startsWith('1') || packet.startsWith("41") || packet.startsWith("44")) {
        retryFeed();
    } else if (packet.startsWith("40") && !live()) {
        m_retryDelay = 1000;
        setLive(true);
        // REST fills the gap from before the event connection was opened.
        loadChats();
        loadMessages();
    } else if (packet.startsWith("42")) {
        const auto event = QJsonDocument::fromJson(packet.mid(2)).array();
        if (event.size() != 2 || (event.first() != "new-message" && event.first() != "updated-message"))
            return;
        const auto data = event.at(1).toObject();
        const auto chats = data.value("chats").toArray();
        const auto id = chats.isEmpty() ? data.value("chatGuid").toString()
                                       : chats.first().toObject().value("guid").toString();
        receiveMessage(data, id);
    }
}

void Backend::stopFeed() {
    ++m_feedRevision;
    m_retry.stop();
    m_feedSession.clear();
    m_feedQueue.clear();
    if (m_feedRead)
        m_feedRead->abort();
    if (m_feedWrite)
        m_feedWrite->abort();
    m_feedRead.clear();
    m_feedWrite.clear();
    setLive(false);
}

void Backend::retryFeed() {
    stopFeed();
    m_retry.start(m_retryDelay);
    m_retryDelay = std::min(m_retryDelay * 2, 30000);
}

#include "backend.h"
#include "messagelinks.h"

#include <QClipboard>
#include <QCryptographicHash>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMutex>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QQuickImageProvider>
#include <QRegularExpression>
#include <QSettings>
#include <QSslError>
#include <QUrlQuery>
#include <QUuid>

#include <algorithm>
#include <memory>
#include <utility>

// Contact photos, shared with the image provider the QML engine owns.
struct AvatarCache {
    QMutex mutex;
    QHash<QString, QImage> images;
};

namespace {

constexpr int avatarSize = 128;
constexpr int avatarLimit = 512;
constexpr int avatarBatch = 100;
constexpr qint64 avatarBytesLimit = 512 * 1024;
constexpr qint64 avatarResponseLimit = 8 * 1024 * 1024;

class AvatarProvider : public QQuickImageProvider {
public:
    explicit AvatarProvider(std::shared_ptr<AvatarCache> cache)
        : QQuickImageProvider(Image), m_cache(std::move(cache)) {}

    QImage requestImage(const QString &id, QSize *size, const QSize &requestedSize) override {
        QImage image;
        {
            QMutexLocker lock(&m_cache->mutex);
            image = m_cache->images.value(id.section('?', 0, 0));
        }
        if (!image.isNull() && requestedSize.isValid() && !requestedSize.isEmpty())
            image = image.scaled(requestedSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        if (size)
            *size = image.size();
        return image;
    }

private:
    const std::shared_ptr<AvatarCache> m_cache;
};

// A square crop of a contact photo, inside a circle with clear corners.
QImage roundAvatar(const QImage &photo) {
    const int side = std::min(photo.width(), photo.height());
    const QImage square = photo.copy((photo.width() - side) / 2, (photo.height() - side) / 2, side, side)
        .scaled(avatarSize, avatarSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    QImage round(avatarSize, avatarSize, QImage::Format_ARGB32_Premultiplied);
    round.fill(Qt::transparent);
    QPainter painter(&round);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath circle;
    circle.addEllipse(0, 0, avatarSize, avatarSize);
    painter.setClipPath(circle);
    painter.drawImage(0, 0, square);
    return round;
}

constexpr int requestTimeout = 15000;
constexpr int messageLimit = 64;
constexpr int chatLimit = 50;
constexpr int chatScanLimit = 1000;
constexpr int seenIncomingLimit = 4096;
constexpr int initialRetryDelay = 2000;
constexpr int recentSyncInterval = 10000;
constexpr qint64 recentSyncOverlap = 60000;
constexpr qint64 initialRecentWindow = 24 * 60 * 60 * 1000;
constexpr qint64 responseLimit = 16 * 1024 * 1024;
constexpr qint64 replyParentLimit = 256 * 1024;
constexpr qint64 imageDownloadLimit = 8 * 1024 * 1024;
constexpr qint64 fullImageDownloadLimit = 48 * 1024 * 1024;
constexpr int imageDownloadWidth = 800;

bool isTelegram(QStringView id) {
    return id.startsWith(u"tg:");
}

void saveTelegramEnabled(bool enabled) {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    settings.setValue("telegramEnabled", enabled);
}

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

QString replyParent(const QJsonObject &message) {
    return message.value("threadOriginatorGuid").toString();
}

void fillReplyParent(QJsonObject &message, const QString &parent) {
    if (!parent.isEmpty() && replyParent(message).isEmpty())
        message.insert("threadOriginatorGuid", parent);
}

bool validResourceId(const QString &id) {
    static const QRegularExpression guidPattern(R"(\A[A-Za-z0-9_][A-Za-z0-9_.:-]{0,199}\z)");
    return guidPattern.match(id).hasMatch();
}

QString attachmentMime(const QJsonObject &attachment) {
    return attachment.value("mimeType").toString().section(';', 0, 0).trimmed().toLower();
}

QString attachmentSuffix(const QJsonObject &attachment) {
    const auto name = attachment.value("transferName").toString();
    return name.contains('.') ? name.section('.', -1).toLower() : QString();
}

enum class AttachmentKind { Hidden, Image, Video, Audio, File };

AttachmentKind attachmentKind(const QJsonObject &attachment) {
    const auto id = attachment.value("guid").toString();
    if (attachment.value("hideAttachment").toBool() || !validResourceId(id))
        return AttachmentKind::Hidden;
    // Messages renders link previews from these payloads. The link is in the
    // message text already, and the payload means nothing to anything else.
    const auto suffix = attachmentSuffix(attachment);
    if (suffix == "pluginpayloadattachment")
        return AttachmentKind::Hidden;

    // Older servers can leave the MIME type empty even for a normal photo or video.
    static const QSet<QString> imageSuffixes{
        "avif", "bmp", "gif", "heic", "heif", "jpeg", "jpg", "png", "tif", "tiff", "webp",
    };
    static const QSet<QString> videoSuffixes{"3gp", "m4v", "mkv", "mov", "mp4", "webm"};
    static const QSet<QString> audioSuffixes{"aac", "amr", "caf", "flac", "m4a", "mp3", "oga", "ogg", "opus", "wav"};
    const auto mime = attachmentMime(attachment);
    const bool untyped = mime.isEmpty() || mime == "application/octet-stream";
    if (mime.startsWith("image/") || (untyped && imageSuffixes.contains(suffix))) {
        // The Telegram helper downloads native photos only, and marks them.
        const bool downloadable = !id.startsWith("tgfile:") || attachment.value("preview").toBool();
        return mime != "image/svg+xml" && downloadable ? AttachmentKind::Image : AttachmentKind::File;
    }
    if (mime.startsWith("video/") || (untyped && videoSuffixes.contains(suffix)))
        return AttachmentKind::Video;
    if (mime.startsWith("audio/") || (untyped && audioSuffixes.contains(suffix)))
        return AttachmentKind::Audio;
    return AttachmentKind::File;
}

bool isImageAttachment(const QJsonObject &attachment) {
    return attachmentKind(attachment) == AttachmentKind::Image;
}

QStringList imageAttachments(const QJsonObject &message) {
    QStringList ids;
    for (const auto &value : message.value("attachments").toArray()) {
        const auto attachment = value.toObject();
        if (isImageAttachment(attachment))
            ids.append(attachment.value("guid").toString());
    }
    ids.removeDuplicates();
    return ids;
}

// Describes an attachment that is not shown as an inline photo. Videos and
// audio play; anything else is described by its name, size and type.
QVariantMap fileAttachment(const QJsonObject &attachment) {
    const auto kind = attachmentKind(attachment);
    if (kind == AttachmentKind::Hidden || kind == AttachmentKind::Image)
        return {};
    const auto id = attachment.value("guid").toString();
    const bool media = kind == AttachmentKind::Video || kind == AttachmentKind::Audio;
    const auto bytes = attachment.value("totalBytes").toInteger(-1);
    return {
        {"id", id},
        {"kind", kind == AttachmentKind::Video ? "video" : kind == AttachmentKind::Audio ? "audio" : "file"},
        {"name", attachment.value("transferName").toString().section('/', -1).left(200)},
        {"size", bytes >= 0 ? bytes : -1},
        {"playable", media},
    };
}

QVariantList fileAttachments(const QJsonObject &message) {
    QVariantList files;
    QSet<QString> seen;
    for (const auto &value : message.value("attachments").toArray()) {
        auto file = fileAttachment(value.toObject());
        const auto id = file.value("id").toString();
        if (!file.isEmpty() && !seen.contains(id)) {
            seen.insert(id);
            files.append(std::move(file));
        }
    }
    return files;
}

bool isGroupChat(const QJsonObject &chat) {
    return chat.value("style").toInt() == 43 || chat.value("guid").toString().section(';', 1, 1) == "+"
        || chat.value("participants").toArray().size() > 1;
}

QString addressKey(const QString &address) {
    auto key = address.trimmed().toCaseFolded();
    static const QRegularExpression phone(R"(^\+?[0-9\s().\p{Pd}]+$)",
                                          QRegularExpression::UseUnicodePropertiesOption);
    if (!phone.match(key).hasMatch())
        return key;

    static const QRegularExpression trunk(R"(\(\s*0\s*\))");
    static const QRegularExpression nonDigit(R"([^0-9])");
    const bool leadingPlus = key.startsWith('+');
    const bool leadingZeros = key.startsWith("00");
    if (leadingPlus || leadingZeros)
        key.remove(trunk);
    key.remove(nonDigit);
    const bool internationalPrefix = leadingZeros && key.size() >= 10;
    if (internationalPrefix)
        key.remove(0, 2);
    return (leadingPlus || internationalPrefix) && !key.isEmpty() ? '+' + key : key;
}

bool matchesNationalNumber(QStringView first, QStringView second) {
    const bool firstInternational = first.startsWith(u'+');
    const bool secondInternational = second.startsWith(u'+');
    if (firstInternational == secondInternational)
        return false;
    const auto full = (firstInternational ? first : second).sliced(1);
    auto local = firstInternational ? second : first;
    const auto isDigit = [](QChar digit) { return digit >= u'0' && digit <= u'9'; };
    if (local.size() < 7 || !std::all_of(full.begin(), full.end(), isDigit))
        return false;
    if (full == local)
        return true;
    if (local.startsWith(u'0'))
        local = local.sliced(1);
    const auto countryDigits = full.size() - local.size();
    // Match the whole national number, never just the end of two full numbers.
    return local.size() >= 7 && countryDigits >= 1 && countryDigits <= 3 && full.endsWith(local);
}

QString directAddress(const QString &guid) {
    return guid.section(';', 1, 1) == "-" ? guid.section(';', 2).trimmed() : QString();
}

QStringList handleAddresses(const QJsonObject &handle) {
    return {handle.value("address").toString().trimmed(), handle.value("uncanonicalizedId").toString().trimmed()};
}

QStringList directAddresses(const QJsonObject &chat) {
    const auto participants = chat.value("participants").toArray();
    const auto handle = participants.isEmpty() ? QJsonObject{} : participants.first().toObject();
    const auto handleIds = handleAddresses(handle);
    QStringList addresses{handleIds.first(), directAddress(chat.value("guid").toString()),
                          chat.value("chatIdentifier").toString().trimmed(), handleIds.last()};
    addresses.removeAll(QString());
    addresses.removeDuplicates();
    return addresses;
}

bool looksLikeAddress(const QString &key) {
    static const QRegularExpression address(R"(\A(?:\+?[0-9]+|[^\s@]+@[^\s@]+)\z)");
    return address.match(key).hasMatch();
}

QString contactDisplayName(const QJsonObject &contact) {
    const auto displayName = contact.value("displayName").toString().trimmed();
    if (!displayName.isEmpty() && !looksLikeAddress(addressKey(displayName)))
        return displayName;

    const auto firstName = contact.value("firstName").toString().trimmed();
    const auto lastName = contact.value("lastName").toString().trimmed();
    const auto fullName = (firstName + ' ' + lastName).trimmed();
    if (!fullName.isEmpty() && !looksLikeAddress(addressKey(fullName)))
        return fullName;

    const auto nickname = contact.value("nickname").toString().trimmed();
    return looksLikeAddress(addressKey(nickname)) ? QString{} : nickname;
}

// Mention names as stored: without @, case-folded, two to 64 letters, digits,
// _ . or -, each once, sixteen at most.
QStringList cleanMentionNames(const QStringList &names) {
    static const QRegularExpression valid(R"(\A[\p{L}\p{N}_.\-]{2,64}\z)",
                                          QRegularExpression::UseUnicodePropertiesOption);
    static const QRegularExpression separators(R"([\s,;]+)");
    QStringList clean;
    for (const auto &entry : names) {
        for (auto name : entry.split(separators, Qt::SkipEmptyParts)) {
            while (name.startsWith('@'))
                name.remove(0, 1);
            name = name.toCaseFolded();
            if (clean.size() < 16 && valid.match(name).hasMatch() && !clean.contains(name))
                clean.append(name);
        }
    }
    return clean;
}

// A whole-word match of any name, with or without @ in front: "@stevoo" and
// "Stevoo," count, "stevoorama" and "a.stevoo@example" do not.
QRegularExpression mentionPattern(const QStringList &names) {
    QStringList escaped;
    for (const auto &name : names)
        escaped.append(QRegularExpression::escape(name));
    return QRegularExpression(R"((?<![\p{L}\p{N}_@.])@?(?:)" + escaped.join('|') + R"()(?![\p{L}\p{N}_@]))",
                              QRegularExpression::CaseInsensitiveOption
                                  | QRegularExpression::UseUnicodePropertiesOption);
}

// Names one message for later comparison: its id, or its time when it has none.
QString messageKey(const QJsonObject &message) {
    const auto id = message.value("guid").toString();
    if (!id.isEmpty())
        return id;
    const auto time = message.value("dateCreated").toInteger();
    return time > 0 ? QString::number(time) : QString();
}

// Every phone number and email a BlueBubbles contact lists, as address keys.
QStringList contactAddressKeys(const QJsonObject &contact) {
    QStringList keys;
    for (const auto &list : {"phoneNumbers", "emails", "emailAddresses", "addresses", "phones"}) {
        for (const auto &item : contact.value(list).toArray()) {
            const auto entry = item.toObject();
            QString address = item.toString();
            for (const auto &field : {"address", "value", "email", "phone", "number"}) {
                if (!address.isEmpty())
                    break;
                address = entry.value(field).toString().trimmed();
            }
            address = addressKey(address);
            if (!address.isEmpty())
                keys.append(address);
        }
    }
    keys.removeDuplicates();
    return keys;
}

QString aliasSettingsKey(QUrl server) {
    if (server.port() == (server.scheme() == "https" ? 443 : 80))
        server.setPort(-1);
    server = server.adjusted(QUrl::NormalizePathSegments | QUrl::StripTrailingSlash);
    if (server.path() == "/")
        server.setPath({});
    const auto hash = QCryptographicHash::hash(server.toEncoded(), QCryptographicHash::Sha256).toHex();
    return "contactAliases/" + QString::fromLatin1(hash);
}

bool isConcreteService(QStringView service) {
    return service == u"iMessage" || service == u"SMS" || service == u"RCS";
}

bool chatAliases(QStringView first, QStringView second) {
    const auto firstSeparator = first.indexOf(u';');
    const auto secondSeparator = second.indexOf(u';');
    if (firstSeparator < 0 || secondSeparator < 0 || first.sliced(firstSeparator) != second.sliced(secondSeparator))
        return false;
    const auto firstService = first.first(firstSeparator);
    const auto secondService = second.first(secondSeparator);
    return (firstService == u"any" && isConcreteService(secondService))
        || (secondService == u"any" && isConcreteService(firstService));
}

} // namespace

Backend::Backend(QObject *parent, const QString &telegramProgram)
    : QObject(parent), m_telegram(telegramProgram), m_avatarCache(std::make_shared<AvatarCache>()) {
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
        settings.setFallbacksEnabled(false);
        m_showAvatars = settings.value("showAvatars", true).toBool();
        m_textZoom = std::clamp(settings.value("textZoom", 0).toInt(), minTextZoom, maxTextZoom);
        m_dismissedReplies = settings.value("dismissedReplies").toMap();
        m_mentionNames = cleanMentionNames(settings.value("mentionNames").toStringList());
        m_mentionPattern = mentionPattern(m_mentionNames);
    }
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &Backend::startFeed);
    m_feedDeadline.setSingleShot(true);
    connect(&m_feedDeadline, &QTimer::timeout, this, &Backend::retryFeed);
    connect(&m_socket, &WebSocketTransport::packetReceived, this, &Backend::handleFeedPacket);
    connect(&m_socket, &WebSocketTransport::disconnected, this, [this](bool rejected) {
        if (rejected)
            stopFeed();
        else
            retryFeed();
    });
    m_recentSync.setInterval(recentSyncInterval);
    connect(&m_recentSync, &QTimer::timeout, this, &Backend::refreshOpenView);
    connect(&m_telegram, &TelegramTransport::ready, this, &Backend::handleTelegramReady);
    connect(&m_telegram, &TelegramTransport::eventReceived, this, &Backend::handleTelegramEvent);
    connect(&m_telegram, &TelegramTransport::disconnected, this, [this](const QString &problem) {
        handleTelegramReady(false, problem);
        if (m_telegramAuthorized)
            QTimer::singleShot(3000, this, [this] {
                if (m_telegramAuthorized && !m_telegramConnected && !m_telegramConnecting)
                    connectTelegram();
            });
    });
}

Backend::~Backend() {
    m_telegram.disconnect(this);
    m_telegram.stop();
    m_socket.close();
    for (auto *reply : m_requests)
        reply->disconnect(this);
}

bool Backend::live() const {
    if (!m_chatId.isEmpty())
        return isTelegram(m_chatId) ? m_telegramConnected : m_live;
    return m_live || m_telegramConnected;
}

QString Backend::telegramError() const {
    if (m_telegramError.isEmpty())
        return {};
    if (m_telegramError == "needs_login")
        return tr("Sign in to Telegram before connecting.");
    if (m_telegramError == "helper_missing")
        return tr("Telegram support is not installed.");
    return tr("Could not connect to Telegram.");
}

void Backend::restoreTelegram() {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    if (settings.value("telegramEnabled").toBool())
        connectTelegram();
}

void Backend::connectTelegram() {
    if (m_telegramConnecting || m_telegramConnected)
        return;
    ++m_telegramGeneration;
    m_loadingTelegramPhoto = false;
    m_telegramPhotoAsked.clear();
    m_telegramConnecting = true;
    m_telegramError.clear();
    emit telegramChanged();
    m_telegram.start();
}

void Backend::copyTelegramLoginCommand() const {
    auto executable = TelegramTransport::bundledExecutable();
    executable.replace(u'\'', QStringLiteral("'\\''"));
    QGuiApplication::clipboard()->setText(u'\'' + executable + QStringLiteral("' login"));
}

void Backend::copyText(const QString &text) const {
    if (!text.isEmpty())
        QGuiApplication::clipboard()->setText(text);
}

void Backend::disconnectTelegram() {
    const bool wasConfigured = configured();
    ++m_telegramGeneration;
    m_loadingTelegramPhoto = false;
    m_telegramPhotoAsked.clear();
    m_telegramPhotos.clear();
    m_telegramAuthorized = false;
    m_telegramConnected = false;
    m_telegramConnecting = false;
    m_loadingTelegramChats = false;
    m_telegramError.clear();
    m_telegram.stop();
    saveTelegramEnabled(false);
    removeNetworkChats(true);
    emit telegramChanged();
    emit liveChanged();
    if (wasConfigured != configured())
        emit configuredChanged();
}

void Backend::handleTelegramReady(bool available, const QString &problem) {
    const bool wasConfigured = configured();
    m_telegramConnecting = false;
    m_telegramConnected = available;
    if (!available)
        m_loadingTelegramChats = false;
    m_telegramError = available ? QString{} : (problem.isEmpty() ? QStringLiteral("unavailable") : problem);
    if (available) {
        if (!m_telegramAuthorized)
            m_telegramUnreadSince = QDateTime::currentMSecsSinceEpoch();
        m_telegramAuthorized = true;
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
        settings.setFallbacksEnabled(false);
        m_telegramAliases = settings.value("telegramContactAliases").toMap();
        saveTelegramEnabled(true);
        loadTelegramChats();
        for (const auto &id : paneIds())
            if (isTelegram(id))
                loadMessages(id, false);
    }
    emit telegramChanged();
    emit liveChanged();
    if (wasConfigured != configured())
        emit configuredChanged();
}

QVariantList Backend::messages() const {
    const auto pane = m_panes.constFind(m_chatId);
    return pane == m_panes.cend() ? QVariantList{} : pane->rendered;
}

QVariantList Backend::panes() const {
    QVariantList result;
    for (const auto &id : m_paneOrder) {
        const auto pane = m_panes.constFind(id);
        result.append(QVariantMap{
            {"id", id},
            {"title", pane->title},
            {"messages", pane->rendered},
            {"messageRevision", pane->messageRevision},
            {"loading", pane->loading},
        });
    }
    return result;
}

QString Backend::chatTitle() const {
    const auto pane = m_panes.constFind(m_chatId);
    return pane == m_panes.cend() ? QString{} : pane->title;
}

bool Backend::canAliasActiveContact() const {
    const auto pane = m_panes.constFind(m_chatId);
    return pane != m_panes.cend() && pane->canAliasContact;
}

QString Backend::contactAlias(const QString &chatId) const {
    const auto chat = m_chatData.constFind(chatId);
    const auto &aliases = isTelegram(chatId) ? m_telegramAliases : m_contactAliases;
    return chat == m_chatData.cend() ? QString{} : aliases.value(contactAliasKey(*chat)).toString();
}

bool Backend::setContactAlias(const QString &chatId, const QString &alias) {
    const auto chat = m_chatData.constFind(chatId);
    if (chat == m_chatData.cend())
        return false;
    const auto key = contactAliasKey(*chat);
    const auto name = alias.trimmed();
    if (key.isEmpty() || name.size() > 100)
        return false;
    const bool telegram = isTelegram(chatId);
    auto &aliases = telegram ? m_telegramAliases : m_contactAliases;
    if (aliases.value(key).toString() == name)
        return true;

    auto updated = aliases;
    if (name.isEmpty())
        updated.remove(key);
    else
        updated.insert(key, name);

    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    const auto settingsKey = telegram ? QStringLiteral("telegramContactAliases") : aliasSettingsKey(m_server);
    if (updated.isEmpty())
        settings.remove(settingsKey);
    else
        settings.setValue(settingsKey, updated);
    settings.sync();
    if (settings.status() != QSettings::NoError)
        return false;

    aliases = std::move(updated);
    rebuildChats();
    rebuildMessages();
    return true;
}

bool Backend::loading() const {
    const auto pane = m_panes.constFind(m_chatId);
    return pane == m_panes.cend() ? m_loadingChats || m_loadingTelegramChats : pane->loading;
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

void Backend::setWindowActive(bool active) {
    if (active == m_recentSync.isActive())
        return;
    if (active) {
        m_recentSync.start();
        clearOpenedUnread();
        refreshOpenView();
        if (!m_chatId.isEmpty())
            loadRecentMessages();
    } else {
        m_recentSync.stop();
    }
}

void Backend::setConversationsVisible(bool visible) {
    if (m_conversationsVisible == visible)
        return;
    m_conversationsVisible = visible;
    clearOpenedUnread();
}

bool Backend::openConnection(const QString &url, const QString &password) {
    if (sending())
        return false;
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
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    m_contactAliases = settings.value(aliasSettingsKey(m_server)).toMap();
    m_unreadSince = QDateTime::currentMSecsSinceEpoch();
    m_contacts.clear();
    resetAvatars();
    m_loadingChats = false;
    m_reloadChats = false;
    m_loadingRecent = false;
    m_lastRecentSync = 0;
    m_loadingContacts = false;
    m_contactsLoaded = false;
    m_retryDelay = initialRetryDelay;
    removeNetworkChats(false);
    emit configuredChanged();
    for (auto &pane : m_panes)
        pane.messageRevision = ++m_renderRevision;
    emit panesChanged();
    loadChats();
    return true;
}

void Backend::removeNetworkChats(bool telegram) {
    const auto belongs = [telegram](const QString &id) { return isTelegram(id) == telegram; };
    for (const auto &id : m_paneOrder) {
        if (belongs(id))
            m_panes.remove(id);
    }
    m_paneOrder.removeIf(belongs);
    m_chatData.removeIf([&](QHash<QString, Chat>::const_iterator entry) { return belongs(entry.key()); });
    m_unreadChats.removeIf(belongs);
    m_mentionedChats.removeIf(belongs);
    m_seenIncoming.removeIf(belongs);
    m_seenIncomingOrder.removeIf(belongs);
    m_sendErrors.removeIf([&](QHash<QString, Error>::const_iterator entry) { return belongs(entry.key()); });
    m_acceptedOutgoing.removeIf([&](const Outgoing &message) { return belongs(message.chatId); });
    if (m_chatId.isEmpty() || belongs(m_chatId)) {
        if (m_paneOrder.isEmpty())
            closeChat();
        else
            activatePane(m_paneOrder.constFirst());
    }
    rebuildChats();
    emit panesChanged();
}

void Backend::openChat(const QString &id) {
    if (id.isEmpty() || m_chatId == id || !m_chatData.contains(id))
        return;
    if (m_panes.contains(id)) {
        activatePane(id);
    } else {
        const auto slot = m_paneOrder.indexOf(m_chatId);
        addPane(id, slot < 0 ? 0 : slot);
    }
}

bool Backend::openSplit(const QString &id) {
    if (m_paneOrder.size() != 1 || id.isEmpty() || m_panes.contains(id) || !m_chatData.contains(id))
        return false;
    addPane(id, m_paneOrder.size());
    return true;
}

void Backend::swapPanes() {
    if (m_paneOrder.size() != 2)
        return;
    m_paneOrder.swapItemsAt(0, 1);
    emit panesChanged();
}

double Backend::splitRatio(const QString &layout) const {
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    bool valid = false;
    const double ratio = settings.value("splitRatio/" + layout).toDouble(&valid);
    return valid && ratio >= 0.2 && ratio <= 0.8 ? ratio : 0.5;
}

void Backend::setSplitRatio(const QString &layout, double ratio) {
    if (layout.isEmpty() || !(ratio >= 0.2 && ratio <= 0.8))
        return;
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    settings.setValue("splitRatio/" + layout, ratio);
}

void Backend::addPane(const QString &id, qsizetype slot) {
    const auto chat = m_chatData.constFind(id);
    Pane pane;
    pane.generation = ++m_paneGeneration;
    pane.messageRevision = ++m_renderRevision;
    pane.title = chatName(*chat);
    pane.canAliasContact = !contactAliasKey(*chat).isEmpty();
    const auto latestId = chat->latest.value("guid").toString();
    if (!latestId.isEmpty() && !isReaction(chat->latest))
        pane.messages.insert(latestId, {chat->latest, chat->activity});
    if (slot < m_paneOrder.size()) {
        m_panes.remove(m_paneOrder.at(slot));
        m_paneOrder[slot] = id;
    } else {
        m_paneOrder.append(id);
    }
    m_panes.insert(id, std::move(pane));
    activatePane(id);
    loadMessages(id, true);
    rebuildMessages(id);
}

void Backend::activatePane(const QString &id) {
    m_chatId = id;
    setError(m_sendErrors.value(id, m_panes.constFind(id)->historyError));
    clearOpenedUnread();
    emit chatChanged();
    emit messagesChanged();
    emit loadingChanged();
    emit liveChanged();
}

void Backend::closeSplit() {
    if (m_paneOrder.size() != 2)
        return;
    const auto other = m_paneOrder.at(m_paneOrder.constFirst() == m_chatId ? 1 : 0);
    m_panes.remove(other);
    m_paneOrder.removeOne(other);
    emit panesChanged();
}

void Backend::closeChat() {
    m_panes.clear();
    m_paneOrder.clear();
    m_chatId.clear();
    setError(Error::None);
    emit chatChanged();
    emit messagesChanged();
    emit panesChanged();
    emit loadingChanged();
    emit liveChanged();
}

void Backend::refresh() {
    if (!configured())
        return;
    setError(Error::None);
    if (blueBubblesConfigured()) {
        // Ask again for every photo, in case someone changed theirs.
        m_avatarRequested.clear();
        loadChats();
        loadContacts();
    }
    if (m_telegramConnected)
        loadTelegramChats();
    loadOpenedMessages(true);
    loadRecentMessages();
    if (blueBubblesConfigured() && !m_live && !m_feedDeadline.isActive())
        startFeed();
}

void Backend::retranslate() {
    rebuildChats();
    rebuildMessages();
    emit errorChanged();
    emit telegramChanged();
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

bool Backend::openLink(const QString &url) const {
    return MessageLinks::open(url);
}

bool Backend::fetchImage(const QString &id, std::function<void(QByteArray)> finished) {
    if (id.startsWith("tgfile:"))
        return bool(fetchTelegramImage(id, imageDownloadLimit, std::move(finished)));
    return fetchAttachmentImage(id, imageDownloadWidth, imageDownloadLimit, std::move(finished)) != nullptr;
}

std::function<void()> Backend::fetchFullImage(const QString &id, std::function<void(QByteArray)> finished) {
    if (id.startsWith("tgfile:"))
        return fetchTelegramImage(id, fullImageDownloadLimit, std::move(finished));
    // Omit resizing so BlueBubbles keeps the full dimensions while still
    // converting formats such as HEIC that Qt may not be able to display.
    const QPointer<QNetworkReply> reply = fetchAttachmentImage(id, 0, fullImageDownloadLimit, std::move(finished));
    if (!reply)
        return {};
    return [reply] {
        if (reply)
            reply->abort();
    };
}

std::function<void()> Backend::fetchTelegramImage(const QString &id, qint64 sizeLimit,
                                                  std::function<void(QByteArray)> finished) {
    if (!m_telegramConnected || !hasImageAttachment(id))
        return {};

    auto canceled = std::make_shared<bool>(false);
    m_telegram.request("attachment", {{"attachmentGuid", id}, {"limit", sizeLimit}},
                       [canceled, sizeLimit, finished = std::move(finished)](QJsonValue data, QString failure) {
        if (*canceled)
            return;
        const auto encoded = data.toObject().value("base64").toString();
        if (!failure.isEmpty() || encoded.size() > 4 * ((sizeLimit + 2) / 3)) {
            finished({});
            return;
        }
        auto decoded = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
        finished(decoded && decoded.decoded.size() <= sizeLimit ? std::move(decoded.decoded) : QByteArray{});
    });
    return [canceled] { *canceled = true; };
}

QJsonObject Backend::findAttachment(const QString &id, const std::function<bool(const QJsonObject &)> &accept) const {
    // Only an attachment of a message in an open conversation, so a request
    // cannot reach files the window never showed.
    const bool telegram = id.startsWith("tgfile:");
    for (auto pane = m_panes.cbegin(); pane != m_panes.cend(); ++pane) {
        if (isTelegram(pane.key()) != telegram)
            continue;
        for (const auto &message : pane->messages) {
            for (const auto &value : message.data.value("attachments").toArray()) {
                const auto attachment = value.toObject();
                if (attachment.value("guid").toString() == id && accept(attachment))
                    return attachment;
            }
        }
    }
    return {};
}

bool Backend::hasImageAttachment(const QString &id) const {
    return !findAttachment(id, isImageAttachment).isEmpty();
}

QVariantMap Backend::attachmentInfo(const QString &id) const {
    if (id.isEmpty() || id.size() > 512)
        return {};
    return fileAttachment(findAttachment(id, [](const QJsonObject &attachment) {
        return !fileAttachment(attachment).isEmpty();
    }));
}

std::function<void()> Backend::downloadAttachment(const QString &id, const QString &path, qint64 sizeLimit,
                                                  std::function<void(bool)> finished,
                                                  std::function<void(qint64, qint64)> progress) {
    if (path.isEmpty() || QFileInfo::exists(path) || !attachmentInfo(id).value("playable").toBool())
        return {};
    if (id.startsWith("tgfile:"))
        return saveTelegramAttachment(id, path, sizeLimit, std::move(finished), std::move(progress));
    if (!blueBubblesConfigured())
        return {};

    // The file is new and only this user's, like the folder it is in.
    auto file = std::make_shared<QFile>(path);
    if (!file->open(QIODevice::WriteOnly | QIODevice::NewOnly, QFileDevice::ReadOwner | QFileDevice::WriteOwner))
        return {};
    const auto encodedId = QString::fromLatin1(QUrl::toPercentEncoding(id));
    const auto target = file;
    finished = [file, finished = std::move(finished)](bool ok) {
        ok = ok && file->flush();
        file->close();
        if (!ok)
            file->remove();
        finished(ok);
    };
    auto failed = std::make_shared<bool>(false);
    const QPointer<QNetworkReply> reply = request(endpoint("/api/v1/attachment/" + encodedId + "/download"), "GET",
                                                  {}, {}, requestTimeout,
                                                  [target, failed, finished = std::move(finished)](QNetworkReply *reply) {
        bool ok = succeeded(reply) && !*failed && target;
        if (ok) {
            const auto rest = reply->readAll();
            ok = target->write(rest) == rest.size();
        }
        finished(ok);
    }, sizeLimit);
    if (progress)
        connect(reply, &QNetworkReply::downloadProgress, reply, progress);
    // Write as it arrives, so a long video never sits in memory whole.
    connect(reply, &QNetworkReply::readyRead, reply, [reply = reply.data(), target, failed] {
        const auto chunk = reply->readAll();
        if (target->write(chunk) != chunk.size()) {
            *failed = true;
            reply->abort();
        }
    });
    return [reply] {
        if (reply)
            reply->abort();
    };
}

std::function<void()> Backend::saveTelegramAttachment(const QString &id, const QString &path, qint64 sizeLimit,
                                                      std::function<void(bool)> finished,
                                                      std::function<void(qint64, qint64)> progress) {
    if (!m_telegramConnected)
        return {};
    // The helper streams the file to this path itself, so a long video never
    // crosses the pipe or sits in either process's memory.
    if (progress)
        m_telegramSaveProgress.insert(path, std::move(progress));
    auto canceled = std::make_shared<bool>(false);
    m_telegram.request("saveAttachment", {{"attachmentGuid", id}, {"path", path}, {"limit", sizeLimit}},
                       [this, guard = QPointer<Backend>(this), path, canceled, finished = std::move(finished)](QJsonValue, QString failure) {
        if (guard)
            m_telegramSaveProgress.remove(path);
        if (*canceled)
            return;
        if (!failure.isEmpty())
            QFile::remove(path);
        finished(failure.isEmpty() && QFileInfo(path).isFile());
    });
    return [this, guard = QPointer<Backend>(this), path, canceled] {
        *canceled = true;
        if (!guard)
            return;
        m_telegramSaveProgress.remove(path);
        m_telegram.request("cancelSave", {{"path", path}}, [](QJsonValue, QString) {});
    };
}

QNetworkReply *Backend::fetchAttachmentImage(const QString &id, int width, qint64 sizeLimit,
                                           std::function<void(QByteArray)> finished) {
    if (!blueBubblesConfigured() || !hasImageAttachment(id))
        return nullptr;

    const auto encodedId = QString::fromLatin1(QUrl::toPercentEncoding(id));
    auto url = endpoint("/api/v1/attachment/" + encodedId + "/download");
    if (width > 0) {
        QUrlQuery query(url);
        query.addQueryItem("width", QString::number(width));
        url.setQuery(query);
    }
    auto *reply = request(url, "GET", {}, {}, requestTimeout,
                          [sizeLimit, finished = std::move(finished)](QNetworkReply *reply) {
        finished(succeeded(reply) && reply->bytesAvailable() <= sizeLimit ? reply->readAll() : QByteArray());
    }, sizeLimit);
    reply->setReadBufferSize(sizeLimit + 1);
    connect(reply, &QNetworkReply::readyRead, reply, [reply, sizeLimit] {
        if (reply->bytesAvailable() > sizeLimit)
            reply->abort();
    });
    return reply;
}

QNetworkReply *Backend::request(const QUrl &url, const QByteArray &method, const QByteArray &body,
                               const QByteArray &contentType, int timeout, ReplyHandler handler, qint64 sizeLimit) {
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
    const auto limit = sizeLimit > 0 ? sizeLimit : responseLimit;
    connect(reply, &QNetworkReply::downloadProgress, this, [reply, limit](qint64 received, qint64) {
        if (received > limit)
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
    if (!blueBubblesConfigured())
        return;
    if (m_loadingChats) {
        m_reloadChats = true;
        return;
    }
    m_loadingChats = true;
    emit loadingChanged();
    const QByteArray body = json({
        {"with", QJsonArray{"lastmessage", "participants"}},
        {"sort", "lastmessage"},
        {"limit", chatScanLimit},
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
            mergeChats(results.toArray(), false, revision);
            if (m_error == Error::Chats || m_error == Error::Password)
                setError(Error::None);
            rebuildChats();
            rebuildMessages();
            if (!m_contactsLoaded)
                loadContacts();
            if (m_recentSync.isActive() && m_lastRecentSync == 0)
                loadRecentMessages();
        }
        if (denied)
            stopFeed();
        else if (!m_feedDeadline.isActive() && !m_retry.isActive())
            startFeed();
        if (std::exchange(m_reloadChats, false))
            loadChats();
    });
}

void Backend::mergeChats(const QJsonArray &rows, bool telegram, quint64 revision) {
    QHash<QString, Chat> chats;
    qsizetype order = 0;
    for (const auto &value : rows) {
        const auto data = value.toObject();
        const auto id = data.value("guid").toString();
        if (id.isEmpty() || isTelegram(id) != telegram)
            continue;

        Chat entry = {data, data.value("lastMessage").toObject(), 0, order++};
        const auto existing = m_chatData.constFind(id);
        if (existing != m_chatData.cend() &&
            (isReaction(entry.latest) || existing->activity > revision
             || createdAt(existing->latest) > createdAt(entry.latest))) {
            entry.latest = existing->latest;
            entry.activity = existing->activity;
        }
        if (telegram && !(m_conversationsVisible && m_recentSync.isActive() && m_panes.contains(id))) {
            const auto unread = data.value("unreadCount").toInt();
            const bool newerSnapshot = existing == m_chatData.cend()
                || (existing->activity <= revision
                    && (unread > existing->details.value("unreadCount").toInt()
                        || createdAt(entry.latest) > createdAt(existing->latest)
                        || entry.latest.value("text") != existing->latest.value("text")));
            if (unread > 0 && newerSnapshot)
                m_unreadChats.insert(id);
        }
        observeIncoming(id, entry.latest, createdAt(entry.latest) > (telegram ? m_telegramUnreadSince : m_unreadSince));
        chats.insert(id, entry);
    }

    // A snapshot only replaces the network it came from. Keep visible chats,
    // unread rows, and newer activity even if they fell outside its page.
    for (auto it = m_chatData.cbegin(); it != m_chatData.cend(); ++it) {
        if ((isTelegram(it.key()) != telegram || m_panes.contains(it.key()) || it->observedOnly
             || it->activity > revision || m_unreadChats.contains(it.key())) && !chats.contains(it.key()))
            chats.insert(it.key(), it.value());
    }
    m_chatData = std::move(chats);
}

void Backend::loadTelegramChats() {
    if (!m_telegramConnected || m_loadingTelegramChats)
        return;
    m_loadingTelegramChats = true;
    emit loadingChanged();
    m_telegram.request("chats", {{"limit", chatLimit}},
                       [this, revision = m_activity, generation = m_telegramGeneration](QJsonValue data, QString failure) {
        if (generation != m_telegramGeneration)
            return;
        m_loadingTelegramChats = false;
        if (m_telegramConnected && failure.isEmpty() && data.isArray()) {
            mergeChats(data.toArray(), true, revision);
            rebuildChats();
            rebuildMessages();
        }
        emit loadingChanged();
    });
}

void Backend::handleTelegramEvent(const QString &event, const QJsonObject &data) {
    if (!m_telegramConnected)
        return;
    if (event == "progress") {
        const auto path = data.value("path").toString();
        if (const auto progress = m_telegramSaveProgress.value(path))
            progress(data.value("received").toInteger(), data.value("total").toInteger());
        return;
    }
    if (event == "resync") {
        loadTelegramChats();
        for (const auto &id : paneIds())
            if (isTelegram(id))
                loadMessages(id, false);
        return;
    }
    if (event != "new-message" && event != "updated-message")
        return;
    const auto chatId = data.value("chatGuid").toString();
    if (!isTelegram(chatId))
        return;
    const bool known = m_chatData.contains(chatId);
    if (receiveRoutedMessage(data, m_activity, event == "new-message", true, true))
        rebuildMessages();
    if (!known)
        loadTelegramChats();
}

void Backend::markTelegramRead(const QString &id) {
    if (m_telegramConnected && isTelegram(id))
        m_telegram.request("markRead", {{"chatGuid", id}}, {});
}

void Backend::loadContacts() {
    if (!blueBubblesConfigured() || m_loadingContacts)
        return;
    m_loadingContacts = true;
    request(endpoint("/api/v1/contact/query"), "POST", "{}", "application/json", requestTimeout,
            [this](QNetworkReply *reply) {
        m_loadingContacts = false;
        const auto root = QJsonDocument::fromJson(reply->readAll()).object();
        const auto contacts = arrayResult(root, "contacts");
        if (!succeeded(reply) || appError(root) || !contacts.isArray())
            return;

        QHash<QString, QString> names;
        for (const auto &value : contacts.toArray()) {
            const auto contact = value.toObject();
            const auto name = contactDisplayName(contact);
            if (name.isEmpty())
                continue;
            for (const auto &address : contactAddressKeys(contact)) {
                auto existing = names.find(address);
                if (existing == names.end())
                    names.insert(address, name);
                else if (*existing != name)
                    existing->clear();
            }
        }
        m_contactsLoaded = true;
        m_contacts = std::move(names);
        rebuildChats();
        rebuildMessages();
    });
}

QQuickImageProvider *Backend::createAvatarProvider() const {
    return new AvatarProvider(m_avatarCache);
}

void Backend::resetAvatars() {
    ++m_avatarGeneration;
    m_avatars.clear();
    m_avatarRequested.clear();
    m_loadingAvatars = false;
    QMutexLocker lock(&m_avatarCache->mutex);
    m_avatarCache->images.clear();
}

// Photos of the people in the listed one-to-one chats, a batch at a time, each
// address asked for once until a refresh. Only thumbnails are requested.
void Backend::loadContactAvatars() {
    if (!blueBubblesConfigured() || !m_contactsLoaded || m_loadingAvatars)
        return;
    QStringList wanted;
    for (const auto &row : std::as_const(m_chats)) {
        const auto id = row.toMap().value("id").toString();
        const auto chat = m_chatData.constFind(id);
        if (chat == m_chatData.cend() || isTelegram(id) || isGroupChat(chat->details))
            continue;
        for (const auto &address : directAddresses(chat->details)) {
            const auto key = addressKey(address);
            if (key.isEmpty() || !looksLikeAddress(key) || m_avatarRequested.contains(key))
                continue;
            m_avatarRequested.insert(key);
            wanted.append(address);
        }
        if (wanted.size() >= avatarBatch)
            break;
    }
    if (wanted.isEmpty())
        return;

    m_loadingAvatars = true;
    const auto generation = m_avatarGeneration;
    const QJsonObject body{
        {"addresses", QJsonArray::fromStringList(wanted)},
        {"extraProperties", QJsonArray{"contactThumbnailImage"}},
    };
    request(endpoint("/api/v1/contact/query"), "POST", json(body), "application/json", requestTimeout,
            [this, generation](QNetworkReply *reply) {
        if (generation != m_avatarGeneration)
            return;
        m_loadingAvatars = false;
        const auto root = QJsonDocument::fromJson(reply->readAll()).object();
        const auto contacts = arrayResult(root, "contacts");
        bool added = false;
        if (succeeded(reply) && !appError(root) && contacts.isArray()) {
            for (const auto &value : contacts.toArray()) {
                const auto contact = value.toObject();
                const auto encoded = contact.value("avatar").toString().toLatin1();
                if (encoded.isEmpty() || encoded.size() > avatarBytesLimit * 4 / 3 + 4)
                    continue;
                const auto decoded = QByteArray::fromBase64Encoding(encoded, QByteArray::AbortOnBase64DecodingErrors);
                const auto id = decoded ? storeAvatar(decoded.decoded) : QString();
                if (id.isEmpty())
                    continue;
                for (const auto &key : contactAddressKeys(contact)) {
                    if (m_avatars.value(key) != id) {
                        m_avatars.insert(key, id);
                        added = true;
                    }
                }
            }
        }
        // Refreshes the rows, then asks for any addresses still left.
        if (added)
            rebuildChats();
        else
            loadContactAvatars();
    }, avatarResponseLimit);
}

// Checks, crops and keeps a photo; returns its image id, or empty when the
// bytes are no picture, too large, or the cache is full.
QString Backend::storeAvatar(const QByteArray &bytes) {
    QImage photo;
    if (bytes.isEmpty() || bytes.size() > avatarBytesLimit || !photo.loadFromData(bytes) || photo.isNull())
        return {};
    const auto id = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex().left(24));
    QMutexLocker lock(&m_avatarCache->mutex);
    if (!m_avatarCache->images.contains(id)) {
        if (m_avatarCache->images.size() >= avatarLimit)
            return {};
        m_avatarCache->images.insert(id, roundAvatar(photo));
    }
    return id;
}

// Profile and group photos of the listed Telegram chats, one at a time, each
// version once: a chat's photoId changes when its picture does.
void Backend::loadTelegramPhotos() {
    if (!m_telegramConnected || m_loadingTelegramPhoto)
        return;
    QString chatId;
    QString key;
    for (const auto &row : std::as_const(m_chats)) {
        const auto id = row.toMap().value("id").toString();
        const auto chat = m_chatData.constFind(id);
        if (!isTelegram(id) || chat == m_chatData.cend())
            continue;
        const auto photo = chat->details.value("photoId").toString();
        if (photo.isEmpty() || photo.size() > 64)
            continue;
        const auto candidate = id + '@' + photo;
        if (m_telegramPhotos.contains(candidate) || m_telegramPhotoAsked.contains(candidate))
            continue;
        chatId = id;
        key = candidate;
        break;
    }
    if (chatId.isEmpty())
        return;

    m_telegramPhotoAsked.insert(key);
    m_loadingTelegramPhoto = true;
    const auto generation = m_telegramGeneration;
    m_telegram.request("chatPhoto", {{"chatGuid", chatId}},
                       [this, generation, key](QJsonValue data, QString failure) {
        if (generation != m_telegramGeneration)
            return;
        m_loadingTelegramPhoto = false;
        const auto encoded = data.toObject().value("base64").toString().toLatin1();
        QString image;
        if (failure.isEmpty() && encoded.size() <= avatarBytesLimit * 4 / 3 + 4) {
            const auto decoded = QByteArray::fromBase64Encoding(encoded, QByteArray::AbortOnBase64DecodingErrors);
            if (decoded)
                image = storeAvatar(decoded.decoded);
        }
        if (!image.isEmpty()) {
            m_telegramPhotos.insert(key, image);
            rebuildChats();
        } else {
            loadTelegramPhotos();
        }
    });
}

// A chat's photo as an image URL, or empty: the contact's photo for a one-to-one
// iMessage chat, the profile or group photo for Telegram.
QString Backend::chatAvatar(const Chat &chat) const {
    const auto id = chat.details.value("guid").toString();
    if (isTelegram(id)) {
        const auto image = m_telegramPhotos.value(id + '@' + chat.details.value("photoId").toString());
        return image.isEmpty() ? QString() : "image://avatars/" + image;
    }
    if (m_avatars.isEmpty() || isGroupChat(chat.details))
        return {};
    for (const auto &address : directAddresses(chat.details)) {
        const auto key = addressKey(address);
        if (key.isEmpty())
            continue;
        if (const auto exact = m_avatars.constFind(key); exact != m_avatars.cend())
            return "image://avatars/" + exact.value();
        if (!key.front().isDigit() && !key.startsWith('+'))
            continue;
        QString match;
        bool ambiguous = false;
        for (auto it = m_avatars.cbegin(); it != m_avatars.cend(); ++it) {
            if (!matchesNationalNumber(key, it.key()))
                continue;
            ambiguous |= !match.isEmpty() && match != it.value();
            match = it.value();
        }
        if (!match.isEmpty() && !ambiguous)
            return "image://avatars/" + match;
    }
    return {};
}

void Backend::loadOpenedMessages(bool reportErrors) {
    const auto ids = m_paneOrder;
    for (const auto &id : ids) {
        const auto pane = m_panes.constFind(id);
        if (pane != m_panes.cend() && (reportErrors || !pane->loading))
            loadMessages(id, reportErrors);
    }
}

void Backend::loadMessages(const QString &chatId, bool reportErrors) {
    auto pane = m_panes.find(chatId);
    const bool telegram = isTelegram(chatId);
    if (pane == m_panes.end() || (telegram ? !m_telegramConnected : !blueBubblesConfigured()))
        return;
    if (pane->loading) {
        pane->reload = true;
        return;
    }
    pane->loading = true;

    const auto complete = [this, chatId, generation = pane->generation, revision = m_activity,
                           reportErrors](const QJsonArray &rows, Error failure) {
        finishHistory(chatId, generation, revision, reportErrors, rows, failure);
    };
    if (telegram) {
        m_telegram.request("messages", {{"chatGuid", chatId}, {"limit", messageLimit}},
                           [complete](QJsonValue data, QString failure) {
            complete(data.toArray(), failure.isEmpty() && data.isArray() ? Error::None : Error::Messages);
        });
    } else {
        const auto chatPath = "/api/v1/chat/" + QString::fromLatin1(QUrl::toPercentEncoding(chatId));
        auto url = endpoint(chatPath + "/message");
        QUrlQuery query(url);
        query.addQueryItem("limit", QString::number(messageLimit));
        query.addQueryItem("with", "attachments");
        query.addQueryItem("withAttachments", "true");
        query.addQueryItem("includeAttachments", "true");
        url.setQuery(query);

        request(url, "GET", {}, {}, requestTimeout, [complete](QNetworkReply *reply) {
            const auto root = QJsonDocument::fromJson(reply->readAll()).object();
            const auto results = arrayResult(root, "messages");
            const auto failure = rejected(reply) || root.value("status") == 401 ? Error::Password : Error::Messages;
            complete(results.toArray(), succeeded(reply) && results.isArray() && !appError(root) ? Error::None : failure);
        });
    }
    if (chatId == m_chatId)
        emit loadingChanged();
    emit panesChanged();
}

void Backend::finishHistory(const QString &chatId, quint64 generation, quint64 revision,
                            bool reportErrors, const QJsonArray &rows, Error failure) {
    auto pane = m_panes.find(chatId);
    if (pane == m_panes.end() || pane->generation != generation)
        return;
    pane->loading = false;
    const auto reload = std::exchange(pane->reload, false);

    if (failure != Error::None) {
        if (reportErrors) {
            pane->historyError = failure;
            if (chatId == m_chatId)
                setError(failure);
        }
        rebuildMessages(chatId);
    } else {
        QJsonObject latest;
        QList<QPair<QJsonObject, bool>> observed;
        const auto unreadSince = isTelegram(chatId) ? m_telegramUnreadSince : m_unreadSince;
        // BlueBubbles returns a newest-first page. Fold tapbacks oldest first.
        for (auto i = rows.size(); i > 0; --i) {
            const auto message = rows.at(i - 1).toObject();
            if (isReaction(message))
                pane->tapbacks.apply(message, revision);
        }
        for (const auto &value : rows) {
            auto message = value.toObject();
            const auto id = message.value("guid").toString();
            if (id.isEmpty() || isReaction(message))
                continue;
            const auto existing = pane->messages.constFind(id);
            const bool newMessage = existing == pane->messages.cend();
            // Telegram's short self-echo has no reply header. History can
            // confirm the queued reply even after that echo introduced its ID.
            if (newMessage || (!replyParent(message).isEmpty() && replyParent(existing->data).isEmpty()))
                confirmOutgoing(chatId, message);
            observed.append({message, newMessage && createdAt(message) > unreadSince});
            quint64 activity = 0;
            const auto parent = replyParent(message);
            if (!newMessage && existing->activity > revision) {
                applyFields(message, existing->data);
                activity = existing->activity;
            }
            fillReplyParent(message, parent);
            if (!newMessage)
                fillReplyParent(message, replyParent(existing->data));
            pane->messages[id] = {message, activity};
            if (latest.isEmpty() || createdAt(message) > createdAt(latest))
                latest = message;
        }
        pane->historyError = Error::None;
        if (chatId == m_chatId && m_error == Error::Messages)
            setError(Error::None);
        bool unreadChanged = false;
        for (const auto &[message, mayMarkUnread] : observed)
            unreadChanged |= observeIncoming(chatId, message, mayMarkUnread);
        rebuildMessages(chatId);
        if (!latest.isEmpty())
            receiveMessage(latest, chatId, revision);
        if (unreadChanged)
            rebuildChats();
    }
    if (chatId == m_chatId)
        emit loadingChanged();
    emit panesChanged();
    if (reload)
        loadMessages(chatId, true);
}

void Backend::loadReplyParent(const QString &chatId, Pane &pane, const QString &id) {
    // An empty entry records an attempted lookup for this open conversation.
    pane.replyParents.insert(id, {});
    const auto complete = [this, id, chatId, generation = pane.generation](const QJsonObject &original) {
        storeReplyParent(chatId, generation, id, original);
    };
    if (isTelegram(chatId)) {
        m_telegram.request("message", {{"chatGuid", chatId}, {"messageGuid", id}},
                           [complete](QJsonValue data, QString failure) {
            if (failure.isEmpty())
                complete(data.toObject());
        });
        return;
    }
    const auto encodedId = QString::fromLatin1(QUrl::toPercentEncoding(id));
    auto url = endpoint("/api/v1/message/" + encodedId);
    QUrlQuery query(url);
    query.addQueryItem("with", "chats,attachments");
    url.setQuery(query);

    request(url, "GET", {}, {}, requestTimeout, [complete](QNetworkReply *reply) {
        if (!succeeded(reply) || reply->bytesAvailable() > replyParentLimit)
            return;
        const auto root = QJsonDocument::fromJson(reply->readAll()).object();
        if (!appError(root))
            complete(root.value("data").toObject());
    }, replyParentLimit);
}

void Backend::storeReplyParent(const QString &chatId, quint64 generation, const QString &id,
                              const QJsonObject &original) {
    auto pane = m_panes.find(chatId);
    if (pane == m_panes.end() || pane->generation != generation
        || original.value("guid").toString() != id || isReaction(original))
        return;
    const auto cached = pane->replyParents.constFind(id);
    if (cached == pane->replyParents.cend() || !cached->isEmpty())
        return;

    const auto chats = original.value("chats").toArray();
    const auto belongsToChat = [this, &chatId](const QJsonValue &chat) {
        return resolveEventChat(chat.toObject().value("guid").toString()) == chatId;
    };
    if (resolveEventChat(original.value("chatGuid").toString()) != chatId
        && !std::any_of(chats.cbegin(), chats.cend(), belongsToChat))
        return;

    pane->replyParents.insert(id, original);
    rebuildMessages(chatId);
}

void Backend::refreshOpenView() {
    if (m_chatId.isEmpty()) {
        loadRecentMessages();
    } else {
        // As in imessage-tui, keep the visible transcripts current even if
        // the realtime feed never delivered a particular message.
        loadOpenedMessages(false);
    }
}

void Backend::loadRecentMessages() {
    if (!blueBubblesConfigured() || m_loadingRecent || m_error == Error::Password || (m_loadingChats && m_chatData.isEmpty()))
        return;

    // The Mac's database can expose a message without emitting a live event.
    // Overlap requests so a message indexed slightly late is still picked up.
    const auto requestedAt = QDateTime::currentMSecsSinceEpoch();
    const auto after = m_lastRecentSync ? std::min(requestedAt, m_lastRecentSync) - recentSyncOverlap
                                       : requestedAt - initialRecentWindow;
    const auto body = json({
        {"with", QJsonArray{"chats", "attachments"}},
        {"after", after},
        {"sort", "DESC"},
        {"limit", messageLimit},
    });
    m_loadingRecent = true;
    request(endpoint("/api/v1/message/query"), "POST", body, "application/json", requestTimeout,
            [this, requestedAt, revision = m_activity](QNetworkReply *reply) {
        m_loadingRecent = false;
        const auto root = QJsonDocument::fromJson(reply->readAll()).object();
        const auto messages = arrayResult(root, "messages");
        if (!succeeded(reply) || appError(root) || !messages.isArray())
            return;

        m_lastRecentSync = requestedAt;
        const auto rows = messages.toArray();
        bool tapbacksChanged = false;
        for (auto i = rows.size(); i > 0; --i) {
            const auto message = rows.at(i - 1).toObject();
            if (isReaction(message))
                tapbacksChanged |= receiveRoutedMessage(message, revision, false);
        }
        for (const auto &value : rows) {
            const auto message = value.toObject();
            if (!isReaction(message))
                receiveRoutedMessage(message, revision, createdAt(message) > m_unreadSince);
        }
        if (tapbacksChanged)
            rebuildMessages();
    });
}

bool Backend::send(const QString &text, const QString &replyTo) {
    if (m_chatId.isEmpty() || text.trimmed().isEmpty())
        return false;
    const bool telegram = isTelegram(m_chatId);
    if (telegram ? !m_telegramConnected : !blueBubblesConfigured()) {
        setError(Error::Send);
        return false;
    }
    QVariantMap quote;
    QString threadOriginator;
    if (!replyTo.isEmpty()) {
        const auto pane = m_panes.constFind(m_chatId);
        if (!validResourceId(replyTo) || pane == m_panes.cend() || !pane->messages.contains(replyTo)) {
            setError(Error::Send);
            return false;
        }
        const auto &original = pane->messages.constFind(replyTo)->data;
        quote = messageQuote(original);
        quote.insert("id", replyTo);
        const auto root = replyParent(original);
        // An iMessage reply to another reply can echo the root of the thread.
        threadOriginator = !telegram && validResourceId(root) ? root : replyTo;
    }
    const bool start = !sending();
    m_outgoing.enqueue({m_chatId, QUuid::createUuid().toString(QUuid::WithoutBraces), text,
                        QDateTime::currentMSecsSinceEpoch(), std::move(quote), std::move(threadOriginator)});
    m_sendErrors.remove(m_chatId);
    setError(Error::None);
    rebuildMessages();
    if (start) {
        emit sendingChanged();
        sendNext();
    }
    return true;
}

void Backend::sendNext() {
    if (m_outgoing.isEmpty() || m_outgoing.head().startedAt)
        return;
    auto &next = m_outgoing.head();
    next.startedAt = QDateTime::currentMSecsSinceEpoch();
    const auto tempId = next.tempId;
    const auto replyTo = next.replyTo();
    if (isTelegram(next.chatId)) {
        QJsonObject payload{{"chatGuid", next.chatId}, {"text", next.text}, {"echoGuid", tempId}};
        if (!replyTo.isEmpty())
            payload.insert("replyToGuid", replyTo);
        m_telegram.request("send", std::move(payload),
                           [this, tempId](QJsonValue data, QString failure) {
            finishSend(tempId, data.toObject(), failure.isEmpty() ? Error::None : Error::Send,
                       failure == "unavailable" || failure == "timeout");
        });
        return;
    }

    QJsonObject payload{
        {"chatGuid", next.chatId},
        {"message", next.text},
        {"method", replyTo.isEmpty() ? "apple-script" : "private-api"},
        {"tempGuid", tempId},
    };
    if (!replyTo.isEmpty()) {
        payload.insert("selectedMessageGuid", replyTo);
        payload.insert("partIndex", 0);
    }
    request(endpoint("/api/v1/message/text"), "POST", json(payload), "application/json", requestTimeout,
            [this, tempId](QNetworkReply *reply) {
        const auto result = QJsonDocument::fromJson(reply->readAll()).object();
        auto message = result.value("data").toObject();
        const bool hasMessage = !message.value("guid").toString().isEmpty();
        const int status = result.value("status").toInt();
        const bool ok = succeeded(reply) && !appError(result) && (hasMessage || (status >= 200 && status < 300));
        const auto failure = rejected(reply) || status == 401 || status == 403 ? Error::Password : Error::Send;
        finishSend(tempId, std::move(message), ok ? Error::None : failure, !httpStatus(reply));
    });
}

void Backend::finishSend(const QString &tempId, QJsonObject message, Error failure, bool uncertain) {
    if (m_outgoing.isEmpty() || m_outgoing.head().tempId != tempId)
        return;
    const auto sent = m_outgoing.dequeue();
    const bool ok = failure == Error::None;
    if (ok && !message.value("guid").toString().isEmpty()) {
        message.insert("isFromMe", true);
        message.insert("tempGuid", sent.tempId);
        fillReplyParent(message, sent.threadOriginator);
        receiveMessage(message, sent.chatId, m_activity);
    } else if (ok && !sent.confirmed) {
        // A send may be acknowledged before its canonical message arrives.
        m_acceptedOutgoing.append(sent);
        while (m_acceptedOutgoing.size() > messageLimit)
            m_acceptedOutgoing.removeFirst();
        loadMessages(sent.chatId, false);
        if (!isTelegram(sent.chatId))
            loadRecentMessages();
    } else if (!ok && !(sent.confirmed && uncertain)) {
        m_sendErrors.insert(sent.chatId, failure);
        if (m_chatId == sent.chatId)
            setError(failure);
        emit sendFailed(sent.chatId, sent.text, sent.reply);
    }
    rebuildMessages();
    if (sending())
        sendNext();
    else
        emit sendingChanged();
}

bool Backend::Outgoing::matches(const QString &chat, const QJsonObject &message) const {
    if (chat != chatId || !startedAt || !message.value("isFromMe").toBool() || isReaction(message))
        return false;
    const auto tempGuid = message.value("tempGuid").toString();
    if (!tempGuid.isEmpty())
        return tempGuid == tempId;
    const auto date = ::createdAt(message);
    // Older servers omit tempGuid in live events. Only consider an echo very
    // close to the active send, never a message still waiting in the queue.
    const int echoWindow = isTelegram(chatId) ? 45000 : requestTimeout;
    const auto parent = replyParent(message);
    return date >= startedAt - 10000 && date <= startedAt + echoWindow
        && message.value("text").toString() == text && (parent == threadOriginator || parent == replyTo());
}

void Backend::confirmOutgoing(const QString &chat, QJsonObject &message) {
    for (auto it = m_acceptedOutgoing.begin(); it != m_acceptedOutgoing.end(); ++it) {
        if (it->matches(chat, message)) {
            fillReplyParent(message, it->threadOriginator);
            m_acceptedOutgoing.erase(it);
            return;
        }
    }
    if (!m_outgoing.isEmpty()) {
        auto &current = m_outgoing.head();
        if (current.matches(chat, message)) {
            fillReplyParent(message, current.threadOriginator);
            current.confirmed = true;
        }
    }
}

QString Backend::contactName(const QString &address) const {
    const auto key = addressKey(address);
    if (key.isEmpty())
        return {};
    if (const auto exact = m_contacts.constFind(key); exact != m_contacts.cend())
        return exact.value();
    if (!key.front().isDigit() && !key.startsWith('+'))
        return {};

    QString match;
    for (auto it = m_contacts.cbegin(); it != m_contacts.cend(); ++it) {
        if (!matchesNationalNumber(key, it.key()))
            continue;
        if (it->isEmpty() || (!match.isEmpty() && match != it.value()))
            return {};
        match = it.value();
    }
    return match;
}

QString Backend::contactAliasKey(const Chat &chat) const {
    if (isGroupChat(chat.details))
        return {};
    const auto id = chat.details.value("guid").toString();
    if (isTelegram(id))
        return id;
    QString first;
    for (const auto &address : directAddresses(chat.details)) {
        const auto key = addressKey(address);
        if (m_contactAliases.contains(key))
            return key;
        if (first.isEmpty())
            first = key;
    }
    return first;
}

QString Backend::aliasForAddresses(const QStringList &addresses) const {
    for (const auto &address : addresses)
        if (const auto alias = m_contactAliases.value(addressKey(address)).toString(); !alias.isEmpty())
            return alias;
    return {};
}

QString Backend::handleName(const QJsonObject &handle) const {
    const auto addresses = handleAddresses(handle);
    if (const auto alias = aliasForAddresses(addresses); !alias.isEmpty())
        return alias;
    for (const auto &candidate : addresses)
        if (const auto name = contactName(candidate); !name.isEmpty())
            return name;
    if (const auto name = contactDisplayName(handle); !name.isEmpty())
        return name;
    return addresses.first().isEmpty() ? addresses.last() : addresses.first();
}

QString Backend::chatName(const Chat &entry) const {
    const auto &chat = entry.details;
    const auto participants = chat.value("participants").toArray();
    const auto displayName = chat.value("displayName").toString().trimmed();
    const auto identifier = chat.value("chatIdentifier").toString();
    if (isTelegram(chat.value("guid").toString())) {
        const auto alias = m_telegramAliases.value(contactAliasKey(entry)).toString();
        if (!alias.isEmpty())
            return alias;
        if (!displayName.isEmpty())
            return displayName;
        const auto sender = contactDisplayName(entry.latest.value("handle").toObject());
        return sender.isEmpty() ? tr("Unknown conversation") : sender;
    }
    if (!isGroupChat(chat)) {
        auto addresses = directAddresses(chat);
        if (const auto alias = aliasForAddresses(addresses); !alias.isEmpty())
            return alias;
        const auto incomingHandle = entry.latest.value("isFromMe") == QJsonValue(false)
            ? entry.latest.value("handle").toObject() : QJsonObject{};
        if (!incomingHandle.isEmpty()) {
            addresses += handleAddresses(incomingHandle);
            addresses.removeAll(QString());
        }
        const auto titleKey = addressKey(displayName);
        if (!displayName.isEmpty() && !looksLikeAddress(titleKey)
            && std::none_of(addresses.cbegin(), addresses.cend(), [&](const QString &address) {
                return addressKey(address) == titleKey;
            }))
            return displayName;

        if (addresses.isEmpty() && looksLikeAddress(titleKey))
            addresses.append(displayName);
        for (const auto &address : addresses)
            if (const auto name = contactName(address); !name.isEmpty())
                return name;
        if (const auto name = contactDisplayName(participants.at(0).toObject()); !name.isEmpty())
            return name;
        if (const auto name = contactDisplayName(incomingHandle); !name.isEmpty())
            return name;
        if (!displayName.isEmpty())
            return displayName;
        return addresses.isEmpty() ? tr("Unknown conversation") : addresses.first();
    }
    if (!displayName.isEmpty())
        return displayName;
    QStringList names;
    for (const auto &participant : participants) {
        const auto name = handleName(participant.toObject());
        if (!name.isEmpty() && !names.contains(name))
            names.append(name);
    }
    if (!names.isEmpty()) {
        while (names.size() > 3)
            names.removeLast();
        return names.join(", ");
    }
    if (!identifier.isEmpty())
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

QVariantMap Backend::messageQuote(const QJsonObject &original) const {
    const auto text = messageText(original).simplified();
    if (text.isEmpty())
        return {{"text", tr("Original message unavailable")}, {"sender", QString{}}};

    const auto sender = original.value("isFromMe").toBool() ? tr("You")
        : handleName(original.value("handle").toObject());
    return {{"text", text}, {"sender", sender.simplified()}};
}

QVariantMap Backend::replyQuote(const QString &chatId, Pane &pane, const QString &id) {
    if (const auto original = pane.messages.constFind(id); original != pane.messages.cend())
        pane.replyParents.insert(id, original->data);
    else if (!pane.loading && !pane.replyParents.contains(id))
        loadReplyParent(chatId, pane, id);

    return messageQuote(pane.replyParents.value(id));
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
    auto otherSlots = std::max<qsizetype>(0, chatLimit - m_unreadChats.size());
    for (const auto &id : keys) {
        const auto entry = m_chatData.value(id);
        const bool unread = m_unreadChats.contains(id);
        if (!unread && otherSlots == 0) {
            if (entry.observedOnly && !m_panes.contains(id))
                m_chatData.remove(id);
            continue;
        }
        if (!unread)
            --otherSlots;
        const QString service = id.section(';', 0, 0);
        const QString preview = isReaction(entry.latest) ? QString{} : messageText(entry.latest);
        const bool mine = entry.latest.value("isFromMe").toBool();
        const auto date = createdAt(entry.latest);
        const bool group = isGroupChat(entry.details);
        // Who wrote the preview, so a group's last line reads "Nora: …".
        const QString sender = preview.isEmpty() ? QString()
            : mine ? tr("You")
            : group ? handleName(entry.latest.value("handle").toObject()).simplified().section(' ', 0, 0)
            : QString();
        chats.append(QVariantMap{
            {"id", id},
            {"title", chatName(entry)},
            {"preview", preview},
            {"sender", sender},
            {"service", service == "SMS" || service == "RCS" ? service : QString()},
            {"network", isTelegram(id) ? QStringLiteral("telegram") : QStringLiteral("imessage")},
            {"group", group},
            {"time", date > 0 ? QDateTime::fromMSecsSinceEpoch(date) : QDateTime()},
            {"awaitingReply", !mine && preview.trimmed().endsWith('?')
                                  && m_dismissedReplies.value(id).toString() != messageKey(entry.latest)},
            {"avatar", chatAvatar(entry)},
            {"unread", unread},
            {"mentioned", unread && m_mentionedChats.contains(id)},
        });
    }
    if (m_chats != chats) {
        m_chats = std::move(chats);
        emit chatsChanged();
    }
    loadContactAvatars();
    loadTelegramPhotos();
    bool titleChanged = false;
    bool activeTitleChanged = false;
    for (auto pane = m_panes.begin(); pane != m_panes.end(); ++pane) {
        const auto entry = m_chatData.value(pane.key());
        const QString title = chatName(entry);
        if (title != pane->title) {
            pane->title = title;
            titleChanged = true;
            activeTitleChanged |= pane.key() == m_chatId;
        }
        const bool canAlias = !contactAliasKey(entry).isEmpty();
        if (canAlias != pane->canAliasContact) {
            pane->canAliasContact = canAlias;
            activeTitleChanged |= pane.key() == m_chatId;
        }
    }
    if (activeTitleChanged)
        emit chatChanged();
    if (titleChanged)
        emit panesChanged();
}

void Backend::rebuildMessages(const QString &chatId) {
    bool changed = false;
    bool activeChanged = false;
    for (auto pane = m_panes.begin(); pane != m_panes.end(); ++pane) {
        if ((!chatId.isEmpty() && pane.key() != chatId) || !renderPane(pane.key(), *pane))
            continue;
        changed = true;
        activeChanged |= pane.key() == m_chatId;
    }
    if (activeChanged)
        emit messagesChanged();
    if (changed)
        emit panesChanged();
}

bool Backend::renderPane(const QString &chatId, Pane &pane) {
    const bool telegram = isTelegram(chatId);
    QList<QString> keys = pane.messages.keys();
    std::sort(keys.begin(), keys.end(), [&pane, telegram](const QString &a, const QString &b) {
        const auto first = createdAt(pane.messages.value(a).data);
        const auto second = createdAt(pane.messages.value(b).data);
        if (first != second)
            return first < second;
        if (telegram) {
            bool aNumeric = false;
            bool bNumeric = false;
            const auto aId = a.section(':', -1).toLongLong(&aNumeric);
            const auto bId = b.section(':', -1).toLongLong(&bNumeric);
            if (aNumeric != bNumeric)
                return aNumeric;
            if (aNumeric && aId != bId)
                return aId < bId;
        }
        return a < b;
    });
    const auto discardCount = std::max<qsizetype>(0, keys.size() - messageLimit);

    const bool group = isGroupChat(m_chatData.value(chatId).details);
    QVariantList messages;
    QSet<QString> replyTargets;
    const auto appendMessage = [&](const QJsonObject &message, const Outgoing *outgoing = nullptr) {
        const auto images = imageAttachments(message);
        const auto files = fileAttachments(message);
        // Every attachment that is not hidden shows itself, so an "Attachment"
        // label is only left for a message whose attachments cannot be shown.
        const bool showsAttachments = !images.isEmpty() || !files.isEmpty();
        const auto text = showsAttachments && message.value("text").toString().trimmed().isEmpty()
            ? QString() : messageText(message);
        if (text.isEmpty() && !showsAttachments)
            return;
        const auto id = message.value("guid").toString();
        const auto target = replyParent(message);
        QVariantMap quote = outgoing ? outgoing->reply : QVariantMap{};
        if (!outgoing && target != id && validResourceId(target)) {
            replyTargets.insert(target);
            quote = replyQuote(chatId, pane, target);
            const auto excerpt = message.value("replyQuote").toString().simplified();
            if (telegram && !excerpt.isEmpty())
                quote.insert("text", excerpt);
        }
        const bool mine = message.value("isFromMe").toBool();
        const auto date = createdAt(message);
        auto reactions = pane.tapbacks.forMessage(id);
        if (telegram) {
            const auto counts = message.value("reactionCounts").toObject();
            for (auto reaction = counts.constBegin(); reaction != counts.constEnd() && reactions.size() < 24; ++reaction)
                if (!reaction.key().isEmpty() && reaction.key().size() <= 32 && reaction.value().toInt() > 0)
                    reactions.append(QVariantMap{{"emoji", reaction.key()}, {"count", reaction.value().toInt()}});
        }
        messages.append(QVariantMap{
            {"id", id},
            {"text", text},
            {"styledText", MessageLinks::styledText(text)},
            {"images", images},
            {"files", files},
            {"reactions", reactions},
            {"reply", quote},
            {"canReply", !outgoing && validResourceId(id)},
            {"sender", group && !mine ? handleName(message.value("handle").toObject()) : QString()},
            {"mine", mine},
            {"mentionsMe", !mine && mentionsMe(text)},
            {"time", date > 0 ? QDateTime::fromMSecsSinceEpoch(date) : QDateTime()},
        });
    };
    // Capture quoted originals before trimming the transcript to its recent rows.
    for (auto i = discardCount; i < keys.size(); ++i)
        appendMessage(pane.messages.value(keys.at(i)).data);
    for (qsizetype i = 0; i < discardCount; ++i)
        pane.messages.remove(keys.at(i));
    pane.replyParents.removeIf([&](QHash<QString, QJsonObject>::const_iterator entry) {
        return !replyTargets.contains(entry.key());
    });
    const auto appendLocalEcho = [&](const Outgoing &message) {
        if (message.chatId == chatId && !message.confirmed)
            appendMessage({{"guid", message.tempId}, {"text", message.text},
                           {"isFromMe", true}, {"dateCreated", message.createdAt}}, &message);
    };
    for (const auto &message : m_acceptedOutgoing)
        appendLocalEcho(message);
    for (const auto &message : m_outgoing)
        appendLocalEcho(message);
    // Only the latest message you sent says when it was read, as in Messages.
    for (auto i = messages.size() - 1; i >= 0; --i) {
        auto row = messages.at(i).toMap();
        if (!row.value("mine").toBool())
            continue;
        const auto stored = pane.messages.constFind(row.value("id").toString());
        const auto read = stored == pane.messages.cend() ? 0 : stored->data.value("dateRead").toInteger();
        if (read > 0) {
            row.insert("readAt", QDateTime::fromMSecsSinceEpoch(read));
            messages[i] = row;
        }
        break;
    }
    if (pane.rendered == messages)
        return false;
    pane.rendered = std::move(messages);
    pane.messageRevision = ++m_renderRevision;
    return true;
}

QString Backend::resolveEventChat(const QString &id) const {
    if (m_chatData.contains(id))
        return id;
    QString match;
    for (auto it = m_chatData.cbegin(); it != m_chatData.cend(); ++it) {
        if (chatAliases(id, it.key())) {
            if (!match.isEmpty())
                return {};
            match = it.key();
        }
    }
    return match.isEmpty() ? id : match;
}

bool Backend::receiveRoutedMessage(const QJsonObject &message, quint64 revision, bool mayMarkUnread,
                                   bool live, bool telegram) {
    auto destinations = message.value("chats").toArray();
    if (const auto id = message.value("chatGuid").toString(); !id.isEmpty())
        destinations.append(QJsonObject{{"guid", id}});
    QSet<QString> delivered;
    bool tapbacksChanged = false;
    const bool tapback = isReaction(message);
    for (const auto &value : destinations) {
        const auto details = value.toObject();
        const auto id = resolveEventChat(details.value("guid").toString());
        if (!id.isEmpty() && isTelegram(id) == telegram && !delivered.contains(id)) {
            delivered.insert(id);
            if (tapback) {
                if (auto pane = m_panes.find(id); pane != m_panes.end())
                    tapbacksChanged |= pane->tapbacks.apply(message, live ? ++m_activity : revision, live);
            } else {
                receiveMessage(message, id, revision, details, mayMarkUnread);
            }
        }
    }
    return tapbacksChanged;
}

void Backend::receiveMessage(const QJsonObject &message, const QString &chatId, quint64 revision,
                             const QJsonObject &details, bool mayMarkUnread) {
    const auto id = message.value("guid").toString();
    if (id.isEmpty() || isReaction(message))
        return;

    const auto existing = m_chatData.constFind(chatId);
    const auto opened = m_panes.constFind(chatId);
    const bool latest = existing != m_chatData.cend() && existing->latest.value("guid").toString() == id;
    const auto knownMessage = opened != m_panes.cend() ? opened->messages.value(id).data : QJsonObject{};
    const bool known = latest || !knownMessage.isEmpty();
    const auto knownParent = !knownMessage.isEmpty() ? replyParent(knownMessage)
        : latest ? replyParent(existing->latest) : QString{};
    auto fields = message;
    if (!known || (knownParent.isEmpty() && !replyParent(fields).isEmpty()))
        confirmOutgoing(chatId, fields);
    const bool unreadChanged = observeIncoming(chatId, fields, mayMarkUnread && !known);

    // A REST reply that started before a live edit must keep the newer fields.
    fields.remove("chats");
    fields.remove("chatGuid");
    if (auto pane = m_panes.find(chatId); pane != m_panes.end()) {
        auto &stored = pane->messages[id];
        auto merged = stored.data;
        if (stored.activity <= revision)
            applyFields(merged, fields);
        fillReplyParent(merged, knownParent);
        fillReplyParent(merged, replyParent(fields));
        if (merged != stored.data) {
            stored = {merged, ++m_activity};
            rebuildMessages(chatId);
        }
    }
    auto chat = m_chatData.find(chatId);
    if (chat == m_chatData.end()) {
        auto discovered = details;
        discovered.insert("guid", chatId);
        if (discovered.value("chatIdentifier").toString().isEmpty())
            discovered.insert("chatIdentifier", chatId.section(';', 2));
        m_chatData.insert(chatId, {discovered, fields, ++m_activity, chatLimit, true});
        rebuildChats();
        return;
    }

    const bool sameMessage = chat->latest.value("guid").toString() == id;
    const bool newerMessage = createdAt(fields) >= createdAt(chat->latest);
    if ((!sameMessage && newerMessage) || (sameMessage && chat->activity <= revision)) {
        auto merged = sameMessage ? chat->latest : QJsonObject{};
        applyFields(merged, fields);
        if (sameMessage)
            fillReplyParent(merged, knownParent);
        if (merged != chat->latest) {
            chat->latest = merged;
            chat->activity = ++m_activity;
            rebuildChats();
            return;
        }
    }
    if (unreadChanged)
        rebuildChats();
}

bool Backend::observeIncoming(const QString &chatId, const QJsonObject &message, bool mayMarkUnread) {
    const auto id = message.value("guid").toString();
    const auto mine = message.value("isFromMe");
    if (id.isEmpty() || !mine.isBool() || mine.toBool() || isReaction(message))
        return false;

    // Both reconnect backfill and live events can report the same message.
    const auto key = chatId + QChar::Null + id;
    if (m_seenIncoming.contains(key))
        return false;
    m_seenIncoming.insert(key);
    m_seenIncomingOrder.enqueue(key);
    if (m_seenIncomingOrder.size() > seenIncomingLimit)
        m_seenIncoming.remove(m_seenIncomingOrder.dequeue());

    if (!mayMarkUnread)
        return false;
    if (m_conversationsVisible && m_recentSync.isActive() && m_panes.contains(chatId)) {
        markTelegramRead(chatId);
        return false;
    }

    const auto body = messageText(message).simplified();
    if (body.isEmpty())
        return false;

    bool unreadChanged = !m_unreadChats.contains(chatId);
    m_unreadChats.insert(chatId);
    if (mentionsMe(body) && !m_mentionedChats.contains(chatId)) {
        m_mentionedChats.insert(chatId);
        unreadChanged = true;
    }
    const auto chat = m_chatData.constFind(chatId);
    auto sender = chat == m_chatData.cend() && !isTelegram(chatId)
        ? aliasForAddresses({directAddress(chatId)}) : contactAlias(chatId);
    if (sender.isEmpty())
        sender = handleName(message.value("handle").toObject());
    if (sender.isEmpty())
        sender = chat == m_chatData.cend() ? chatId.section(';', 2) : chatName(*chat);
    emit incomingNotification(chatId, sender.simplified(), body);
    return unreadChanged;
}

void Backend::setShowAvatars(bool show) {
    if (show == m_showAvatars)
        return;
    m_showAvatars = show;
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    settings.setValue("showAvatars", show);
    emit showAvatarsChanged();
}

void Backend::setTextZoom(int zoom) {
    zoom = std::clamp(zoom, minTextZoom, maxTextZoom);
    if (zoom == m_textZoom)
        return;
    m_textZoom = zoom;
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    settings.setValue("textZoom", zoom);
    emit textZoomChanged();
}

void Backend::setMentionNames(const QStringList &names) {
    const auto clean = cleanMentionNames(names);
    if (clean == m_mentionNames)
        return;
    m_mentionNames = clean;
    m_mentionPattern = mentionPattern(m_mentionNames);
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    settings.setValue("mentionNames", m_mentionNames);
    emit mentionNamesChanged();
    rebuildChats();
    rebuildMessages();
}

bool Backend::mentionsMe(const QString &text) const {
    return !m_mentionNames.isEmpty() && !text.isEmpty() && m_mentionPattern.match(text).hasMatch();
}

void Backend::dismissReply(const QString &chatId) {
    const auto chat = m_chatData.constFind(chatId);
    if (chat == m_chatData.cend())
        return;
    const auto key = messageKey(chat->latest);
    if (key.isEmpty() || m_dismissedReplies.value(chatId).toString() == key)
        return;
    m_dismissedReplies.insert(chatId, key);
    // Kept small: past a few hundred, forget chats no longer loaded (a network
    // that has not connected yet keeps its own until then).
    if (m_dismissedReplies.size() > 300) {
        for (auto it = m_dismissedReplies.begin(); it != m_dismissedReplies.end();)
            it = m_chatData.contains(it.key()) ? std::next(it) : m_dismissedReplies.erase(it);
    }
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    settings.setValue("dismissedReplies", m_dismissedReplies);
    rebuildChats();
}

void Backend::markAllRead() {
    if (m_unreadChats.isEmpty())
        return;
    for (const auto &id : std::as_const(m_unreadChats))
        markTelegramRead(id);
    m_unreadChats.clear();
    m_mentionedChats.clear();
    rebuildChats();
}

QVariantList Backend::searchMessages(const QString &term, int limit) const {
    const QString needle = term.simplified();
    if (needle.size() < 2 || limit <= 0)
        return {};
    struct Hit {
        QString chatId;
        QJsonObject message;
    };
    QList<Hit> hits;
    QSet<QString> seen;
    const auto consider = [&](const QString &chatId, const QJsonObject &message) {
        const auto id = message.value("guid").toString();
        if (isReaction(message) || (!id.isEmpty() && seen.contains(id))
            || !messageText(message).contains(needle, Qt::CaseInsensitive))
            return;
        seen.insert(id);
        hits.append({chatId, message});
    };
    for (auto pane = m_panes.cbegin(); pane != m_panes.cend(); ++pane)
        for (const auto &message : pane->messages)
            consider(pane.key(), message.data);
    for (auto chat = m_chatData.cbegin(); chat != m_chatData.cend(); ++chat)
        consider(chat.key(), chat->latest);
    std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) {
        return createdAt(a.message) > createdAt(b.message);
    });
    QVariantList result;
    for (const auto &hit : std::as_const(hits)) {
        if (result.size() >= limit)
            break;
        const auto chat = m_chatData.constFind(hit.chatId);
        const auto date = createdAt(hit.message);
        result.append(QVariantMap{
            {"chatId", hit.chatId},
            {"title", chat == m_chatData.cend() ? hit.chatId : chatName(*chat)},
            {"text", messageText(hit.message).simplified()},
            {"time", date > 0 ? QDateTime::fromMSecsSinceEpoch(date) : QDateTime()},
        });
    }
    return result;
}

void Backend::clearOpenedUnread() {
    if (!m_conversationsVisible || !m_recentSync.isActive())
        return;
    bool changed = false;
    for (const auto &id : m_paneOrder) {
        changed |= m_mentionedChats.remove(id);
        if (m_unreadChats.remove(id)) {
            markTelegramRead(id);
            changed = true;
        }
    }
    if (changed)
        rebuildChats();
}

void Backend::startFeed() {
    if (!blueBubblesConfigured())
        return;
    stopFeed();
    QUrl url = endpoint("/socket.io/");
    url.setScheme(url.scheme() == "https" ? "wss" : "ws");
    QUrlQuery query(url);
    query.addQueryItem("EIO", "4");
    query.addQueryItem("transport", "websocket");
    url.setQuery(query);
    m_feedDeadline.start(requestTimeout);
    m_socket.open(url);
}

void Backend::handleFeedPacket(const QByteArray &packet) {
    if (packet.startsWith('0') && !m_feedOpened) {
        const auto response = QJsonDocument::fromJson(packet.mid(1)).object();
        if (response.value("sid").toString().isEmpty()) {
            retryFeed();
            return;
        }
        const auto interval = response.value("pingInterval").toInteger(25000);
        const auto timeout = response.value("pingTimeout").toInteger(20000);
        m_heartbeatTimeout = static_cast<int>(std::clamp<qint64>(
            std::clamp<qint64>(interval, 0, 180000) + std::clamp<qint64>(timeout, 0, 180000) + 5000,
            5000, 240000));
        m_feedOpened = true;
        m_socket.send("40");
    } else if (!m_feedOpened) {
        return;
    } else if (packet.startsWith('2')) {
        if (m_live)
            m_feedDeadline.start(m_heartbeatTimeout);
        m_socket.send("3" + packet.mid(1));
    } else if (packet.startsWith('1') || packet.startsWith("41") || packet.startsWith("44")) {
        retryFeed();
    } else if (packet.startsWith("40") && !m_live) {
        m_retryDelay = initialRetryDelay;
        m_feedDeadline.start(m_heartbeatTimeout);
        setLive(true);
        // REST fills the gap from before the event connection was opened.
        if (m_chatData.isEmpty() && !m_loadingChats)
            loadChats();
        loadOpenedMessages(false);
        loadRecentMessages();
    } else if (m_live && packet.startsWith("42")) {
        const auto event = QJsonDocument::fromJson(packet.mid(2)).array();
        if (event.size() < 2 || (event.first() != "new-message" && event.first() != "updated-message"))
            return;
        if (receiveRoutedMessage(event.at(1).toObject(), m_activity, event.first() == "new-message", true))
            rebuildMessages();
    }
}

void Backend::stopFeed() {
    m_retry.stop();
    m_feedDeadline.stop();
    m_feedOpened = false;
    m_socket.close();
    setLive(false);
}

void Backend::retryFeed() {
    stopFeed();
    m_retry.start(m_retryDelay);
    m_retryDelay = std::min(m_retryDelay * 2, 30000);
}

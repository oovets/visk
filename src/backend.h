#pragma once

#include "tapbacks.h"
#include "telegramtransport.h"
#include "websockettransport.h"

#include <QHash>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QUrl>
#include <QVariantList>

#include <functional>
#include <memory>

class QNetworkReply;
class QQuickImageProvider;
struct AvatarCache;

class Backend : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList chats READ chats NOTIFY chatsChanged)
    Q_PROPERTY(QVariantList messages READ messages NOTIFY messagesChanged)
    Q_PROPERTY(QVariantList panes READ panes NOTIFY panesChanged)
    Q_PROPERTY(QString chatId READ chatId NOTIFY chatChanged)
    Q_PROPERTY(QString chatTitle READ chatTitle NOTIFY chatChanged)
    Q_PROPERTY(bool canAliasActiveContact READ canAliasActiveContact NOTIFY chatChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(bool sending READ sending NOTIFY sendingChanged)
    Q_PROPERTY(bool configured READ configured NOTIFY configuredChanged)
    Q_PROPERTY(bool blueBubblesConfigured READ blueBubblesConfigured NOTIFY configuredChanged)
    Q_PROPERTY(bool telegramConnected READ telegramConnected NOTIFY telegramChanged)
    Q_PROPERTY(bool telegramConnecting READ telegramConnecting NOTIFY telegramChanged)
    Q_PROPERTY(QString telegramError READ telegramError NOTIFY telegramChanged)
    Q_PROPERTY(bool live READ live NOTIFY liveChanged)
    // Whether conversations show avatars; kept between runs.
    Q_PROPERTY(bool showAvatars READ showAvatars WRITE setShowAvatars NOTIFY showAvatarsChanged)
    Q_PROPERTY(int textZoom READ textZoom WRITE setTextZoom NOTIFY textZoomChanged)
    // Your names or nicknames; a message naming one, with or without @, is a mention. Kept between runs.
    Q_PROPERTY(QStringList mentionNames READ mentionNames WRITE setMentionNames NOTIFY mentionNamesChanged)

public:
    explicit Backend(QObject *parent = nullptr, const QString &telegramProgram = {});
    ~Backend() override;

    QVariantList chats() const { return m_chats; }
    QVariantList messages() const;
    QVariantList panes() const;
    QStringList paneIds() const { return m_paneOrder; }
    QString chatId() const { return m_chatId; }
    QString chatTitle() const;
    bool canAliasActiveContact() const;
    QString error() const;
    bool loading() const;
    bool sending() const { return !m_outgoing.isEmpty(); }
    bool configured() const { return blueBubblesConfigured() || m_telegramAuthorized; }
    bool blueBubblesConfigured() const { return !m_server.isEmpty(); }
    bool telegramConnected() const { return m_telegramConnected; }
    bool telegramConnecting() const { return m_telegramConnecting; }
    QString telegramError() const;
    bool live() const;
    bool showAvatars() const { return m_showAvatars; }
    void setShowAvatars(bool show);
    // Steps added to the theme's text size with Ctrl/Cmd + and -, kept between runs.
    int textZoom() const { return m_textZoom; }
    void setTextZoom(int zoom);
    static constexpr int minTextZoom = -4;
    static constexpr int maxTextZoom = 12;
    QStringList mentionNames() const { return m_mentionNames; }
    void setMentionNames(const QStringList &names);
    bool mentionsMe(const QString &text) const;

    void setWindowActive(bool active);
    void restoreTelegram();
    bool hasImageAttachment(const QString &id) const;
    QVariantMap attachmentInfo(const QString &id) const;
    // Downloads a video or audio attachment into a new file at path.
    std::function<void()> downloadAttachment(const QString &id, const QString &path, qint64 sizeLimit,
                                             std::function<void(bool)> finished,
                                             std::function<void(qint64, qint64)> progress = {});
    bool fetchImage(const QString &id, std::function<void(QByteArray)> finished);
    std::function<void()> fetchFullImage(const QString &id, std::function<void(QByteArray)> finished);
    Q_INVOKABLE bool openConnection(const QString &url, const QString &password);
    Q_INVOKABLE void connectTelegram();
    Q_INVOKABLE void copyTelegramLoginCommand() const;
    Q_INVOKABLE void disconnectTelegram();
    Q_INVOKABLE void openChat(const QString &id);
    Q_INVOKABLE QString contactAlias(const QString &chatId) const;
    Q_INVOKABLE bool setContactAlias(const QString &chatId, const QString &alias);
    Q_INVOKABLE bool openSplit(const QString &id);
    Q_INVOKABLE void closeSplit();
    Q_INVOKABLE void swapPanes();
    // How much of split view the first pane takes, kept per layout ("stacked" or "sideBySide").
    Q_INVOKABLE double splitRatio(const QString &layout) const;
    Q_INVOKABLE void setSplitRatio(const QString &layout, double ratio);
    Q_INVOKABLE void setConversationsVisible(bool visible);
    Q_INVOKABLE void closeChat();
    Q_INVOKABLE void refresh();
    Q_INVOKABLE bool send(const QString &text, const QString &replyTo = {});
    Q_INVOKABLE bool openLink(const QString &url) const;
    Q_INVOKABLE void copyText(const QString &text) const;
    Q_INVOKABLE void retranslate();
    Q_INVOKABLE void markAllRead();
    // Takes a chat out of "Needs a reply" until a newer message arrives; kept between runs.
    Q_INVOKABLE void dismissReply(const QString &chatId);
    // Messages Visk holds (open chats and each chat's latest) that contain term, newest first.
    Q_INVOKABLE QVariantList searchMessages(const QString &term, int limit = 12) const;
    // Serves contact photos as image://avatars/<id>; the engine owns what it returns.
    QQuickImageProvider *createAvatarProvider() const;

signals:
    void chatsChanged();
    void messagesChanged();
    void panesChanged();
    void chatChanged();
    void errorChanged();
    void loadingChanged();
    void sendingChanged();
    void configuredChanged();
    void telegramChanged();
    void liveChanged();
    void showAvatarsChanged();
    void textZoomChanged();
    void mentionNamesChanged();
    void sendFailed(const QString &chatId, const QString &text, const QVariantMap &reply);
    void incomingNotification(const QString &chatId, const QString &title, const QString &body);

private:
    enum class Error { None, InvalidAddress, Chats, Password, Messages, Send };
    struct Chat {
        QJsonObject details;
        QJsonObject latest;
        quint64 activity = 0;
        qsizetype order = 0;
        bool observedOnly = false;
    };
    struct Message {
        QJsonObject data;
        quint64 activity = 0;
    };
    struct Pane {
        QHash<QString, Message> messages;
        QHash<QString, QJsonObject> replyParents;
        Tapbacks tapbacks;
        QString title;
        bool canAliasContact = false;
        QVariantList rendered;
        quint64 generation = 0;
        quint64 messageRevision = 0;
        Error historyError = Error::None;
        bool loading = false;
        bool reload = false;
    };
    struct Outgoing {
        QString chatId;
        QString tempId;
        QString text;
        qint64 createdAt;
        QVariantMap reply;
        QString threadOriginator;
        qint64 startedAt = 0;
        bool confirmed = false;

        QString replyTo() const { return reply.value("id").toString(); }
        bool matches(const QString &chat, const QJsonObject &message) const;
    };

    using ReplyHandler = std::function<void(QNetworkReply *)>;
    QNetworkReply *request(const QUrl &url, const QByteArray &method, const QByteArray &body,
                           const QByteArray &contentType, int timeout, ReplyHandler handler, qint64 sizeLimit = 0);
    QNetworkReply *fetchAttachmentImage(const QString &id, int width, qint64 sizeLimit,
                                        std::function<void(QByteArray)> finished);
    QJsonObject findAttachment(const QString &id, const std::function<bool(const QJsonObject &)> &accept) const;
    QUrl endpoint(const QString &path) const;
    void setError(Error error);
    void setLive(bool live);
    void loadChats();
    void mergeChats(const QJsonArray &rows, bool telegram, quint64 revision);
    void loadContacts();
    void loadContactAvatars();
    void loadTelegramPhotos();
    QString storeAvatar(const QByteArray &bytes);
    void resetAvatars();
    QString chatAvatar(const Chat &chat) const;
    void addPane(const QString &id, qsizetype slot);
    void activatePane(const QString &id);
    void loadOpenedMessages(bool reportErrors);
    void loadMessages(const QString &chatId, bool reportErrors);
    void finishHistory(const QString &chatId, quint64 generation, quint64 revision,
                       bool reportErrors, const QJsonArray &rows, Error failure);
    void loadReplyParent(const QString &chatId, Pane &pane, const QString &id);
    void storeReplyParent(const QString &chatId, quint64 generation, const QString &id, const QJsonObject &original);
    void loadRecentMessages();
    void refreshOpenView();
    void sendNext();
    void finishSend(const QString &tempId, QJsonObject message, Error failure, bool uncertain = false);
    void confirmOutgoing(const QString &chat, QJsonObject &message);
    void rebuildChats();
    void rebuildMessages(const QString &chatId = {});
    bool renderPane(const QString &chatId, Pane &pane);
    bool receiveRoutedMessage(const QJsonObject &message, quint64 revision, bool mayMarkUnread,
                              bool live = false, bool telegram = false);
    void receiveMessage(const QJsonObject &message, const QString &chatId, quint64 revision,
                        const QJsonObject &details = {}, bool mayMarkUnread = false);
    bool observeIncoming(const QString &chatId, const QJsonObject &message, bool mayMarkUnread);
    void clearOpenedUnread();
    QString resolveEventChat(const QString &id) const;
    QString chatName(const Chat &chat) const;
    QString handleName(const QJsonObject &handle) const;
    QString contactName(const QString &address) const;
    QString contactAliasKey(const Chat &chat) const;
    QString aliasForAddresses(const QStringList &addresses) const;
    QString messageText(const QJsonObject &message) const;
    QVariantMap messageQuote(const QJsonObject &message) const;
    QVariantMap replyQuote(const QString &chatId, Pane &pane, const QString &id);
    void removeNetworkChats(bool telegram);
    void handleTelegramReady(bool available, const QString &error);
    void handleTelegramEvent(const QString &event, const QJsonObject &data);
    void loadTelegramChats();
    void markTelegramRead(const QString &id);
    std::function<void()> fetchTelegramImage(const QString &id, qint64 sizeLimit, std::function<void(QByteArray)> finished);
    std::function<void()> saveTelegramAttachment(const QString &id, const QString &path, qint64 sizeLimit,
                                                 std::function<void(bool)> finished,
                                                 std::function<void(qint64, qint64)> progress);

    void startFeed();
    void handleFeedPacket(const QByteArray &packet);
    void stopFeed();
    void retryFeed();

    QNetworkAccessManager m_network;
    WebSocketTransport m_socket;
    TelegramTransport m_telegram;
    QSet<QNetworkReply *> m_requests;
    QUrl m_server;
    QString m_password;
    QTimer m_retry;
    QTimer m_feedDeadline;
    QTimer m_recentSync;
    int m_retryDelay = 2000;
    int m_heartbeatTimeout = 50000;
    quint64 m_connection = 0;
    quint64 m_telegramGeneration = 0;
    quint64 m_paneGeneration = 0;
    quint64 m_renderRevision = 0;
    quint64 m_activity = 0;
    qint64 m_lastRecentSync = 0;
    qint64 m_unreadSince = 0;
    qint64 m_telegramUnreadSince = 0;
    QHash<QString, Chat> m_chatData;
    QHash<QString, Pane> m_panes;
    QStringList m_paneOrder;
    QQueue<Outgoing> m_outgoing;
    QList<Outgoing> m_acceptedOutgoing;
    QHash<QString, std::function<void(qint64, qint64)>> m_telegramSaveProgress;
    QHash<QString, QString> m_contacts;
    const std::shared_ptr<AvatarCache> m_avatarCache;
    QHash<QString, QString> m_avatars; // address key -> image id
    QVariantMap m_dismissedReplies;    // chat id -> the message it was dismissed at
    QSet<QString> m_avatarRequested;   // address keys already asked for
    QHash<QString, QString> m_telegramPhotos; // "<chat id>@<photo id>" -> image id
    QSet<QString> m_telegramPhotoAsked;       // the same keys, asked for once
    bool m_loadingTelegramPhoto = false;
    quint64 m_avatarGeneration = 0;
    bool m_loadingAvatars = false;
    QVariantMap m_contactAliases;
    QVariantMap m_telegramAliases;
    QHash<QString, Error> m_sendErrors;
    QSet<QString> m_unreadChats;
    QSet<QString> m_seenIncoming;
    QQueue<QString> m_seenIncomingOrder;
    QVariantList m_chats;
    QString m_chatId;
    QString m_telegramError;
    Error m_error = Error::None;
    bool m_loadingChats = false;
    bool m_reloadChats = false;
    bool m_loadingContacts = false;
    bool m_contactsLoaded = false;
    bool m_loadingRecent = false;
    bool m_conversationsVisible = true;
    bool m_feedOpened = false;
    bool m_live = false;
    bool m_showAvatars = true;
    int m_textZoom = 0;
    QStringList m_mentionNames;
    QRegularExpression m_mentionPattern;
    QSet<QString> m_mentionedChats; // unread chats with a message that mentions you
    bool m_telegramAuthorized = false;
    bool m_telegramConnected = false;
    bool m_telegramConnecting = false;
    bool m_loadingTelegramChats = false;
};

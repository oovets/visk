#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QJsonDocument>
#include <QJsonObject>
#include <QImage>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickImageProvider>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QUrlQuery>
#include <QVideoSink>
#include <QtTest>

#include <utility>

#include "attachmentimages.h"
#include "attachmentmedia.h"
#include "backend.h"
#include "bluebubbles_fixture.h"
#include "composeredits.h"
#include "connectionsettings.h"
#include "messagelinks.h"
#include "smarttext.h"
#include "telegram_fixture.h"
#include "theme.h"
#include "translator.h"

namespace {

class RecordingUrlHandler : public QObject {
    Q_OBJECT

public:
    QUrl opened;

public slots:
    void record(const QUrl &url) { opened = url; }
};

QByteArray samplePng(int width = 64, int height = 40) {
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(QColor("#795dd7"));
    QByteArray bytes;
    QBuffer buffer(&bytes);
    if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
        return {};
    return bytes;
}

// A one-second clip with a picture and a sound, made by the ffmpeg Visk uses.
QByteArray sampleVideo() {
    QTemporaryDir dir;
    const QString path = dir.filePath("clip.mp4");
    QProcess ffmpeg;
    ffmpeg.start("ffmpeg", {"-nostdin", "-v", "error", "-f", "lavfi", "-i", "testsrc=size=320x240:rate=10",
                            "-f", "lavfi", "-i", "sine=frequency=440", "-t", "1", "-c:v", "mpeg4",
                            "-c:a", "aac", "-shortest", "-f", "mp4", path});
    if (!ffmpeg.waitForFinished(30000) || ffmpeg.exitCode() != 0)
        return {};
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QJsonObject tapback(const QString &id, QJsonValue type, const QString &actor, qint64 time) {
    auto message = BlueBubblesFixture::message(id, "Reaction text", time);
    message.insert("chatGuid", BlueBubblesFixture::chatId);
    message.insert("associatedMessageGuid", "p:0/initial");
    message.insert("associatedMessageType", type);
    message.insert("handle", QJsonObject{{"address", actor}});
    return message;
}

QJsonObject replyMessage(const QString &id, const QString &text, const QString &original, qint64 time) {
    auto message = BlueBubblesFixture::message(id, text, time);
    message.insert("chatGuid", BlueBubblesFixture::chatId);
    message.insert("threadOriginatorGuid", original);
    message.insert("threadOriginatorPart", "0:0:5");
    return message;
}

bool write(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

QVariantMap chatRow(const Backend &backend, const QString &id) {
    for (const auto &value : backend.chats()) {
        const auto row = value.toMap();
        if (row.value("id").toString() == id)
            return row;
    }
    return {};
}

QVariantMap messageRow(const Backend &backend, const QString &id) {
    for (const auto &value : backend.messages()) {
        const auto row = value.toMap();
        if (row.value("id").toString() == id)
            return row;
    }
    return {};
}

int lines(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
}

// The window's item with this objectName. What a Repeater, ListView or Loader
// makes isn't a QObject child of the window, so findChild never finds it; walk
// the items instead. Popups aren't items: find those with findChild.
QQuickItem *item(QQuickItem *from, const QString &name, bool onlyVisible = false) {
    for (auto *child : from->childItems()) {
        if (child->objectName() == name && (!onlyVisible || child->isVisible()))
            return child;
        if (auto *found = item(child, name, onlyVisible))
            return found;
    }
    return nullptr;
}

// A hyprctl that answers with response.json beside it and counts its calls.
QString fakeHyprctl(const QString &directory) {
    const QString command = directory + "/hyprctl";
    write(command, "#!/bin/bash\necho >> '" + directory.toUtf8() + "/calls'\ncat '" + directory.toUtf8()
                       + "/response.json'\n");
    QFile::setPermissions(command, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return command;
}

QJsonObject readCatalog(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject();
}

// The placeholders in a text, sorted: %1 to %99, and the count (%n, %Ln).
QStringList placeholders(const QString &text) {
    static const QRegularExpression placeholder("%L?(?:[1-9][0-9]?|n)");
    QStringList found;
    for (auto it = placeholder.globalMatch(text); it.hasNext();)
        found << it.next().captured();
    found.sort();
    return found;
}

// Every text the sources hand to qsTr() or tr(), and whether a call passes it
// a count. It walks the code a token at a time, so a string never hides a
// comment or the other way round, C++'s adjacent literals join, and QML's
// single quotes count. A text that isn't a literal can't be in a catalog.
QMap<QString, bool> translatables(const QString &folder, QStringList *problems) {
    QMap<QString, bool> found;
    for (const QFileInfo &info : QDir(folder).entryInfoList({"*.qml", "*.js", "*.cpp", "*.h"}, QDir::Files)) {
        QFile file(info.filePath());
        if (!file.open(QIODevice::ReadOnly))
            continue;
        const QString code = QString::fromUtf8(file.readAll());
        qsizetype i = 0;
        auto literal = [&](QString *text) {
            const QChar quote = code[i++];
            for (; i < code.size() && code[i] != quote; ++i) {
                if (code[i] == '\\' && i + 1 < code.size()) {
                    const QChar escaped = code[++i];
                    const int digits = escaped == 'u' ? 4 : escaped == 'x' ? 2 : 0;
                    bool hex = false;
                    const ushort unit = code.mid(i + 1, digits).toUShort(&hex, 16);
                    if (digits && hex) {
                        *text += QChar(unit);
                        i += digits;
                    } else {
                        *text += escaped == 'n' ? QChar('\n') : escaped == 't' ? QChar('\t') : escaped;
                    }
                } else {
                    *text += code[i];
                }
            }
            ++i;
        };
        auto skipSpace = [&] {
            while (i < code.size() && code[i].isSpace())
                ++i;
        };
        while (i < code.size()) {
            const QChar c = code[i];
            if (code.mid(i, 2) == "//") {
                i = code.indexOf('\n', i);
                if (i < 0)
                    break;
            } else if (code.mid(i, 2) == "/*") {
                i = code.indexOf("*/", i + 2);
                if (i < 0)
                    break;
                i += 2;
            } else if (c == '"' || c == '\'') {
                QString skipped;
                literal(&skipped);
            } else if (c.isLetter() || c == '_') {
                const qsizetype start = i;
                while (i < code.size() && (code[i].isLetterOrNumber() || code[i] == '_'))
                    ++i;
                const QString word = code.mid(start, i - start);
                skipSpace();
                if ((word != "qsTr" && word != "tr") || i >= code.size() || code[i] != '(')
                    continue;
                ++i;
                skipSpace();
                if (i >= code.size() || (code[i] != '"' && code[i] != '\'')) {
                    *problems << info.fileName() + ": not a literal: " + code.mid(start, 40);
                    continue;
                }
                QString text;
                do {
                    literal(&text);
                    skipSpace();
                } while (i < code.size() && code[i] == '"');
                // The arguments after the text, to the call's closing parenthesis.
                int depth = 0, commas = 0;
                while (i < code.size()) {
                    const QChar d = code[i];
                    if (d == '"' || d == '\'') {
                        QString skipped;
                        literal(&skipped);
                        continue;
                    }
                    if (d == '(' || d == '[' || d == '{')
                        ++depth;
                    else if ((d == ')' || d == ']' || d == '}') && depth-- == 0)
                        break;
                    else if (d == ',' && depth == 0)
                        ++commas;
                    ++i;
                }
                found[text] = found.value(text) || commas >= 2;
            } else {
                ++i;
            }
        }
    }
    return found;
}

} // namespace

class ViskTests : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QQuickStyle::setStyle("Material");
        QVERIFY(m_settingsDirectory.isValid());
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_settingsDirectory.path());
        // Downloaded attachments go under the cache folder, never the user's.
        QVERIFY(m_cacheDirectory.isValid());
#ifdef Q_OS_MACOS
        qputenv("CFFIXED_USER_HOME", m_cacheDirectory.path().toUtf8());
#else
        qputenv("XDG_CACHE_HOME", m_cacheDirectory.path().toUtf8());
#endif
    }

    void backendPersistsContactAliasesAndUpdatesChatLabels() {
        BlueBubblesFixture server;
        const QString phone = "+46701234567";
        const QString direct = "iMessage;-;" + phone;
        const QString sms = "SMS;-;0046701234567";
        const QString group = "iMessage;+;test-group";
        const QJsonObject handle{{"address", phone}};
        auto groupChat = BlueBubblesFixture::conversation(group, {});
        groupChat.insert("participants", QJsonArray{handle, QJsonObject{{"address", "other@example.invalid"},
                                                                       {"firstName", "Taylor"}}});
        auto received = BlueBubblesFixture::message("group-message", "Hello from the group");
        received.insert("handle", handle);
        server.chats = {BlueBubblesFixture::conversation(direct, phone),
                        BlueBubblesFixture::conversation(sms, phone), groupChat};
        server.history.insert(group, QJsonArray{received});
        server.contacts = {QJsonObject{{"displayName", "Contact name"}, {"phoneNumbers", QJsonArray{handle}}}};
        QVERIFY(server.listen(QHostAddress::LocalHost));

        {
            Backend backend;
            QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
            QTRY_COMPARE(chatRow(backend, direct).value("title").toString(), QString("Contact name"));
            backend.openChat(group);
            QVERIFY(!backend.canAliasActiveContact());
            QVERIFY(!backend.setContactAlias(group, "A group alias"));
            QVERIFY(backend.openSplit(direct));
            QVERIFY(backend.canAliasActiveContact());
            QVERIFY(backend.setContactAlias(direct, "  Kim  "));
            QCOMPARE(backend.chatTitle(), QString("Kim"));
            QCOMPARE(backend.contactAlias(sms), QString("Kim"));
            QCOMPARE(chatRow(backend, sms).value("title").toString(), QString("Kim"));
            QCOMPARE(backend.panes().first().toMap().value("title").toString(), QString("Kim, Taylor"));
            backend.openChat(group);
            QTRY_COMPARE(messageRow(backend, "group-message").value("sender").toString(), QString("Kim"));

            QSignalSpy notifications(&backend, &Backend::incomingNotification);
            QTRY_VERIFY(server.canPublish());
            auto newMessage = BlueBubblesFixture::message("alias-notification", "Hello",
                                                          QDateTime::currentMSecsSinceEpoch() + 1000);
            newMessage.insert("chatGuid", direct);
            newMessage.insert("handle", handle);
            server.publish(newMessage);
            QTRY_COMPARE(notifications.size(), 1);
            QCOMPARE(notifications.first().at(1).toString(), QString("Kim"));
        }

        BlueBubblesFixture otherServer;
        otherServer.chats = server.chats;
        QVERIFY(otherServer.listen(QHostAddress::LocalHost));
        Backend reopened;
        QVERIFY(reopened.openConnection(otherServer.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(chatRow(reopened, direct).value("title").toString(), phone);
        QVERIFY(reopened.contactAlias(direct).isEmpty());

        QVERIFY(reopened.openConnection(server.url() + '/', BlueBubblesFixture::password));
        QTRY_COMPARE(chatRow(reopened, direct).value("title").toString(), QString("Kim"));
        QVERIFY(reopened.setContactAlias(sms, {}));
        QVERIFY(reopened.contactAlias(direct).isEmpty());
        QTRY_COMPARE(chatRow(reopened, direct).value("title").toString(), QString("Contact name"));

        Backend withoutAlias;
        QVERIFY(withoutAlias.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(chatRow(withoutAlias, direct).value("title").toString(), QString("Contact name"));
        QVERIFY(withoutAlias.contactAlias(direct).isEmpty());
    }

    void backendLoadsAndReceivesMessages() {
        BlueBubblesFixture server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(backend.chats().size(), 1);
        QCOMPARE(backend.chats().first().toMap().value("title").toString(), QString("Test conversation"));
        QVERIFY(backend.chatId().isEmpty());
        backend.openChat(BlueBubblesFixture::chatId);
        QTRY_COMPARE(backend.messages().size(), 1);
        QCOMPARE(backend.messages().first().toMap().value("text").toString(), QString("Hello"));

        QTRY_VERIFY(backend.live() && server.canPublish());
        QCOMPARE(server.socketRequests, 1);
        const auto upgradeUrl = QUrl::fromEncoded(server.webSocketTarget);
        const QUrlQuery query(upgradeUrl);
        QCOMPARE(upgradeUrl.path(), QString("/socket.io/"));
        QCOMPARE(query.queryItemValue("transport"), QString("websocket"));
        QCOMPARE(query.queryItemValue("EIO"), QString("4"));
        QCOMPARE(query.queryItemValue("guid", QUrl::FullyDecoded), QString(BlueBubblesFixture::password));
        QVERIFY(server.webSocketTarget.contains("guid=test%2Bpass%26word%25"));
        server.publish("event", "Just in");
        QTRY_COMPARE(backend.messages().size(), 2);
        QTRY_VERIFY(server.pongs == 1 && server.canPublish());
        server.publish("event", "Still here");
        QTRY_COMPARE(backend.messages().last().toMap().value("text").toString(), QString("Still here"));
        QCOMPARE(backend.messages().size(), 2);
        QTRY_COMPARE(server.pongs, 2);
    }

    void backendDescribesChatsForTheListAndSearch() {
        BlueBubblesFixture server;
        const QString group = "iMessage;+;chat-weekend";
        auto question = BlueBubblesFixture::message("question", "Trail at 7?", 1700000020000LL);
        question.insert("handle", QJsonObject{{"displayName", "Nora Lind"}});
        server.chats.append(BlueBubblesFixture::conversation(group, "Weekend crew", question));
        auto mine = BlueBubblesFixture::message("mine", "Juniper at 10", 1700000010000LL);
        mine.insert("isFromMe", true);
        mine.insert("dateRead", 1700000011000LL);
        server.history[BlueBubblesFixture::chatId] = {
            BlueBubblesFixture::message("initial", "Hello", 1700000008000LL), mine,
        };
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(backend.chats().size(), 2);
        const auto row = chatRow(backend, group);
        QCOMPARE(row.value("network").toString(), QString("imessage"));
        QVERIFY(row.value("group").toBool());
        QCOMPARE(row.value("sender").toString(), QString("Nora"));
        QVERIFY(row.value("awaitingReply").toBool());
        QCOMPARE(row.value("time").toDateTime().toMSecsSinceEpoch(), 1700000020000LL);
        QVERIFY(!chatRow(backend, BlueBubblesFixture::chatId).value("awaitingReply").toBool());

        backend.openChat(BlueBubblesFixture::chatId);
        QTRY_COMPARE(backend.messages().size(), 2);
        QCOMPARE(messageRow(backend, "mine").value("readAt").toDateTime().toMSecsSinceEpoch(), 1700000011000LL);
        QVERIFY(!messageRow(backend, "initial").contains("readAt"));

        const auto hits = backend.searchMessages("juniper");
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits.first().toMap().value("chatId").toString(), QString(BlueBubblesFixture::chatId));
        QCOMPARE(hits.first().toMap().value("text").toString(), QString("Juniper at 10"));
        QCOMPARE(backend.searchMessages("trail").first().toMap().value("title").toString(), QString("Weekend crew"));
        QVERIFY(backend.searchMessages("j").isEmpty());
        QVERIFY(backend.searchMessages("nowhere").isEmpty());
    }

    void backendShowsContactPhotosForOneToOneChats() {
        BlueBubblesFixture server;
        const QString phoneChat = "iMessage;-;+46701234567";
        const QString group = "iMessage;+;chat-photos";
        const QString broken = "iMessage;-;broken@example.invalid";
        server.chats.append(BlueBubblesFixture::conversation(phoneChat, "Phone"));
        server.chats.append(BlueBubblesFixture::conversation(group, "Group"));
        server.chats.append(BlueBubblesFixture::conversation(broken, "Broken"));
        const auto photo = QString::fromLatin1(samplePng(90, 60).toBase64());
        server.contacts = {
            QJsonObject{{"displayName", "Test Person"}, {"avatar", photo},
                        {"emails", QJsonArray{QJsonObject{{"address", "test@example.invalid"}}}}},
            // Saved without the country code, as people often are.
            QJsonObject{{"displayName", "Phone Person"}, {"avatar", photo},
                        {"phoneNumbers", QJsonArray{QJsonObject{{"address", "070-123 45 67"}}}}},
            QJsonObject{{"displayName", "Broken Person"}, {"avatar", "not base64!"},
                        {"emails", QJsonArray{QJsonObject{{"address", "broken@example.invalid"}}}}},
        };
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        const auto avatar = [&](const QString &id) { return chatRow(backend, id).value("avatar").toString(); };
        QTRY_VERIFY(avatar(BlueBubblesFixture::chatId).startsWith("image://avatars/"));
        QTRY_VERIFY(!avatar(phoneChat).isEmpty());
        QCOMPARE(avatar(phoneChat), avatar(BlueBubblesFixture::chatId)); // the same picture, stored once
        QVERIFY(avatar(group).isEmpty());
        QVERIFY(avatar(broken).isEmpty());

        // Names come without photos; photos are asked for by address, as thumbnails.
        QVERIFY(server.contactQueries.size() >= 2);
        QVERIFY(!server.contactQueries.first().contains("extraProperties"));
        const auto photoQuery = server.contactQueries.at(1);
        QCOMPARE(photoQuery.value("extraProperties").toArray(), QJsonArray{"contactThumbnailImage"});
        const auto asked = photoQuery.value("addresses").toArray();
        QVERIFY(asked.contains("test@example.invalid"));
        QVERIFY(asked.contains("+46701234567"));
        QVERIFY(!asked.contains(group));

        std::unique_ptr<QQuickImageProvider> provider(backend.createAvatarProvider());
        QSize size;
        const QImage image = provider->requestImage(avatar(phoneChat).section('/', -1), &size, {});
        QCOMPARE(size, QSize(128, 128));
        QCOMPARE(qAlpha(image.pixel(0, 0)), 0);
        QCOMPARE(QColor(image.pixel(64, 64)), QColor("#795dd7"));

        const auto queries = server.contactQueries.size();
        QTest::qWait(200);
        QCOMPARE(server.contactQueries.size(), queries); // each address once until a refresh
        backend.refresh();
        QTRY_VERIFY(server.contactQueries.size() >= queries + 2);
    }

    void backendLetsAQuestionGoUnanswered() {
        BlueBubblesFixture server;
        const QString chat = "iMessage;-;question@example.invalid";
        server.chats.append(BlueBubblesFixture::conversation(
            chat, "Question", BlueBubblesFixture::message("q1", "Coffee later?", 1700000020000LL)));
        QVERIFY(server.listen(QHostAddress::LocalHost));

        {
            Backend backend;
            QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
            const auto waiting = [&] { return chatRow(backend, chat).value("awaitingReply").toBool(); };
            QTRY_VERIFY(waiting());
            backend.dismissReply(chat);
            QVERIFY(!waiting());
            backend.dismissReply("iMessage;-;nobody@example.invalid"); // unknown chats are ignored
        }

        // Kept between runs, for that message only.
        Backend again;
        again.setWindowActive(true);
        QVERIFY(again.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(again.live() && !chatRow(again, chat).isEmpty() && server.canPublish());
        QVERIFY(!chatRow(again, chat).value("awaitingReply").toBool());
        auto newer = BlueBubblesFixture::message("q2", "Or tomorrow?", QDateTime::currentMSecsSinceEpoch());
        newer.insert("chatGuid", chat);
        server.publish(newer);
        QTRY_VERIFY(chatRow(again, chat).value("awaitingReply").toBool());
    }

    void backendMarksChatsThatMentionYou() {
        BlueBubblesFixture server;
        const QString other = "iMessage;-;mention@example.invalid";
        server.chats.append(BlueBubblesFixture::conversation(other, "Other"));
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.mentionNames().isEmpty());
        QVERIFY(!backend.mentionsMe("hi @stevoo")); // no names, no mentions
        backend.setMentionNames({"@Stevoo", " x ", "stevoo", "@Stefan Larsson"});
        QCOMPARE(backend.mentionNames(), QStringList({"stevoo", "stefan", "larsson"}));
        QVERIFY(backend.mentionsMe("hi @stevoo, look"));
        QVERIFY(backend.mentionsMe("Stevoo: lunch?"));
        QVERIFY(backend.mentionsMe("@STEVOO"));
        QVERIFY(!backend.mentionsMe("stevoorama"));
        QVERIFY(!backend.mentionsMe("mail stevoo@example.invalid"));
        QVERIFY(!backend.mentionsMe("@stevoo_bot"));
        backend.setMentionNames({"stevoo"});
        QCOMPARE(Backend().mentionNames(), QStringList{"stevoo"}); // kept between runs

        backend.setWindowActive(true);
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && backend.chats().size() == 2 && server.canPublish());
        const auto mentioned = [&] { return chatRow(backend, other).value("mentioned").toBool(); };
        auto plain = BlueBubblesFixture::message("plain", "Nothing for you", QDateTime::currentMSecsSinceEpoch());
        plain.insert("chatGuid", other);
        server.publish(plain);
        QTRY_VERIFY(chatRow(backend, other).value("unread").toBool());
        QVERIFY(!mentioned());
        auto named = BlueBubblesFixture::message("named", "@stevoo are you in?", QDateTime::currentMSecsSinceEpoch());
        named.insert("chatGuid", other);
        server.publish(named);
        QTRY_VERIFY(mentioned());

        backend.openChat(other);
        QTRY_VERIFY(!mentioned()); // reading the chat clears it
        QTRY_VERIFY(messageRow(backend, "named").value("mentionsMe").toBool());
        QVERIFY(!messageRow(backend, "plain").value("mentionsMe").toBool());
        backend.setMentionNames({});
        QTRY_VERIFY(!messageRow(backend, "named").value("mentionsMe").toBool());
    }

    void backendRemembersWhetherToShowAvatars() {
        Backend first;
        QVERIFY(first.showAvatars());
        QSignalSpy changed(&first, &Backend::showAvatarsChanged);
        first.setShowAvatars(false);
        first.setShowAvatars(false);
        QCOMPARE(changed.size(), 1);
        QVERIFY(!Backend().showAvatars());
        first.setShowAvatars(true);
        QVERIFY(Backend().showAvatars());
    }

    void backendRemembersTextZoomWithinBounds() {
        Backend first;
        QCOMPARE(first.textZoom(), 0);
        QSignalSpy changed(&first, &Backend::textZoomChanged);
        first.setTextZoom(3);
        first.setTextZoom(3);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(Backend().textZoom(), 3);
        first.setTextZoom(100);
        QCOMPARE(first.textZoom(), Backend::maxTextZoom);
        first.setTextZoom(-100);
        QCOMPARE(Backend().textZoom(), Backend::minTextZoom);
        first.setTextZoom(0);
        QCOMPARE(Backend().textZoom(), 0);
    }

    void backendMarksEveryChatRead() {
        BlueBubblesFixture server;
        const QString other = "iMessage;-;unread@example.invalid";
        server.chats.append(BlueBubblesFixture::conversation(other, "Other"));
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        backend.setWindowActive(true);
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && backend.chats().size() == 2);
        auto entry = BlueBubblesFixture::message("unread", "New message", QDateTime::currentMSecsSinceEpoch());
        entry.insert("chatGuid", other);
        server.publish(entry);
        QTRY_VERIFY(chatRow(backend, other).value("unread").toBool());
        backend.markAllRead();
        QVERIFY(!chatRow(backend, other).value("unread").toBool());
    }

    void backendMergesTelegramAndBlueBubbles() {
        BlueBubblesFixture server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        const auto video = sampleVideo();
        QVERIFY2(!video.isEmpty(), "ffmpeg could not make the sample clip");
        QTemporaryDir videoDirectory;
        QFile videoFile(videoDirectory.filePath("clip.mp4"));
        QVERIFY(videoFile.open(QIODevice::WriteOnly) && videoFile.write(video) == video.size());
        videoFile.close();
        qputenv(TelegramFixture::videoVariable, videoFile.fileName().toUtf8());
        const auto unsetVideo = qScopeGuard([] { qunsetenv(TelegramFixture::videoVariable); });

        Backend backend(nullptr, QCoreApplication::applicationFilePath());
        AttachmentMedia attachmentMedia(backend);
        QVERIFY(!backend.configured());
        backend.connectTelegram();
        QTRY_VERIFY(backend.telegramConnected());
        QTRY_COMPARE(backend.chats().size(), 1);
        QVERIFY(backend.configured());
        QVERIFY(!backend.blueBubblesConfigured());
        const QString telegram = TelegramFixture::chatId;
        const QString imessage = BlueBubblesFixture::chatId;
        QCOMPARE(chatRow(backend, telegram).value("title").toString(), QString("Astrid"));
        QVERIFY(chatRow(backend, telegram).value("service").toString().isEmpty());
        // The helper names the chat's profile photo; Visk asks for it once and shows it.
        QTRY_VERIFY(chatRow(backend, telegram).value("avatar").toString().startsWith("image://avatars/"));
        {
            std::unique_ptr<QQuickImageProvider> avatars(backend.createAvatarProvider());
            QSize size;
            avatars->requestImage(chatRow(backend, telegram).value("avatar").toString().section('/', -1), &size, {});
            QCOMPARE(size, QSize(128, 128));
        }

        backend.openChat(telegram);
        QTRY_COMPARE(backend.messages().size(), 2);
        const auto history = messageRow(backend, TelegramFixture::previewId);
        QCOMPARE(history.value("text").toString(), QString("Telegram history"));
        QCOMPARE(history.value("reply").toMap().value("text").toString(), QString("Selected quote"));
        const auto reactions = history.value("reactions").toList();
        QCOMPARE(reactions.size(), 1);
        QCOMPARE(reactions.first().toMap().value("emoji").toString(), QString("👍"));
        QCOMPARE(reactions.first().toMap().value("count").toInt(), 2);
        QByteArray photo;
        QVERIFY(backend.fetchImage(TelegramFixture::attachmentId, [&](QByteArray bytes) { photo = std::move(bytes); }));
        QTRY_COMPARE(photo, TelegramFixture::photo());

        // Telegram videos play from a file the helper streams to, not through memory.
        const auto original = messageRow(backend, TelegramFixture::originalId);
        QCOMPARE(original.value("files").toList().size(), 1);
        QVERIFY(backend.attachmentInfo(TelegramFixture::videoId).value("playable").toBool());
        QSignalSpy progress(&attachmentMedia, &AttachmentMedia::progressChanged);
        attachmentMedia.open(TelegramFixture::videoId);
        QTRY_VERIFY(!attachmentMedia.source().isEmpty());
        QVERIFY(!progress.isEmpty());
        QFile played(attachmentMedia.source().toLocalFile());
        QVERIFY(played.open(QIODevice::ReadOnly));
        QCOMPARE(played.readAll(), video);
        attachmentMedia.close();

        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(backend.chats().size(), 2);
        QVERIFY(backend.telegramConnected());
        QCOMPARE(backend.chatId(), telegram);
        QCOMPARE(backend.chats().first().toMap().value("id").toString(), telegram);
        QVERIFY(backend.openSplit(imessage));
        QTRY_COMPARE(messageRow(backend, "initial").value("text").toString(), QString("Hello"));
        QCOMPARE(backend.paneIds(), (QStringList{telegram, imessage}));

        backend.openChat(telegram);
        QSignalSpy notifications(&backend, &Backend::incomingNotification);
        QVERIFY(backend.send("Outgoing Telegram", TelegramFixture::originalId));
        QCOMPARE(backend.messages().last().toMap().value("reply").toMap().value("text").toString(),
                 QString("Original Telegram message"));
        QTRY_COMPARE(messageRow(backend, TelegramFixture::sentId).value("text").toString(), QString("Outgoing Telegram"));
        QTRY_COMPARE(messageRow(backend, TelegramFixture::sentId).value("reply").toMap().value("text").toString(),
                     QString("Original Telegram message"));
        QTRY_COMPARE(messageRow(backend, TelegramFixture::incomingId).value("text").toString(), QString("Telegram live update"));
        QTRY_VERIFY(!backend.sending());
        QCOMPARE(backend.messages().size(), 4);
        QCOMPARE(server.sends, 0);
        QTRY_COMPARE(notifications.size(), 1);
        QCOMPARE(notifications.first().first().toString(), telegram);

        backend.openChat(imessage);
        QVERIFY(backend.send("Outgoing iMessage"));
        QTRY_COMPARE(server.sends, 1);
        QCOMPARE(server.sent.value("message").toString(), QString("Outgoing iMessage"));
        QCOMPARE(server.sent.value("method").toString(), QString("apple-script"));
        QVERIFY(!server.sent.contains("selectedMessageGuid"));
        QTRY_VERIFY(!backend.sending());

        backend.disconnectTelegram();
        QTRY_VERIFY(!backend.telegramConnected());
        QTRY_COMPARE(backend.chats().size(), 1);
        QCOMPARE(backend.paneIds(), QStringList{imessage});
        QCOMPARE(backend.chatId(), imessage);
        QVERIFY(backend.configured());
    }

    void backendLoadsOnlyImageAttachmentsInTheConversation() {
        BlueBubblesFixture server;
        const QString chat = BlueBubblesFixture::chatId;
        auto photos = BlueBubblesFixture::message("photos", {});
        photos.insert("attachments", QJsonArray{
            QJsonObject{{"guid", "at_photo_one"}, {"mimeType", "image/heic"}},
            QJsonObject{{"guid", "at_photo_two"}, {"transferName", "capture.JPG"}},
            QJsonObject{{"guid", "at_photo_two"}, {"mimeType", "image/jpeg"}},
            QJsonObject{{"guid", "at_hidden"}, {"mimeType", "image/png"}, {"hideAttachment", true}},
            QJsonObject{{"guid", "../not-an-id"}, {"mimeType", "image/png"}},
            QJsonObject{{"guid", "at_vector"}, {"mimeType", "image/svg+xml"}},
        });
        auto onlyPhoto = BlueBubblesFixture::message("photo-only", {}, 1700000008000LL);
        onlyPhoto.insert("attachments", QJsonArray{QJsonObject{{"guid", "at_photo_one"}, {"mimeType", "image/heic"}}});
        server.history[chat] = {photos, onlyPhoto};
        server.chats = {BlueBubblesFixture::conversation(chat, "Test conversation", photos)};
        const auto png = samplePng();
        QVERIFY(!png.isEmpty());
        server.attachmentBodies.insert("at_photo_one", png);
        server.attachmentBodies.insert("at_photo_two", "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"2\" height=\"2\"/>");
        server.fullAttachmentBodies.insert("at_photo_one", samplePng(1280, 800));
        QVERIFY(!server.fullAttachmentBodies.value("at_photo_one").isEmpty());
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        AttachmentImages images(backend);
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(backend.chats().size(), 1);
        backend.openChat(chat);
        QTRY_VERIFY(!backend.loading() && backend.messages().size() == 2);
        const auto row = backend.messages().last().toMap();
        QCOMPARE(row.value("images").toStringList(), (QStringList{"at_photo_one", "at_photo_two"}));
        const auto imageOnlyRow = backend.messages().first().toMap();
        QCOMPARE(imageOnlyRow.value("images").toStringList(), QStringList{"at_photo_one"});
        QVERIFY(imageOnlyRow.value("styledText").toString().isEmpty());
        QVERIFY(!backend.fetchImage("at_hidden", [](QByteArray) {}));
        QVERIFY(!backend.fetchImage("../not-an-id", [](QByteArray) {}));
        QVERIFY(!backend.fetchImage("at_vector", [](QByteArray) {}));

        images.request("at_photo_one");
        images.request("at_photo_one");
        QTRY_VERIFY(!images.source("at_photo_one").isEmpty());
        QCOMPARE(images.source("at_photo_one").scheme(), QString("image"));
        QCOMPARE(server.attachmentRequests.value("at_photo_one"), 1);
        QCOMPARE(server.attachmentQuery.queryItemValue("guid", QUrl::FullyDecoded), QString(BlueBubblesFixture::password));
        QCOMPARE(server.attachmentQuery.queryItemValue("width"), QString("800"));

        images.openFull("at_photo_one");
        QTRY_VERIFY(!images.fullSource().isEmpty());
        QCOMPARE(server.attachmentRequests.value("at_photo_one"), 2);
        QCOMPARE(server.attachmentQuery.queryItemValue("guid", QUrl::FullyDecoded), QString(BlueBubblesFixture::password));
        QVERIFY(!server.attachmentQuery.hasQueryItem("width"));
        QVERIFY(!server.attachmentQuery.hasQueryItem("height"));
        QVERIFY(!server.attachmentQuery.hasQueryItem("original"));
        std::unique_ptr<QQuickImageProvider> provider(images.createProvider());
        const auto fullKey = images.fullSource().path().mid(1);
        QSize fullSize;
        const auto original = provider->requestImage(fullKey, &fullSize, QSize(64, 40));
        QCOMPARE(original.size(), QSize(1280, 800));
        QCOMPARE(fullSize, QSize(1280, 800));
        images.closeFull();
        QVERIFY(images.fullSource().isEmpty());
        QVERIFY(provider->requestImage(fullKey, nullptr, {}).isNull());
        QVERIFY(!images.source("at_photo_one").isEmpty());

        images.request("at_photo_two");
        QTRY_VERIFY(images.failed("at_photo_two"));
        QVERIFY(images.source("at_photo_two").isEmpty());
    }

    void backendDescribesAndPlaysMediaAttachments() {
        const auto video = sampleVideo();
        QVERIFY2(!video.isEmpty(), "ffmpeg could not make the sample clip");
        BlueBubblesFixture server;
        const QString chat = BlueBubblesFixture::chatId;
        auto media = BlueBubblesFixture::message("media", {});
        media.insert("attachments", QJsonArray{
            QJsonObject{{"guid", "at_clip"}, {"mimeType", "video/quicktime"}, {"transferName", "IMG_0001.MOV"},
                        {"totalBytes", video.size()}},
            QJsonObject{{"guid", "at_memo"}, {"transferName", "Audio Message.caf"}, {"totalBytes", 1000}},
            QJsonObject{{"guid", "at_doc"}, {"mimeType", "application/pdf"}, {"transferName", "plan.pdf"},
                        {"totalBytes", 2048}},
            QJsonObject{{"guid", "at_link"}, {"transferName", "4F2A.pluginPayloadAttachment"}},
            QJsonObject{{"guid", "at_huge"}, {"mimeType", "video/mp4"}, {"transferName", "long.mp4"},
                        {"totalBytes", 900LL * 1024 * 1024}},
            QJsonObject{{"guid", "at_vector"}, {"mimeType", "image/svg+xml"}, {"transferName", "logo.svg"}},
        });
        auto linkOnly = BlueBubblesFixture::message("link-only", {}, 1700000008000LL);
        linkOnly.insert("attachments", QJsonArray{QJsonObject{{"guid", "at_link_only"}, {"transferName", "1.pluginPayloadAttachment"}}});
        server.history[chat] = {media, linkOnly};
        server.chats = {BlueBubblesFixture::conversation(chat, "Test conversation", media)};
        server.attachmentBodies.insert("at_clip", video);
        // A playlist dressed up as a voice memo must not reach the player.
        server.attachmentBodies.insert("at_memo", "#EXTM3U\n#EXTINF:1,\nfile:///etc/passwd\n#EXT-X-ENDLIST\n");
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        auto attachmentMedia = std::make_unique<AttachmentMedia>(backend);
        AttachmentImages images(backend, attachmentMedia.get());
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(backend.chats().size(), 1);
        backend.openChat(chat);
        QTRY_VERIFY(!backend.loading() && backend.messages().size() == 2);

        const auto linkRow = backend.messages().first().toMap();
        QCOMPARE(linkRow.value("text").toString(), QString("Attachment"));
        QVERIFY(linkRow.value("files").toList().isEmpty());
        const auto row = backend.messages().last().toMap();
        QVERIFY(row.value("text").toString().isEmpty());
        QVERIFY(row.value("images").toStringList().isEmpty());
        QStringList ids, kinds;
        for (const auto &file : row.value("files").toList()) {
            ids << file.toMap().value("id").toString();
            kinds << file.toMap().value("kind").toString();
        }
        QCOMPARE(ids, (QStringList{"at_clip", "at_memo", "at_doc", "at_huge", "at_vector"}));
        QCOMPARE(kinds, (QStringList{"video", "audio", "file", "video", "file"}));
        const auto clip = backend.attachmentInfo("at_clip");
        QCOMPARE(clip.value("name").toString(), QString("IMG_0001.MOV"));
        QCOMPARE(clip.value("size").toLongLong(), video.size());
        QVERIFY(clip.value("playable").toBool());
        QVERIFY(!backend.attachmentInfo("at_doc").value("playable").toBool());
        QVERIFY(backend.attachmentInfo("at_link").isEmpty());
        QVERIFY(backend.attachmentInfo("at_elsewhere").isEmpty());

        // The poster frame comes from the downloaded clip.
        images.request("at_clip");
        QTRY_VERIFY(!images.source("at_clip").isEmpty());
        std::unique_ptr<QQuickImageProvider> provider(images.createProvider());
        QCOMPARE(provider->requestImage(images.source("at_clip").path().mid(1), nullptr, {}).size(), QSize(320, 240));
        QCOMPARE(server.attachmentRequests.value("at_clip"), 1);
        QVERIFY(!server.attachmentQuery.hasQueryItem("width"));

        // Playing it reuses that download, from a private folder under the cache.
        QSignalSpy changed(attachmentMedia.get(), &AttachmentMedia::changed);
        attachmentMedia->open("at_clip");
        QTRY_VERIFY(!attachmentMedia->source().isEmpty());
        QCOMPARE(attachmentMedia->kind(), QString("video"));
        QCOMPARE(attachmentMedia->name(), QString("IMG_0001.MOV"));
        QVERIFY(!attachmentMedia->failed() && !attachmentMedia->loading());
        QCOMPARE(attachmentMedia->progress(), 1.0);
        QCOMPARE(server.attachmentRequests.value("at_clip"), 1);
        const QFileInfo file(attachmentMedia->source().toLocalFile());
        QVERIFY(file.exists());
        QVERIFY(file.absoluteFilePath().startsWith(QDir(m_cacheDirectory.path()).absolutePath() + '/'));
        QCOMPARE(file.size(), video.size());
        QCOMPARE(QFileInfo(file.absolutePath()).permissions() & (QFile::ReadOther | QFile::ReadGroup), QFile::Permissions());
        QVERIFY(!changed.isEmpty());
        attachmentMedia->close();
        QVERIFY(attachmentMedia->source().isEmpty() && attachmentMedia->id().isEmpty());

        attachmentMedia->open("at_memo");
        QCOMPARE(attachmentMedia->kind(), QString("audio"));
        QTRY_VERIFY(attachmentMedia->failed());
        QVERIFY(attachmentMedia->source().isEmpty());
        QCOMPARE(server.attachmentRequests.value("at_memo"), 1);

        attachmentMedia->open("at_huge");
        QVERIFY(attachmentMedia->failed() && attachmentMedia->tooLarge());
        images.request("at_huge");
        QTRY_VERIFY(images.failed("at_huge"));
        QCOMPARE(server.attachmentRequests.value("at_huge"), 0);

        attachmentMedia->open("at_doc");
        QVERIFY(attachmentMedia->id().isEmpty());
        QCOMPARE(server.attachmentRequests.value("at_doc"), 0);

        // Nothing downloaded outlives the app.
        attachmentMedia.reset();
        QVERIFY(!QFileInfo::exists(file.absolutePath()));
    }

    void messageLinksKeepPunctuationAndIgnoreUnsafeSchemes() {
        QVERIFY(MessageLinks::isOpenable("https://example.invalid/a?x=1&y=two"));
        QVERIFY(!MessageLinks::isOpenable("file:///etc/hosts"));
        QVERIFY(!MessageLinks::isOpenable("javascript:alert(1)"));
        QVERIFY(!MessageLinks::isOpenable("https://user@example.invalid/path"));
        const auto text = MessageLinks::styledText(
            "<b>Quoted</b> (https://example.invalid/wiki/Qt_(software)).\nwww.example.invalid");
        QVERIFY(text.contains("&lt;b&gt;Quoted&lt;/b&gt;"));
        QVERIFY(text.contains("href=\"https://example.invalid/wiki/Qt_(software)\""));
        QVERIFY(text.contains("</a>)."));
        QVERIFY(text.contains("<br"));
        QVERIFY(text.contains("href=\"https://www.example.invalid\"")
                || text.contains("href=\"https://www.example.invalid/\""));
    }

    void smartTextFindsTimesAndOffersReplies() {
        QTemporaryDir dir;
        SmartText smart(nullptr, dir.path() + "/events", false);
        // Friday 4 December 2026, 18:10 local time.
        const QDateTime sent(QDate(2026, 12, 4), QTime(18, 10), QTimeZone::LocalTime);
        const auto when = [&](const QString &text, const QDateTime &now) {
            return smart.findTime(text, sent, now).value("when").toDateTime();
        };
        QCOMPARE(when("Ses vi på Juniper kl. 10 imorgon?", sent),
                 QDateTime(QDate(2026, 12, 5), QTime(10, 0), QTimeZone::LocalTime));
        QCOMPARE(when("See you Saturday at 5", sent),
                 QDateTime(QDate(2026, 12, 5), QTime(17, 0), QTimeZone::LocalTime));
        QCOMPARE(when("Middag i kväll kl 7?", sent),
                 QDateTime(QDate(2026, 12, 4), QTime(19, 0), QTimeZone::LocalTime));
        QCOMPARE(when("Vi ses på lørdag kl. 9.30", sent),
                 QDateTime(QDate(2026, 12, 5), QTime(9, 30), QTimeZone::LocalTime));
        // A bare time already past when it was sent is the next day's.
        QCOMPARE(when("Training 07:45", sent), QDateTime(QDate(2026, 12, 5), QTime(7, 45), QTimeZone::LocalTime));
        QCOMPARE(when("Friday 8pm", sent), QDateTime(QDate(2026, 12, 4), QTime(20, 0), QTimeZone::LocalTime));
        // Past times, prices and nonsense hours are not offered.
        QVERIFY(!when("kl. 10 imorgon", sent.addDays(2)).isValid());
        QVERIFY(!when("It costs 10.30", sent).isValid());
        QVERIFY(!when("kl. 27", sent).isValid());
        QVERIFY(!when("13pm", sent).isValid());

        QCOMPARE(smart.findTime("Juniper kl. 10 imorgon?", sent, sent).value("phrase").toString(), "kl. 10 imorgon");

        const QDateTime start(QDate(2026, 12, 5), QTime(10, 0), QTimeZone::LocalTime);
        QVERIFY(smart.addToCalendar("Maya, Chen; coffee", start, "Line one\nLine two"));
        QFile event(smart.lastEventFile());
        QVERIFY(event.open(QIODevice::ReadOnly));
        const QString ics = QString::fromUtf8(event.readAll());
        QVERIFY(ics.startsWith("BEGIN:VCALENDAR\r\n"));
        QVERIFY(ics.contains("SUMMARY:Maya\\, Chen\\; coffee\r\n"));
        QVERIFY(ics.contains("DESCRIPTION:Line one\\nLine two\r\n"));
        QVERIFY(ics.contains("DTSTART:" + start.toUTC().toString("yyyyMMdd'T'HHmmss'Z'")));
        QVERIFY(ics.contains("DTEND:" + start.addSecs(3600).toUTC().toString("yyyyMMdd'T'HHmmss'Z'")));

        QCOMPARE(smart.quickReplies("Coffee before the market?").size(), 3);
        QVERIFY(smart.quickReplies("See you there.").isEmpty());
    }

    void backendFoldsTapbacksAcrossHistoryAndLiveEvents() {
        BlueBubblesFixture server;
        const QString chat = BlueBubblesFixture::chatId;
        const QString alice = "alice@example.invalid";
        const QString bob = "bob@example.invalid";
        const auto thumbsAlice = tapback("thumbs-alice", 2001, alice, 1700000010100LL);
        const auto thumbsBob = tapback("thumbs-bob", "like", bob, 1700000010200LL);
        auto ownHeart = tapback("heart-mine", 2000, {}, 1700000010300LL);
        ownHeart.insert("isFromMe", true);
        const auto initial = server.history.value(chat).first();
        server.history[chat] = {thumbsBob, initial, ownHeart, thumbsAlice};
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && backend.chats().size() == 1);
        backend.openChat(chat);
        const auto counts = [&] {
            QHash<QString, int> result;
            if (!backend.messages().isEmpty()) {
                for (const auto &value : backend.messages().first().toMap().value("reactions").toList()) {
                    const auto chip = value.toMap();
                    result.insert(chip.value("emoji").toString(), chip.value("count").toInt());
                }
            }
            return result;
        };
        QTRY_COMPARE(counts(), (QHash<QString, int>{{"👍", 2}, {"❤️", 1}}));
        QCOMPARE(backend.messages().size(), 1);
        QCOMPARE(backend.messages().first().toMap().value("id").toString(), QString("initial"));

        server.publish(tapback("laugh-bob", "laugh", bob, 1700000010400LL), "updated-message");
        QTRY_COMPARE(counts(), (QHash<QString, int>{{"👍", 1}, {"❤️", 1}, {"😂", 1}}));
        server.publish(tapback("remove-alice", "3001", alice, 1700000010500LL), "updated-message");
        QTRY_COMPARE(counts(), (QHash<QString, int>{{"❤️", 1}, {"😂", 1}}));
        server.publish(thumbsAlice);
        QTRY_COMPARE(server.pongs, 3);
        QCOMPARE(counts(), (QHash<QString, int>{{"❤️", 1}, {"😂", 1}}));
        QVERIFY(!chatRow(backend, chat).value("unread").toBool());

        backend.refresh();
        QTRY_VERIFY(!backend.loading());
        QCOMPARE(counts(), (QHash<QString, int>{{"❤️", 1}, {"😂", 1}}));
        auto custom = tapback("custom-alice", 2006, alice, 1700000010600LL);
        custom.insert("associatedMessageEmoji", "🫶");
        server.publish(custom);
        QTRY_COMPARE(counts(), (QHash<QString, int>{{"❤️", 1}, {"😂", 1}, {"🫶", 1}}));
        QCOMPARE(backend.messages().size(), 1);
    }

    void backendShowsInlineRepliesFromHistoryAndLiveEvents() {
        BlueBubblesFixture server;
        auto original = BlueBubblesFixture::message("original", "Lunch at noon?", 1700000010100LL);
        original.insert("handle", QJsonObject{{"displayName", "Nora"}});
        server.history[BlueBubblesFixture::chatId] = {
            replyMessage("history-reply", "Sounds good", "original", 1700000010200LL), original,
        };
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && server.canPublish() && backend.chats().size() == 1);
        backend.openChat(BlueBubblesFixture::chatId);

        const auto quote = [&backend](const QString &id) { return messageRow(backend, id).value("reply").toMap(); };
        QTRY_COMPARE(quote("history-reply").value("text").toString(), QString("Lunch at noon?"));
        QCOMPARE(quote("history-reply").value("sender").toString(), QString("Nora"));
        QCOMPARE(messageRow(backend, "history-reply").value("text").toString(), QString("Sounds good"));
        QVERIFY(quote("original").isEmpty());

        server.publish(replyMessage("live-reply", "See you there", "live-parent", 1700000010400LL));
        QTRY_VERIFY(!quote("live-reply").value("text").toString().isEmpty());
        QCOMPARE(quote("live-reply").value("sender").toString(), QString());
        auto liveParent = BlueBubblesFixture::message("live-parent", "At the east entrance", 1700000010300LL);
        liveParent.insert("chatGuid", BlueBubblesFixture::chatId);
        server.publish(liveParent);
        QTRY_COMPARE(quote("live-reply").value("text").toString(), QString("At the east entrance"));
        liveParent.insert("text", "At the west entrance");
        server.publish(liveParent, "updated-message");
        QTRY_COMPARE(quote("live-reply").value("text").toString(), QString("At the west entrance"));
        QCOMPARE(server.lookupRequests.value("original"), 0);
    }

    void backendLooksUpOlderReplyOriginalsWithinTheSelectedChat() {
        BlueBubblesFixture server;
        const QString chat = BlueBubblesFixture::chatId;
        const auto older = BlueBubblesFixture::message("older", "A message outside this history page", 1700000005000LL);
        const auto unrelated = BlueBubblesFixture::message("unrelated", "Private to another chat", 1700000006000LL);
        server.lookupMessages = {{"older", older}, {"unrelated", unrelated}};
        server.lookupMessages["older"].insert("chats", QJsonArray{QJsonObject{{"guid", chat}}});
        server.lookupMessages["unrelated"].insert("chats", QJsonArray{
            QJsonObject{{"guid", "iMessage;-;unrelated@example.invalid"}},
        });
        server.history[chat] = {
            replyMessage("first-reply", "First", "older", 1700000010300LL),
            replyMessage("second-reply", "Second", "older", 1700000010200LL),
            replyMessage("unrelated-reply", "Third", "unrelated", 1700000010100LL),
        };
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(backend.chats().size(), 1);
        backend.openChat(chat);

        const auto quoteText = [&backend](const QString &id) {
            return messageRow(backend, id).value("reply").toMap().value("text").toString();
        };
        QTRY_COMPARE(quoteText("first-reply"), older.value("text").toString());
        QCOMPARE(quoteText("second-reply"), older.value("text").toString());
        QTRY_COMPARE(server.lookupRequests.value("unrelated"), 1);
        QCOMPARE(server.lookupRequests.value("older"), 1);
        const auto query = server.lookupQueries.value("older");
        QCOMPARE(query.queryItemValue("guid", QUrl::FullyDecoded), QString(BlueBubblesFixture::password));
        QVERIFY(query.queryItemValue("with", QUrl::FullyDecoded).split(',').contains("chats"));
        QVERIFY(!quoteText("unrelated-reply").isEmpty());
        QVERIFY(quoteText("unrelated-reply") != unrelated.value("text").toString());
        QVERIFY(messageRow(backend, "older").isEmpty());
        QVERIFY(messageRow(backend, "unrelated").isEmpty());
    }

    void backendTracksUnreadWhileHidden() {
        BlueBubblesFixture server;
        const QString other = "iMessage;-;unread@example.invalid";
        server.chats.append(BlueBubblesFixture::conversation(other, "Other"));
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        backend.setWindowActive(true);
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && backend.chats().size() == 2);
        const auto unread = [&] { return chatRow(backend, other).value("unread").toBool(); };
        QVERIFY(!unread());
        backend.openChat(BlueBubblesFixture::chatId);
        auto entry = BlueBubblesFixture::message("unread", "New message", QDateTime::currentMSecsSinceEpoch());
        entry.insert("chatGuid", other);
        server.publish(entry);
        QTRY_VERIFY(unread());

        backend.openChat(other);
        QTRY_VERIFY(!unread());
        backend.setWindowActive(false);
        entry.insert("guid", "received-hidden");
        server.publish(entry);
        QTRY_VERIFY(unread());
        backend.setWindowActive(true);
        QTRY_VERIFY(!unread());

        backend.setWindowActive(false);
        server.publish(entry); // Replaying the same message must not restore its dot.
        QTRY_COMPARE(server.pongs, 3);
        QVERIFY(!unread());
        entry.insert("guid", "updated-while-hidden");
        server.publish(entry, "updated-message");
        QTRY_COMPARE(server.pongs, 4);
        QVERIFY(!unread());
        entry.insert("guid", "sent-elsewhere");
        entry.insert("isFromMe", true);
        server.publish(entry);
        QTRY_COMPARE(server.pongs, 5);
        QVERIFY(!unread());
    }

    void backendNotifiesForNewMessagesOutsideTheActiveConversation() {
        BlueBubblesFixture server;
        const QString other = "iMessage;-;notifications@example.invalid";
        server.chats.append(BlueBubblesFixture::conversation(other, "Other"));
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QSignalSpy notifications(&backend, &Backend::incomingNotification);
        backend.setWindowActive(true);
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && server.canPublish() && backend.chats().size() == 2);
        backend.openChat(BlueBubblesFixture::chatId);
        QTRY_VERIFY(!backend.loading() && backend.messages().size() == 1);
        QCOMPARE(notifications.size(), 0);

        const auto now = QDateTime::currentMSecsSinceEpoch();
        auto entry = BlueBubblesFixture::message("visible", "Already on screen", now);
        entry.insert("chatGuid", BlueBubblesFixture::chatId);
        entry.insert("handle", QJsonObject{{"displayName", "Nora"}});
        server.publish(entry);
        QTRY_COMPARE(server.pongs, 1);
        QCOMPARE(notifications.size(), 0);

        entry.insert("chatGuid", other);
        entry.insert("guid", "first-notification");
        entry.insert("text", "Tea & cake");
        server.publish(entry);
        QTRY_COMPARE(notifications.size(), 1);
        QCOMPARE(notifications.first(), (QVariantList{other, QString("Nora"), QString("Tea & cake")}));
        QVERIFY(chatRow(backend, other).value("unread").toBool());

        entry.insert("guid", "second-notification");
        entry.insert("text", "See you soon");
        server.publish(entry);
        QTRY_COMPARE(notifications.size(), 2);

        server.publish(entry);
        auto reaction = tapback("tapback", "like", "notifications@example.invalid", now);
        reaction.insert("chatGuid", other);
        server.publish(reaction);
        entry.insert("guid", "from-me");
        entry.insert("isFromMe", true);
        server.publish(entry);
        QTRY_COMPARE(server.pongs, 6);
        QCOMPARE(notifications.size(), 2);

        backend.setWindowActive(false);
        entry.insert("chatGuid", BlueBubblesFixture::chatId);
        entry.insert("guid", "now-hidden");
        entry.insert("isFromMe", false);
        server.publish(entry);
        QTRY_COMPARE(notifications.size(), 3);
    }

    void backendSendsOptimisticallyAndReplacesTheLiveEcho() {
        BlueBubblesFixture server;
        server.deferSend = true;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && backend.chats().size() == 1);
        const QString id = BlueBubblesFixture::chatId;
        backend.openChat(id);
        QTRY_VERIFY(!backend.loading() && backend.messages().size() == 1);

        QVERIFY(backend.send("First"));
        QCOMPARE(backend.messages().last().toMap().value("text").toString(), QString("First"));
        QVERIFY(backend.send("Second"));
        QCOMPARE(backend.messages().last().toMap().value("text").toString(), QString("Second"));
        QTRY_COMPARE(server.sends, 1);
        QCOMPARE(backend.messages().size(), 3);

        auto echo = BlueBubblesFixture::message("sent-1", "First", 1700000010001LL);
        echo.insert("chatGuid", id);
        echo.insert("isFromMe", true);
        echo.insert("tempGuid", server.sent.value("tempGuid"));
        server.publish(echo);
        QTRY_COMPARE(server.pongs, 1);
        QCOMPARE(backend.messages().size(), 3);
        QCOMPARE(backend.messages().at(1).toMap().value("id").toString(), QString("sent-1"));

        server.completeSend();
        QTRY_COMPARE(server.sends, 2);
        QCOMPARE(server.sent.value("message").toString(), QString("Second"));
        server.completeSend();
        QTRY_VERIFY(!backend.sending());
        QCOMPARE(backend.messages().size(), 3);
        QCOMPARE(backend.messages().last().toMap().value("id").toString(), QString("sent-2"));
    }

    void backendSendsBlueBubblesRepliesOnlyToCanonicalMessagesInTheActiveChat() {
        BlueBubblesFixture server;
        const QString chat = BlueBubblesFixture::chatId;
        const QString otherChat = "iMessage;-;other@example.invalid";
        const auto otherOriginal = BlueBubblesFixture::message("other-original", "Another conversation");
        server.history[otherChat] = {otherOriginal};
        server.chats.append(BlueBubblesFixture::conversation(otherChat, "Other", otherOriginal));
        server.history[chat].append(BlueBubblesFixture::message("second-original", "Another message"));
        server.deferSend = true;
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && backend.chats().size() == 2);
        backend.openChat(otherChat);
        QTRY_VERIFY(!messageRow(backend, "other-original").isEmpty());
        QVERIFY(backend.openSplit(chat));
        QTRY_VERIFY(messageRow(backend, "initial").value("canReply").toBool());
        QVERIFY(!backend.send("See you", "other-original"));
        QVERIFY(!backend.send("See you", "missing-original"));
        QCOMPARE(server.sends, 0);

        QVERIFY(backend.send("See you", "initial"));
        const auto pending = backend.messages().last().toMap();
        const auto pendingId = pending.value("id").toString();
        QCOMPARE(pending.value("reply").toMap().value("text").toString(), QString("Hello"));
        QVERIFY(!pending.value("canReply").toBool());
        QVERIFY(!backend.send("Reply to queued message", pendingId));
        QTRY_COMPARE(server.sends, 1);
        QCOMPARE(server.sent.value("chatGuid").toString(), chat);
        QCOMPARE(server.sent.value("message").toString(), QString("See you"));
        QCOMPARE(server.sent.value("selectedMessageGuid").toString(), QString("initial"));
        QCOMPARE(server.sent.value("partIndex"), QJsonValue(0));
        QCOMPARE(server.sent.value("method").toString(), QString("private-api"));

        auto differentReply = replyMessage("different-reply", "See you", "second-original",
                                           QDateTime::currentMSecsSinceEpoch());
        differentReply.insert("isFromMe", true);
        server.publish(differentReply);
        QTRY_VERIFY(!messageRow(backend, "different-reply").isEmpty());
        QVERIFY(!messageRow(backend, pendingId).isEmpty());

        server.completeSend();
        QTRY_VERIFY(!backend.sending());
        QVERIFY(messageRow(backend, pendingId).isEmpty());
        const auto sent = messageRow(backend, "sent-1");
        QVERIFY(sent.value("canReply").toBool());
        QCOMPARE(sent.value("reply").toMap().value("text").toString(), QString("Hello"));
    }

    void backendKeepsSplitChatsIndependent() {
        BlueBubblesFixture server;
        const QString first = BlueBubblesFixture::chatId;
        const QString second = "iMessage;-;split@example.invalid";
        const QString third = "iMessage;-;third@example.invalid";
        auto firstMessage = server.history.value(first).first().toObject();
        firstMessage.insert("attachments", QJsonArray{QJsonObject{{"guid", "at_first"}, {"mimeType", "image/png"}}});
        server.history[first] = {firstMessage};
        auto secondMessage = BlueBubblesFixture::message("second-history", "Second history");
        secondMessage.insert("attachments", QJsonArray{QJsonObject{{"guid", "at_second"}, {"mimeType", "image/png"}}});
        server.history[second] = {secondMessage};
        server.chats.append(BlueBubblesFixture::conversation(second, "Second", secondMessage));
        server.chats.append(BlueBubblesFixture::conversation(third, "Third"));
        const auto png = samplePng();
        QVERIFY(!png.isEmpty());
        server.attachmentBodies = {{"at_first", png}, {"at_second", png}};
        server.deferSend = true;
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QSignalSpy notifications(&backend, &Backend::incomingNotification);
        backend.setWindowActive(true);
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && server.canPublish() && backend.chats().size() == 3);
        QVERIFY(!backend.openSplit(second));
        backend.openChat(first);
        QVERIFY(!backend.openSplit(first));
        QVERIFY(backend.openSplit(second));
        QVERIFY(!backend.openSplit(third));
        QCOMPARE(backend.chatId(), second);

        const auto paneIds = [&backend] {
            QStringList ids;
            for (const auto &pane : backend.panes())
                ids.append(pane.toMap().value("id").toString());
            return ids;
        };
        const auto paneMessageIds = [&backend](qsizetype index) {
            QStringList ids;
            const auto messages = backend.panes().value(index).toMap().value("messages").toList();
            for (const auto &message : messages)
                ids.append(message.toMap().value("id").toString());
            return ids;
        };
        QCOMPARE(paneIds(), (QStringList{first, second}));
        QTRY_COMPARE(server.historyRequests.value(first), 1);
        QTRY_COMPARE(server.historyRequests.value(second), 1);
        QTRY_VERIFY(!backend.panes().value(0).toMap().value("loading").toBool() && !backend.loading());
        QCOMPARE(paneMessageIds(0), QStringList{"initial"});
        QCOMPARE(paneMessageIds(1), QStringList{"second-history"});

        QByteArray firstPhoto;
        QByteArray secondPhoto;
        QVERIFY(backend.fetchImage("at_first", [&](QByteArray bytes) { firstPhoto = bytes; }));
        QVERIFY(backend.fetchImage("at_second", [&](QByteArray bytes) { secondPhoto = bytes; }));
        QTRY_COMPARE(firstPhoto, png);
        QTRY_COMPARE(secondPhoto, png);

        const auto publish = [&](const QString &chatId, const QString &id) {
            auto message = BlueBubblesFixture::message(id, id, QDateTime::currentMSecsSinceEpoch());
            message.insert("chatGuid", chatId);
            server.publish(message);
        };
        publish(first, "arrived-first");
        publish(second, "arrived-second");
        QTRY_COMPARE(paneMessageIds(0), (QStringList{"initial", "arrived-first"}));
        QTRY_COMPARE(paneMessageIds(1), (QStringList{"second-history", "arrived-second"}));
        QVERIFY(notifications.isEmpty());
        QVERIFY(!chatRow(backend, first).value("unread").toBool());
        QVERIFY(!chatRow(backend, second).value("unread").toBool());

        QVERIFY(backend.send("Only to the second chat"));
        backend.openChat(first);
        QCOMPARE(backend.chatId(), first);
        QCOMPARE(paneIds(), (QStringList{first, second}));
        QTRY_COMPARE(server.sends, 1);
        QCOMPARE(server.sent.value("chatGuid").toString(), second);
        QCOMPARE(backend.messages().last().toMap().value("text").toString(), QString("arrived-first"));
        server.completeSend();
        QTRY_VERIFY(!backend.sending());
        QCOMPARE(server.historyRequests.value(first), 1);
        QCOMPARE(server.historyRequests.value(second), 1);

        backend.setConversationsVisible(false);
        publish(first, "arrived-during-picker");
        QTRY_COMPARE(notifications.size(), 1);
        QCOMPARE(notifications.takeFirst().first().toString(), first);
        QVERIFY(chatRow(backend, first).value("unread").toBool());
        backend.setConversationsVisible(true);
        QVERIFY(!chatRow(backend, first).value("unread").toBool());

        backend.setWindowActive(false);
        publish(second, "arrived-while-hidden");
        QTRY_COMPARE(notifications.size(), 1);
        QCOMPARE(notifications.first().first().toString(), second);
        QVERIFY(chatRow(backend, second).value("unread").toBool());

        backend.openChat(third);
        QCOMPARE(paneIds(), (QStringList{third, second}));
        QCOMPARE(backend.chatId(), third);
        QVERIFY(!backend.fetchImage("at_first", [](QByteArray) {}));
        backend.openChat(second);
        backend.closeSplit();
        QCOMPARE(paneIds(), QStringList{second});
        QCOMPARE(backend.chatId(), second);
        QCOMPARE(server.historyRequests.value(second), 1);
        backend.closeChat();
        QVERIFY(backend.panes().isEmpty());
    }

    void backendResolvesContactNamesWithoutChatParticipants() {
        BlueBubblesFixture server;
        const QString phone = "+12025550110";
        const QString email = "QUIET@EXAMPLE.INVALID";
        const QString phoneChat = "SMS;-;" + phone;
        const QString emailChat = "iMessage;-;" + email;
        const QString guidOnlyChat = "any;-;guid-only@example.invalid";
        const QString titledChat = "iMessage;-;titled@example.invalid";
        const QString nationalChat = "SMS;-;2025550111";
        const QString ambiguousChat = "SMS;-;2079460016";

        auto phoneDetails = BlueBubblesFixture::conversation(phoneChat, phone);
        phoneDetails.insert("chatIdentifier", phone);
        auto emailDetails = BlueBubblesFixture::conversation(emailChat, email);
        emailDetails.insert("chatIdentifier", email);
        auto titledDetails = BlueBubblesFixture::conversation(titledChat, "Seat reservations");
        titledDetails.insert("chatIdentifier", "titled@example.invalid");
        server.chats = {phoneDetails, emailDetails, BlueBubblesFixture::conversation(guidOnlyChat, {}), titledDetails,
                        BlueBubblesFixture::conversation(nationalChat, "2025550111"),
                        BlueBubblesFixture::conversation(ambiguousChat, "2079460016")};

        server.contacts = {
            QJsonObject{{"firstName", "Phone"}, {"lastName", "contact"},
                        {"phoneNumbers", QJsonArray{QJsonObject{{"address", "+1 (202) 555-0110"}}}}},
            QJsonObject{{"displayName", phone}, {"phoneNumbers", QJsonArray{phone}}},
            QJsonObject{{"displayName", email}, {"firstName", "Email"}, {"lastName", "contact"},
                        {"emailAddresses", QJsonArray{"quiet@example.invalid"}}},
            QJsonObject{{"lastName", "Lind"},
                        {"emails", QJsonArray{QJsonObject{{"address", "guid-only@example.invalid"}}}}},
            QJsonObject{{"displayName", "Contact label"},
                        {"emails", QJsonArray{QJsonObject{{"address", "titled@example.invalid"}}}}},
            QJsonObject{{"nickname", "National format"},
                        {"phones", QJsonArray{QJsonObject{{"number", "+1 (202) 555-0111"}}}}},
            QJsonObject{{"displayName", "First country"},
                        {"phoneNumbers", QJsonArray{QJsonObject{{"address", "+44 20 7946 0016"}}}}},
            QJsonObject{{"displayName", "Second country"},
                        {"phoneNumbers", QJsonArray{QJsonObject{{"address", "+1 207 946 0016"}}}}},
        };
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(backend.chats().size(), 6);
        backend.openChat(phoneChat);
        const auto title = [&backend](const QString &id) { return chatRow(backend, id).value("title").toString(); };
        QTRY_COMPARE(title(phoneChat), QString("Phone contact"));
        QCOMPARE(title(emailChat), QString("Email contact"));
        QCOMPARE(title(guidOnlyChat), QString("Lind"));
        QCOMPARE(title(titledChat), QString("Seat reservations"));
        QCOMPARE(title(nationalChat), QString("National format"));
        QCOMPARE(title(ambiguousChat), QString("2079460016"));
        QCOMPARE(backend.chatTitle(), QString("Phone contact"));

        auto renamed = server.contacts.first().toObject();
        renamed.insert("displayName", "Updated contact");
        server.contacts.replace(0, renamed);
        backend.refresh();
        QTRY_COMPARE(backend.chatTitle(), QString("Updated contact"));
    }

    void backendRoutesEveryChatInALiveEvent() {
        BlueBubblesFixture server;
        const QString otherChat = "iMessage;-;other@example.invalid";
        const QString thirdChat = "SMS;-;+46700000001";
        server.chats.append(BlueBubblesFixture::conversation(otherChat, "Other"));
        server.chats.append(BlueBubblesFixture::conversation(thirdChat, "Third"));
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.chats().size() == 3 && backend.live() && server.canPublish());
        backend.openChat(BlueBubblesFixture::chatId);
        QTRY_COMPARE(backend.messages().size(), 1);

        auto entry = BlueBubblesFixture::message("multiple-chats", "Shared");
        entry.insert("chats", QJsonArray{QJsonObject{{"guid", otherChat}},
                                        QJsonObject{{"guid", BlueBubblesFixture::chatId}}});
        entry.insert("chatGuid", thirdChat);
        server.publish(entry);
        QTRY_COMPARE(backend.messages().size(), 2);
        QCOMPARE(backend.messages().last().toMap().value("text").toString(), QString("Shared"));
        QCOMPARE(chatRow(backend, otherChat).value("preview").toString(), QString("Shared"));
        QCOMPARE(chatRow(backend, thirdChat).value("preview").toString(), QString("Shared"));
    }

    void backendOnlyUsesUnambiguousChatAliases_data() {
        QTest::addColumn<QStringList>("knownChats");
        QTest::addColumn<QString>("eventChat");
        QTest::addColumn<bool>("matches");

        const QString imessage = "iMessage;-;+46700000002";
        const QString sms = "SMS;-;+46700000002";
        const QString any = "any;-;+46700000002";
        QTest::newRow("any event matches the sole concrete chat") << QStringList{imessage} << any << true;
        QTest::newRow("concrete event matches the sole any chat") << QStringList{any} << sms << true;
        QTest::newRow("different services stay separate") << QStringList{imessage} << sms << false;
        QTest::newRow("ambiguous any event stays separate") << QStringList{imessage, sms} << any << false;
        QTest::newRow("exact event chat takes priority") << QStringList{any, sms} << sms << false;
    }

    void backendOnlyUsesUnambiguousChatAliases() {
        QFETCH(QStringList, knownChats);
        QFETCH(QString, eventChat);
        QFETCH(bool, matches);

        BlueBubblesFixture server;
        server.chats = QJsonArray();
        for (const auto &id : knownChats)
            server.chats.append(BlueBubblesFixture::conversation(id, "Known chat"));
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.chats().size() == knownChats.size() && backend.live() && server.canPublish());
        backend.openChat(knownChats.first());
        QTRY_VERIFY(!backend.loading());
        auto entry = BlueBubblesFixture::message("aliased-id", "Incoming");
        entry.insert("chatGuid", eventChat);
        server.publish(entry);

        QTRY_COMPARE(server.pongs, 1);
        QCOMPARE(backend.messages().size(), matches ? 1 : 0);
        if (matches) {
            QCOMPARE(backend.messages().first().toMap().value("text").toString(), QString("Incoming"));
            QCOMPARE(backend.chats().size(), knownChats.size());
        } else if (!knownChats.contains(eventChat)) {
            for (const auto &id : knownChats)
                QCOMPARE(chatRow(backend, id).value("preview").toString(), QString());
        }
    }

    void backendShowsIncomingSmsBeforeChatQueryListsIt() {
        BlueBubblesFixture server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.chats().size() == 1 && backend.live() && server.canPublish());

        const QString smsChat = "SMS;-;+46700000003";
        auto entry = BlueBubblesFixture::message("first-sms", "First text");
        entry.insert("chats", QJsonArray{BlueBubblesFixture::conversation(smsChat, "New SMS sender")});
        server.publish(entry);

        QTRY_COMPARE(backend.chats().size(), 2);
        const auto sms = chatRow(backend, smsChat);
        QCOMPARE(sms.value("title").toString(), QString("New SMS sender"));
        QCOMPARE(sms.value("preview").toString(), QString("First text"));
        QCOMPARE(backend.chats().first().toMap().value("id").toString(), smsChat);
        backend.openChat(smsChat);
        QTRY_VERIFY(!backend.loading());
        QCOMPARE(backend.messages().size(), 1);
        QCOMPARE(backend.messages().first().toMap().value("text").toString(), QString("First text"));
    }

    void backendCatchesUpOnFocusWithoutALiveEvent() {
        BlueBubblesFixture server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        backend.setWindowActive(true);
        QTRY_VERIFY(backend.chats().size() == 1 && backend.live());
        const QString id = BlueBubblesFixture::chatId;
        backend.openChat(id);
        QTRY_VERIFY(backend.messages().size() == 1 && !backend.loading());
        backend.setWindowActive(false);

        const auto entry = BlueBubblesFixture::message("missed", "Arrived while away",
                                                       QDateTime::currentMSecsSinceEpoch());
        server.history[id].prepend(entry);
        const auto requestsBefore = server.historyRequests.value(id);
        backend.setWindowActive(true);

        QTRY_VERIFY(server.historyRequests.value(id) > requestsBefore);
        QTRY_COMPARE(backend.messages().size(), 2);
        QCOMPARE(backend.messages().last().toMap().value("text").toString(), QString("Arrived while away"));
        QVERIFY(backend.live());

        const auto next = BlueBubblesFixture::message("missed-again", "Arrived while active",
                                                       entry.value("dateCreated").toInteger() + 1);
        server.history[id].prepend(next);
        QTRY_COMPARE_WITH_TIMEOUT(backend.messages().size(), 3, 12500);
        QCOMPARE(backend.messages().last().toMap().value("text").toString(), QString("Arrived while active"));
    }

    void backendCatchesUpInThePickerWithoutALiveEvent() {
        BlueBubblesFixture server;
        const QString smsChat = "SMS;-;+46700000004";
        const auto now = QDateTime::currentMSecsSinceEpoch();
        auto entry = BlueBubblesFixture::message("picker-sms", "New SMS in the picker", now);
        entry.insert("chats", QJsonArray{BlueBubblesFixture::conversation(smsChat, "Another sender")});
        server.recentMessages = {entry};
        QVERIFY(server.listen(QHostAddress::LocalHost));

        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        backend.setWindowActive(true);
        QTRY_VERIFY(backend.live() && backend.chats().size() == 2);

        QVERIFY(server.recentRequests > 0);
        const auto after = server.recentRequest.value("after").toInteger();
        QVERIFY(after > 0 && after < now);
        QVERIFY(server.recentRequest.value("with").toArray().contains("chats"));
        QVERIFY(server.historyRequests.isEmpty());
        QCOMPARE(chatRow(backend, smsChat).value("preview").toString(), QString("New SMS in the picker"));
    }

    void backendReconnectsAndReconcilesOpenChat() {
        BlueBubblesFixture server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Backend backend;
        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.live() && server.canPublish() && backend.chats().size() == 1);
        const QString id = BlueBubblesFixture::chatId;
        backend.openChat(id);
        QTRY_VERIFY(backend.messages().size() == 1 && !backend.loading());

        server.history[id].prepend(BlueBubblesFixture::message("while-offline", "During reconnect"));
        server.dropLiveSocket();
        QTRY_VERIFY(!backend.live());
        QTRY_VERIFY(backend.live() && server.canPublish());
        QTRY_COMPARE(backend.messages().size(), 2);
        QCOMPARE(backend.messages().last().toMap().value("text").toString(), QString("During reconnect"));
    }

    void wrongPasswordIsReportedWithoutItsValue() {
        BlueBubblesFixture server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        Backend backend;
        QVERIFY(backend.openConnection(server.url(), "private-test-value"));
        QTRY_VERIFY(!backend.error().isEmpty());
        QVERIFY(!backend.error().contains("private-test-value"));
        QCOMPARE(backend.chats().size(), 0);
    }

    void themeFallsBack() {
        QTemporaryDir dir;
        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#FFD60A"));
        QCOMPARE(theme.accentForeground(), QColor("black"));
        QVERIFY(!theme.light());
        QCOMPARE(theme.radius(), 0);
        QCOMPARE(theme.textSize(), 12);
    }

    void themeFollowsTextSizeOverrides() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.filePath("theme/shell.toml"), "[font]\nbase-size = 13\n"));
        Theme theme(dir.path());
        QCOMPARE(theme.textSize(), 13);
        QVERIFY(write(dir.filePath("shell.toml"), "[bar]\nbase-size = 20\n[font]\nbase-size = 17 # pixels\n"));
        QTRY_COMPARE(theme.textSize(), 17);
        QVERIFY(QFile::remove(dir.filePath("shell.toml")));
        QTRY_COMPARE(theme.textSize(), 13);
    }

    void themeReadsThePalette() {
        QTemporaryDir dir;
        QVERIFY(QDir(dir.path()).mkpath("theme"));
        QVERIFY(write(dir.path() + "/theme/colors.toml", "mode = \"light\"\n"
                                                         "theme_type = \"dark\"\n"
                                                         "accent = \"#112233\"\n"
                                                         "bg = #fafafa # paper\n"
                                                         "foreground = '#202020'\n"
                                                         "color1 = \"#aa0000\"\n"));

        Theme theme(dir.path());
        QCOMPARE(theme.accent(), QColor("#112233"));
        QCOMPARE(theme.accentForeground(), QColor("white"));
        QCOMPARE(theme.background(), QColor("#fafafa"));
        QCOMPARE(theme.foreground(), QColor("#202020"));
        QCOMPARE(theme.colors().value("red").value<QColor>(), QColor("#aa0000"));
        QVERIFY(theme.light());
    }

    void themeAsksHyprlandAgainOnlyWhenItReloads() {
        // The fake Hyprland lives outside the theme directory, whose changes
        // the Theme also follows.
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));

        // Once on start, and once more when the event socket connects.
        Theme theme(dir.path(), nullptr, command, events.fullServerName());
        QTRY_VERIFY(events.hasPendingConnections());
        QLocalSocket *hyprland = events.nextPendingConnection();
        QTRY_COMPARE(lines(hypr.filePath("calls")), 2);
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":10}"));
        QTest::qWait(300);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        // Events arrive in pieces; only a whole configreloaded line counts.
        hyprland->write("activewindow>>kitty,~\nconfigrel");
        hyprland->flush();
        QTest::qWait(100);
        QCOMPARE(lines(hypr.filePath("calls")), 2);
        hyprland->write("oaded>>\n");
        QTRY_COMPARE(theme.radius(), 10);
        QCOMPARE(lines(hypr.filePath("calls")), 3);
    }

    void themeReachesHyprlandOnceItListens() {
        QTemporaryDir dir, hypr;
        const QString command = fakeHyprctl(hypr.path());
        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":4}"));
        Theme theme(dir.path(), nullptr, command, hypr.filePath("events.sock"));
        QTRY_COMPARE(theme.radius(), 4);

        QVERIFY(write(hypr.filePath("response.json"), "{\"int\":8}"));
        QLocalServer events;
        QVERIFY(events.listen(hypr.filePath("events.sock")));
        QTRY_VERIFY_WITH_TIMEOUT(events.hasPendingConnections(), 5000);
        QTRY_COMPARE(theme.radius(), 8);
    }

    void translatorFallsBackToEnglish() {
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("en"));
        QVERIFY(translator.translate("Main", "Save").isNull());
    }

    void translatorFollowsTheLanguageFile() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "pt-BR\n"));
        QVERIFY(write(dir.path() + "/pt.json", R"({"Save": "Guardar", "Open": "Abrir"})"));
        QVERIFY(write(dir.path() + "/pt-BR.json", R"({"Save": "Salvar"})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.language(), QString("pt-BR"));
        QCOMPARE(translator.translate("Main", "Save"), QString("Salvar"));
        QCOMPARE(translator.translate("Main", "Open"), QString("Abrir"));
        QVERIFY(translator.translate("Main", "Quit").isNull());
    }

    void translatorSeesAFirstPick() {
        // Before the first pick there is no ~/.config/omarchy to watch.
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/da.json", R"({"Save": "Gem"})"));
        Translator translator(dir.path() + "/omarchy/language", dir.path());
        QVERIFY(QDir(dir.path()).mkpath("omarchy"));
        QVERIFY(write(dir.path() + "/omarchy/language", "da\n"));
        QTRY_COMPARE(translator.translate("Main", "Save"), QString("Gem"));
    }

    void translatorPicksPluralForms() {
        QTemporaryDir dir;
        QVERIFY(write(dir.path() + "/language", "ru\n"));
        QVERIFY(write(dir.path() + "/en.json", R"({"%n clips": {"one": "%n clip", "other": "%n clips"},
                                                   "%n files": {"one": "%n file", "other": "%n files"}})"));
        QVERIFY(write(dir.path() + "/ru.json", R"({"%n clips": {"one": "%n клип", "few": "%n клипа", "many": "%n клипов", "other": "%n клипа"}})"));

        Translator translator(dir.path() + "/language", dir.path());
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 21), QString("%n клип"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 22), QString("%n клипа"));
        QCOMPARE(translator.translate("Main", "%n clips", nullptr, 25), QString("%n клипов"));
        // An untranslated counted string falls back to English, with English rules.
        QCOMPARE(translator.translate("Main", "%n files", nullptr, 21), QString("%n files"));
    }

    void englishCatalogListsEveryString() {
        // en.json is what translators work from: every text the sources
        // translate is in it, as itself or, when counted, as its English
        // plural forms, and nothing else is.
        const QString sources = QFileInfo(QFINDTESTDATA("../src/Main.qml")).absolutePath();
        QStringList problems;
        const QMap<QString, bool> used = translatables(sources, &problems);
        const QJsonObject english = readCatalog(sources + "/i18n/en.json");
        for (auto it = used.begin(); it != used.end(); ++it) {
            const QJsonValue value = english.value(it.key());
            if (value.isUndefined())
                problems << "missing from en.json: " + it.key();
            else if (it.value() && (value.toObject().keys() != QStringList{"one", "other"}
                                    || value.toObject().value("other").toString() != it.key()))
                problems << "counted, so needs its one and other forms: " + it.key();
            else if (!it.value() && value.toString() != it.key())
                problems << "should be itself: " + it.key();
        }
        for (const QString &key : english.keys())
            if (!used.contains(key))
                problems << "in en.json but no source translates it: " + key;
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void catalogsMatchTheEnglishOne() {
        // A catalog may lack a string (it shows in English meanwhile), but what
        // it has translates something in en.json, with the same placeholders,
        // and a counted string has every form its language uses.
        const QString folder = QFileInfo(QFINDTESTDATA("../src/i18n/en.json")).absolutePath();
        const QJsonObject english = readCatalog(folder + "/en.json");
        QStringList problems;
        for (const QFileInfo &file : QDir(folder).entryInfoList({"*.json"}, QDir::Files)) {
            const QString code = file.completeBaseName();
            const QJsonObject catalog = readCatalog(file.filePath());
            if (catalog.isEmpty())
                problems << code + ": not a JSON object, or empty";
            // Some languages reach a form only at a million ("many" in French).
            QSet<QString> categories{"other", Translator::pluralCategory(code, 1000000)};
            for (long long n = 0; n <= 1000; ++n)
                categories << Translator::pluralCategory(code, n);
            for (auto it = catalog.begin(); it != catalog.end(); ++it) {
                const QString where = code + ": " + it.key() + ": ";
                const QJsonValue source = english.value(it.key());
                if (source.isUndefined()) {
                    problems << where + "not in en.json";
                } else if (source.isString()) {
                    if (!it.value().isString() || it.value().toString().isEmpty())
                        problems << where + "needs a translation";
                    else if (placeholders(it.value().toString()) != placeholders(it.key()))
                        problems << where + "has other placeholders than the English";
                } else {
                    const QJsonObject forms = it.value().toObject();
                    const QStringList wanted = placeholders(source.toObject().value("other").toString());
                    for (const QString &category : categories)
                        if (forms.value(category).toString().isEmpty())
                            problems << where + "needs its " + category + " form";
                    // A form other than "other" may say its number in words.
                    for (auto form = forms.begin(); form != forms.end(); ++form) {
                        const QStringList has = placeholders(form.value().toString());
                        QStringList needed = wanted;
                        if (form.key() != "other")
                            needed.removeIf([&](const QString &p) { return p.endsWith('n') && !has.contains(p); });
                        if (has != needed)
                            problems << where + form.key() + " has other placeholders than the English";
                    }
                }
            }
        }
        QVERIFY2(problems.isEmpty(), qPrintable(problems.join('\n')));
    }

    void windowShowsVideoAndFileAttachments() {
        const auto video = sampleVideo();
        QVERIFY2(!video.isEmpty(), "ffmpeg could not make the sample clip");
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        const auto removeTranslator = qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
        Theme theme(dir.path());
        Backend backend(nullptr, QCoreApplication::applicationFilePath());
        AttachmentMedia attachmentMedia(backend);
        AttachmentImages attachmentImages(backend, &attachmentMedia);
        ComposerEdits composerEdits;
        ConnectionSettings connection;
        SmartText smartText(nullptr, dir.path() + "/events", false);
        BlueBubblesFixture server;
        auto message = BlueBubblesFixture::message("media", {});
        message.insert("attachments", QJsonArray{
            QJsonObject{{"guid", "at_clip"}, {"mimeType", "video/mp4"}, {"transferName", "clip.mp4"},
                        {"totalBytes", video.size()}},
            QJsonObject{{"guid", "at_doc"}, {"mimeType", "application/pdf"}, {"transferName", "plan.pdf"},
                        {"totalBytes", 2048}},
        });
        server.history[BlueBubblesFixture::chatId] = {message};
        server.chats = {BlueBubblesFixture::conversation(BlueBubblesFixture::chatId, "Test conversation", message)};
        server.attachmentBodies.insert("at_clip", video);
        QVERIFY(server.listen(QHostAddress::LocalHost));

        QQmlApplicationEngine engine;
        engine.addImageProvider("attachments", attachmentImages.createProvider());
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("attachmentImages", &attachmentImages);
        engine.rootContext()->setContextProperty("attachmentMedia", &attachmentMedia);
        engine.rootContext()->setContextProperty("composerEdits", &composerEdits);
        engine.rootContext()->setContextProperty("connection", &connection);
        engine.rootContext()->setContextProperty("smartText", &smartText);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_COMPARE(backend.chats().size(), 1);
        backend.openChat(BlueBubblesFixture::chatId);
        QTRY_VERIFY(!backend.loading() && backend.messages().size() == 1);

        QTRY_VERIFY(item(window->contentItem(), "inlineVideoPoster", true));
        auto *poster = item(window->contentItem(), "inlineVideoPoster", true);
        QTRY_COMPARE(poster->property("status").toInt(), 1);
        QVERIFY(item(window->contentItem(), "videoPlayBadge", true));
        QVERIFY(!item(window->contentItem(), "inlineMessageImage", true));
        auto *fileName = item(window->contentItem(), "fileAttachmentName", true);
        QVERIFY(fileName);
        QCOMPARE(fileName->property("text").toString(), QString("plan.pdf"));

        // The player window loads Qt Multimedia only now, with the first video.
        auto *player = window->findChild<QQuickWindow *>("mediaWindow");
        QVERIFY(player);
        QVERIFY(!item(player->contentItem(), "mediaPlayerView"));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          poster->mapToScene(QPointF(poster->width() / 2, poster->height() / 2)).toPoint());
        QTRY_VERIFY(player->isVisible() && !window->isVisible());
        QCOMPARE(attachmentMedia.id(), QString("at_clip"));
        QTRY_VERIFY(!attachmentMedia.source().isEmpty());
        QTRY_VERIFY(item(player->contentItem(), "mediaPlayerView"));
        auto *media = player->findChild<QObject *>("mediaPlayer");
        QVERIFY(media);
        QTRY_VERIFY2(media->property("duration").toLongLong() > 0,
                     qPrintable(media->property("errorString").toString()));
        QCOMPARE(item(player->contentItem(), "mediaTitle")->property("text").toString(), QString("clip.mp4"));
        QTRY_COMPARE(media->property("playbackState").toInt(), 1);
        // Offscreen windows use the software renderer, which draws no video,
        // so check that decoded frames reach the output instead.
        auto *videoOutput = item(player->contentItem(), "mediaVideo");
        QVERIFY(videoOutput && videoOutput->isVisible());
        auto *sink = videoOutput->property("videoSink").value<QVideoSink *>();
        QVERIFY(sink);
        QTRY_VERIFY(sink->videoSize() == QSize(320, 240));
        QTest::keyClick(player, Qt::Key_Space);
        QTRY_COMPARE(media->property("playbackState").toInt(), 2);

        QTest::keyClick(player, Qt::Key_Escape);
        QTRY_VERIFY(!player->isVisible() && window->isVisible());
        QVERIFY(attachmentMedia.id().isEmpty() && attachmentMedia.source().isEmpty());
        QTRY_VERIFY(media->property("source").toUrl().isEmpty());
        QCOMPARE(server.attachmentRequests.value("at_clip"), 1);
        QCOMPARE(server.attachmentRequests.value("at_doc"), 0);
        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
    }

    void windowLoadsAndAnswersTheKeyboard() {
        // A temp language and theme, so the test never depends on the desktop's.
        QTemporaryDir dir;
        Translator translator(dir.path() + "/language");
        QCoreApplication::installTranslator(&translator);
        Theme theme(dir.path());
        Backend backend(nullptr, QCoreApplication::applicationFilePath());
        AttachmentMedia attachmentMedia(backend);
        AttachmentImages attachmentImages(backend, &attachmentMedia);
        ComposerEdits composerEdits;
        ConnectionSettings connection;
        SmartText smartText(nullptr, dir.path() + "/events", false);
        BlueBubblesFixture server;
        const QString notificationChat = "iMessage;-;notification@example.invalid";
        server.chats.append(BlueBubblesFixture::conversation(notificationChat, "Notification chat"));
        const QString link = "https://example.invalid/page?q=one&next=two";
        auto withPhoto = BlueBubblesFixture::message("initial", link, 1700000008000LL);
        withPhoto.insert("handle", QJsonObject{{"displayName", "Nora"}});
        withPhoto.insert("attachments", QJsonArray{QJsonObject{{"guid", "at_inline"}, {"mimeType", "image/png"}}});
        server.history[BlueBubblesFixture::chatId] = {
            withPhoto, tapback("photo-reaction", 2001, "viewer@example.invalid", 1700000009000LL),
        };
        auto secondMessage = BlueBubblesFixture::message("second-chat", link);
        secondMessage.insert("attachments", withPhoto.value("attachments"));
        server.history[notificationChat] = {secondMessage};
        server.attachmentBodies.insert("at_inline", samplePng());
        server.fullAttachmentBodies.insert("at_inline", samplePng(1280, 800));
        QVERIFY(!server.attachmentBodies.value("at_inline").isEmpty());
        QVERIFY(!server.fullAttachmentBodies.value("at_inline").isEmpty());
        server.contacts = {QJsonObject{{"displayName", "Test Person"},
                                       {"avatar", QString::fromLatin1(samplePng(48, 48).toBase64())},
                                       {"emails", QJsonArray{QJsonObject{{"address", "test@example.invalid"}}}}}};
        QVERIFY(server.listen(QHostAddress::LocalHost));

        QQmlApplicationEngine engine;
        engine.addImageProvider("attachments", attachmentImages.createProvider());
        engine.addImageProvider("avatars", backend.createAvatarProvider());
        QStringList warnings;
        connect(&engine, &QQmlEngine::warnings, this, [&](const QList<QQmlError> &errors) {
            for (const auto &error : errors)
                warnings << error.toString();
        });
        engine.rootContext()->setContextProperty("translator", &translator);
        engine.rootContext()->setContextProperty("theme", &theme);
        engine.rootContext()->setContextProperty("backend", &backend);
        engine.rootContext()->setContextProperty("attachmentImages", &attachmentImages);
        engine.rootContext()->setContextProperty("attachmentMedia", &attachmentMedia);
        engine.rootContext()->setContextProperty("composerEdits", &composerEdits);
        engine.rootContext()->setContextProperty("connection", &connection);
        engine.rootContext()->setContextProperty("smartText", &smartText);
        engine.load(QUrl("qrc:/Main.qml"));
        QVERIFY(!engine.rootObjects().isEmpty());
        auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        window->show();
        QVERIFY(QTest::qWaitForWindowExposed(window));
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));

        auto *address = item(window->contentItem(), "serverUrlField");
        auto *password = item(window->contentItem(), "passwordField");
        QVERIFY(address && address->isVisible());
        QVERIFY(password && password->isVisible());
        const auto click = [window](QQuickItem *target) {
            const auto center = QPointF(target->width() / 2, target->height() / 2);
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, target->mapToScene(center).toPoint());
        };
        auto *telegramSetup = item(window->contentItem(), "telegramSetupButton", true);
        QVERIFY(telegramSetup);
        click(telegramSetup);
        auto *connectionDialog = window->findChild<QObject *>("connectionDialog");
        QVERIFY(connectionDialog);
        QTRY_VERIFY(connectionDialog->property("opened").toBool());
        auto *telegramToggle = item(window->contentItem(), "telegramToggleButton", true);
        QVERIFY(telegramToggle);
        click(telegramToggle);
        QTRY_VERIFY(backend.telegramConnected());
        QVERIFY(!backend.blueBubblesConfigured());
        QVERIFY(QMetaObject::invokeMethod(connectionDialog, "close"));
        QTRY_VERIFY(!connectionDialog->property("visible").toBool());
        auto *telegramList = item(window->contentItem(), "chatList", true);
        QVERIFY(telegramList);
        QTRY_COMPARE(telegramList->property("count").toInt(), 1);
        QTRY_VERIFY(telegramList->property("currentItem").value<QQuickItem *>());
        auto *telegramRow = telegramList->property("currentItem").value<QQuickItem *>();
        QVERIFY(telegramRow->property("service").toString().isEmpty());
        click(telegramRow);
        QTRY_COMPARE(backend.chatId(), QString(TelegramFixture::chatId));
        QTRY_VERIFY(item(window->contentItem(), "composer", true));
        backend.disconnectTelegram();
        QTRY_VERIFY(address->isVisible() && !backend.configured());

        QVERIFY(backend.openConnection(server.url(), BlueBubblesFixture::password));
        QTRY_VERIFY(backend.chats().size() == 2 && backend.live() && !backend.loading());
        const auto openNotificationChat = [window](const QString &id) {
            return QMetaObject::invokeMethod(window, "openNotificationChat", Q_ARG(QVariant, QVariant(id)));
        };
        const auto frameColor = [&window](const QString &name) {
            const auto *background = item(window->contentItem(), name);
            const auto *border = background ? background->property("border").value<QObject *>() : nullptr;
            return border ? border->property("color").value<QColor>() : QColor();
        };
        const auto neutralFrame = window->property("divider").value<QColor>();
        auto *search = item(window->contentItem(), "chatSearch");
        QVERIFY(search && neutralFrame.isValid());
        auto *list = item(window->contentItem(), "chatList");
        QTRY_VERIFY(list && list->isVisible() && list->hasActiveFocus() && !search->isVisible());
        QTRY_VERIFY(list->property("currentItem").value<QQuickItem *>());
        // Shortcuts only reach the active window. After the setup above, macOS
        // can briefly leave it inactive, and the resize keys then do nothing.
        window->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(window));
        const auto initialSize = window->size();
        const QSize resizeStep(36, 48);
#ifdef Q_OS_MACOS
        constexpr auto resizeModifiers = Qt::ControlModifier | Qt::AltModifier;
#else
        constexpr auto resizeModifiers = Qt::ControlModifier;
#endif
        const auto selectedChat = list->property("currentIndex").toInt();
        QTest::keyClick(window, Qt::Key_Up, resizeModifiers);
        QTRY_COMPARE(window->size(), initialSize + resizeStep);
        QCOMPARE(list->property("currentIndex").toInt(), selectedChat);
        QTest::keyClick(window, Qt::Key_Down, resizeModifiers);
        QTRY_COMPARE(window->size(), initialSize);
        QCOMPARE(list->property("currentIndex").toInt(), selectedChat);
        backend.setTextZoom(0);
        const auto baseTextSize = window->property("textSize").toInt();
        QTest::keyClick(window, Qt::Key_Plus, Qt::ControlModifier);
        QTRY_COMPARE(backend.textZoom(), 1);
        QTest::keyClick(window, Qt::Key_Equal, Qt::ControlModifier);
        QTRY_COMPARE(backend.textZoom(), 2);
        QCOMPARE(window->property("textSize").toInt(), baseTextSize + 2);
        QTest::keyClick(window, Qt::Key_Minus, Qt::ControlModifier);
        QTRY_COMPARE(backend.textZoom(), 1);
        QTest::keyClick(window, Qt::Key_0, Qt::ControlModifier);
        QTRY_COMPARE(backend.textZoom(), 0);
        QCOMPARE(window->property("textSize").toInt(), baseTextSize);
        QVERIFY(list->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Down);
        QTRY_VERIFY(list->property("currentIndex").toInt() != selectedChat);
        QTest::keyClick(window, Qt::Key_Up);
        QTRY_COMPARE(list->property("currentIndex").toInt(), selectedChat);
        QCOMPARE(window->size(), initialSize);

        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(search->isVisible() && search->hasActiveFocus());
        QCOMPARE(frameColor("chatSearchBackground"), neutralFrame);
        QVERIFY(search->property("cursorVisible").toBool());
        for (const char key : QByteArray("notif"))
            QTest::keyClick(window, key);
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!search->isVisible() && list->isVisible() && list->hasActiveFocus());
        QCOMPARE(search->property("text").toString(), QString());
        QTRY_COMPARE(list->property("count").toInt(), 2);
        // Ctrl+K opens the search-and-commands palette rather than the field.
        auto *listPalette = window->findChild<QObject *>("palette");
        QVERIFY(listPalette);
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(listPalette->property("opened").toBool());
        QVERIFY(!search->isVisible());
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!listPalette->property("visible").toBool() && list->hasActiveFocus());

        auto *row = list->property("currentItem").value<QQuickItem *>();
        QTRY_VERIFY(row->isVisible() && row->width() > 0 && row->height() > 0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          row->mapToScene(QPointF(row->width() / 2, row->height() / 2)).toPoint());
        QTRY_COMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        auto *composer = item(window->contentItem(), "composer");
        QVERIFY(composer && composer->isVisible());
        QTRY_VERIFY(composer->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(list->isVisible() && search->isVisible() && search->hasActiveFocus());
        QVERIFY(backend.chatId().isEmpty());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QTRY_VERIFY(!search->isVisible() && composer->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_Up, resizeModifiers);
        QTRY_COMPARE(window->size(), initialSize + resizeStep);
        QTest::keyClick(window, Qt::Key_Down, resizeModifiers);
        QTRY_COMPARE(window->size(), initialSize);
        const auto minimumSize = window->minimumSize();
        window->resize(minimumSize + QSize(4, 4));
        QTest::keyClick(window, Qt::Key_Down, resizeModifiers);
        QTRY_COMPARE(window->size(), minimumSize);
        QTest::keyClick(window, Qt::Key_Down, resizeModifiers);
        QCOMPARE(window->size(), minimumSize);
        window->resize(initialSize);
        QTRY_VERIFY(composer->hasActiveFocus());
        QCOMPARE(frameColor("composerBackground"), neutralFrame);
        QVERIFY(composer->property("cursorVisible").toBool());
        QTRY_VERIFY(item(window->contentItem(), "inlineMessageImage"));
        QTRY_COMPARE(item(window->contentItem(), "inlineMessageImage")->property("status").toInt(), 1);
        QVERIFY(item(window->contentItem(), "inlineMessageImage")->isVisible());
        QCOMPARE(theme.radius(), 0);
        const auto *bubble = item(window->contentItem(), "messageBubble", true);
        QVERIFY(bubble);
        QCOMPARE(bubble->property("radius").toReal(), 8.0);

        const auto originalTitle = backend.chatTitle();
        auto *aliasDialog = window->findChild<QObject *>("settingsDialog");
        const auto *aliasButton = item(window->contentItem(), "settingsButton", true);
        QVERIFY(aliasDialog && aliasButton);
        QTest::keyClick(window, Qt::Key_F2);
        QTRY_VERIFY(aliasDialog->property("opened").toBool());
        auto *aliasField = item(window->contentItem(), "contactAliasField", true);
        QVERIFY(aliasField);
        QTRY_VERIFY(aliasField->hasActiveFocus());
        QCOMPARE(aliasField->property("text").toString(), QString());
        for (const char letter : QByteArray("lisa"))
            QTest::keyClick(window, letter);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!aliasDialog->property("visible").toBool());
        QCOMPARE(backend.chatTitle(), QString("lisa"));
        QTRY_VERIFY(composer->hasActiveFocus());

        const auto aliasButtonCenter = QPointF(aliasButton->width() / 2, aliasButton->height() / 2);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, aliasButton->mapToScene(aliasButtonCenter).toPoint());
        QTRY_VERIFY(aliasDialog->property("opened").toBool());
        QCOMPARE(aliasField->property("text").toString(), QString("lisa"));
        QTest::keyClick(window, 'x');
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!aliasDialog->property("visible").toBool());
        QCOMPARE(backend.chatTitle(), QString("lisa"));
        QTRY_VERIFY(composer->hasActiveFocus());

        QTest::keyClick(window, Qt::Key_F2);
        QTRY_VERIFY(aliasDialog->property("opened").toBool());
        const auto *removeAliasButton = item(window->contentItem(), "removeAliasButton", true);
        QVERIFY(removeAliasButton);
        const auto removeCenter = QPointF(removeAliasButton->width() / 2, removeAliasButton->height() / 2);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, removeAliasButton->mapToScene(removeCenter).toPoint());
        QTRY_VERIFY(!aliasDialog->property("visible").toBool());
        QCOMPARE(backend.chatTitle(), originalTitle);
        QTRY_VERIFY(composer->hasActiveFocus());

        RecordingUrlHandler browser;
        QDesktopServices::setUrlHandler("https", &browser, "record");
        const auto restoreBrowser = qScopeGuard([] { QDesktopServices::unsetUrlHandler("https"); });
        const auto *body = item(window->contentItem(), "messageBodyText");
        QVERIFY(body && body->isVisible());
        const QPointF linkPosition(12, body->property("font").value<QFont>().pixelSize() / 2.0);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, body->mapToScene(linkPosition).toPoint());
        QTRY_COMPARE(browser.opened, QUrl(link));

        const auto *thumbnail = item(window->contentItem(), "inlineMessageImage");
        QVERIFY(thumbnail);
        const auto thumbnailCenter = QPointF(thumbnail->width() / 2, thumbnail->height() / 2);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, thumbnail->mapToScene(thumbnailCenter).toPoint());
        auto *viewer = window->findChild<QQuickWindow *>("fullImageWindow");
        QVERIFY(viewer);
        QTRY_VERIFY(viewer->isVisible() && !window->isVisible());
        auto *photo = item(viewer->contentItem(), "fullImagePhoto");
        QVERIFY(photo);
        QTRY_COMPARE(photo->property("status").toInt(), 1);
        QCOMPARE(photo->property("sourceSize").toSize(), QSize(1280, 800));
        auto *sizeButton = item(viewer->contentItem(), "imageSizeButton");
        QVERIFY(sizeButton && sizeButton->isVisible());
        const auto sizeButtonCenter = QPointF(sizeButton->width() / 2, sizeButton->height() / 2);
        QTest::mouseClick(viewer, Qt::LeftButton, Qt::NoModifier, sizeButton->mapToScene(sizeButtonCenter).toPoint());
        QTRY_COMPARE(photo->size(), QSizeF(1280, 800));
        QTest::keyClick(viewer, Qt::Key_Escape);
        QTRY_VERIFY(!viewer->isVisible() && window->isVisible());
        QVERIFY(attachmentImages.fullSource().isEmpty());
        QTRY_VERIFY(composer->hasActiveFocus());

        const auto *reopenedThumbnail = item(window->contentItem(), "inlineMessageImage", true);
        QVERIFY(reopenedThumbnail);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          reopenedThumbnail->mapToScene(thumbnailCenter).toPoint());
        QTRY_VERIFY(viewer->isVisible() && !window->isVisible());
        QVERIFY(openNotificationChat(notificationChat));
        QTRY_VERIFY(!viewer->isVisible() && window->isVisible());
        QCOMPARE(backend.chatId(), notificationChat);
        QVERIFY(attachmentImages.fullSource().isEmpty());
        QVERIFY(openNotificationChat(BlueBubblesFixture::chatId));
        QTRY_COMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QTRY_VERIFY(!backend.loading());
        QTRY_VERIFY(composer->hasActiveFocus());

        QTRY_VERIFY(item(window->contentItem(), "messageReactions"));
        auto *reactions = item(window->contentItem(), "messageReactions");
        QTRY_VERIFY(reactions->isVisible());
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTRY_VERIFY(!reactions->isVisible());
        QTest::keyClick(window, Qt::Key_R, Qt::ControlModifier);
        QTRY_VERIFY(reactions->isVisible());

        server.publish(replyMessage("photo-reply", "Nice photo", "initial", 1700000009500LL));
        QTRY_VERIFY(item(window->contentItem(), "messageReply", true));
        const auto *quote = item(window->contentItem(), "messageReply", true);
        const auto *quoteSender = item(window->contentItem(), "messageReplySender", true);
        const auto *quoteText = item(window->contentItem(), "messageReplyText", true);
        const auto *replyBody = item(quote->parentItem(), "messageBodyText", true);
        QVERIFY(quoteSender && quoteText && replyBody);
        QCOMPARE(quoteSender->property("text").toString(), QString("Nora"));
        QCOMPARE(quoteText->property("text").toString(), link);
        QCOMPARE(replyBody->property("text").toString(), MessageLinks::styledText("Nice photo"));
        QCOMPARE(quoteText->property("lineCount").toInt(), 1);
        QVERIFY(quote->mapToScene(QPointF(0, quote->height())).y() <= replyBody->mapToScene({}).y());

        const auto timestampVisible = [&] {
            const auto *timestamp = item(window->contentItem(), "messageTimestamp");
            return timestamp && timestamp->isVisible();
        };
        QTRY_VERIFY(!timestampVisible());
        QTest::keyClick(window, Qt::Key_T, Qt::ControlModifier);
        QTRY_VERIFY(timestampVisible());
        QTest::keyClick(window, Qt::Key_T, Qt::ControlModifier);
        QTRY_VERIFY(!timestampVisible());

        const auto typeInComposer = [window](const QByteArray &keys) {
            for (const char key : keys)
                QTest::keyClick(window, key);
        };
        typeInComposer(":)");
        QTRY_COMPARE(composer->property("text").toString(), QStringLiteral("🙂"));
        QTest::keyClick(window, Qt::Key_Z, Qt::ControlModifier);
        QTRY_COMPARE(composer->property("text").toString(), QStringLiteral(":)"));
        QVERIFY(composer->setProperty("text", QStringLiteral("Hi  there :)")));
        QCOMPARE(composer->property("text").toString(), QStringLiteral("Hi  there :)"));
        QVERIFY(composer->setProperty("cursorPosition", 3));
        typeInComposer(":-)");
        QTRY_COMPARE(composer->property("text").toString(), QStringLiteral("Hi 🙂 there :)"));
        QCOMPARE(composer->property("cursorPosition").toInt(), 5);
        QVERIFY(composer->setProperty("text", QString{}));
        typeInComposer("https://example.invalid/:) x:D");
        QCOMPARE(composer->property("text").toString(), QStringLiteral("https://example.invalid/:) x:D"));
        QVERIFY(composer->setProperty("text", QString{}));

        server.failSend = true;
        server.deferSend = true;
        for (const char key : QByteArray("Test"))
            QTest::keyClick(window, key);
        QTest::keyClick(window, Qt::Key_Left);
        QCOMPARE(composer->property("cursorPosition").toInt(), 3);
        QTest::keyClick(window, Qt::Key_Right);
        QCOMPARE(composer->property("cursorPosition").toInt(), 4);
        QCOMPARE(window->size(), initialSize);
        QTest::keyClick(window, Qt::Key_Return);
        QCOMPARE(composer->property("text").toString(), QString());
        QTRY_COMPARE(server.sends, 1);
        QVERIFY(backend.sending());
        server.completeSend();
        QTRY_VERIFY(!backend.sending());
        QCOMPARE(composer->property("text").toString(), QString("Test"));
        server.failSend = false;
        server.deferSend = false;
        QTest::keyClick(window, Qt::Key_Return, Qt::ShiftModifier);
        typeInComposer("<3");
        QTRY_COMPARE(composer->property("text").toString(), QStringLiteral("Test\n❤️"));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(server.sends, 2);
        QCOMPARE(server.sent.value("message").toString(), QStringLiteral("Test\n❤️"));
        QCOMPARE(server.sent.value("chatGuid").toString(), QString(BlueBubblesFixture::chatId));
        QTRY_COMPARE(composer->property("text").toString(), QString());

        for (const char key : QByteArray("Draft"))
            QTest::keyClick(window, key);
        auto *hide = item(window->contentItem(), "hideButton");
        QVERIFY(hide && hide->isVisible());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          hide->mapToScene(QPointF(hide->width() / 2, hide->height() / 2)).toPoint());
        QTRY_VERIFY(!window->isVisible() && backend.live());
        QVERIFY(openNotificationChat(notificationChat));
        QTRY_VERIFY(window->isVisible());
        QCOMPARE(backend.chatId(), notificationChat);
        QVERIFY(openNotificationChat(BlueBubblesFixture::chatId));
        QVERIFY(QTest::qWaitForWindowActive(window));
        QCOMPARE(composer->property("text").toString(), QString("Draft"));

        const auto singleChatSize = window->size();
        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QTRY_VERIFY(list->isVisible() && list->hasActiveFocus() && !search->isVisible());
        QTest::keyClick(window, Qt::Key_F, Qt::ControlModifier);
        QTRY_VERIFY(search->isVisible() && search->hasActiveFocus());
        QCOMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QTest::keyClick(window, 'z');
        QTRY_COMPARE(list->property("count").toInt(), 0);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(list->isVisible() && list->hasActiveFocus() && !search->isVisible());
        QTRY_COMPARE(list->property("count").toInt(), 1);
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!list->isVisible() && composer->hasActiveFocus());
        QCOMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QCOMPARE(backend.panes().size(), 1);

        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QTRY_VERIFY(list->isVisible() && list->hasActiveFocus() && !search->isVisible());
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.chatId(), notificationChat);
        QTRY_COMPARE(backend.panes().size(), 2);
        QTRY_VERIFY(composer->hasActiveFocus());
        QCOMPARE(composer->property("text").toString(), QString());
        QCOMPARE(window->size(), singleChatSize);
        auto *firstList = item(window->contentItem(), "messageList", true);
        auto *secondList = item(window->contentItem(), "secondMessageList", true);
        QVERIFY(firstList && secondList);
        QTRY_VERIFY(firstList->height() > 0 && secondList->height() > 0);
        QVERIFY(firstList->mapToScene(QPointF(0, firstList->height())).y() <= secondList->mapToScene({}).y());

        const auto firstBody = firstList->mapToScene({firstList->width() - 20, firstList->height() / 2}).toPoint();
        const auto dragEnd = firstList->mapToScene({firstList->width() - 20, firstList->height() / 4}).toPoint();
        QTest::mousePress(window, Qt::LeftButton, Qt::NoModifier, firstBody);
        QTest::mouseMove(window, dragEnd);
        QTest::mouseRelease(window, Qt::LeftButton, Qt::NoModifier, dragEnd);
        QTRY_VERIFY(!firstList->property("moving").toBool());
        QCOMPARE(backend.chatId(), notificationChat);

        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, firstBody);
        QTRY_COMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QTRY_VERIFY(composer->hasActiveFocus());
        QCOMPARE(composer->property("text").toString(), QString("Draft"));

        QTRY_VERIFY(item(secondList, "messageBodyText", true));
        QVERIFY(QMetaObject::invokeMethod(secondList, "positionViewAtEnd"));
        const auto *splitLink = item(secondList, "messageBodyText", true);
        QVERIFY(secondList->contains(secondList->mapFromItem(splitLink, linkPosition)));
        browser.opened.clear();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, splitLink->mapToScene(linkPosition).toPoint());
        QTRY_COMPARE(browser.opened, QUrl(link));
        QTRY_COMPARE(backend.chatId(), notificationChat);
        QTRY_VERIFY(composer->hasActiveFocus());
        QCOMPARE(composer->property("text").toString(), QString());

        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, firstBody);
        QTRY_COMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QTRY_VERIFY(item(secondList, "inlineMessageImage", true));
        const auto *splitThumbnail = item(secondList, "inlineMessageImage", true);
        const auto photoInList = splitThumbnail->mapRectToItem(secondList, QRectF({}, splitThumbnail->size()));
        const auto visiblePhoto = photoInList.intersected(QRectF({}, secondList->size()));
        QVERIFY(!visiblePhoto.isEmpty());
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          secondList->mapToScene(visiblePhoto.center()).toPoint());
        QTRY_VERIFY(viewer->isVisible() && !window->isVisible());
        QTest::keyClick(viewer, Qt::Key_Escape);
        QTRY_VERIFY(!viewer->isVisible() && window->isVisible());
        QCOMPARE(backend.chatId(), notificationChat);

        auto *firstHeader = item(window->contentItem(), "firstPaneHeader", true);
        QVERIFY(firstHeader);
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          firstHeader->mapToScene(QPointF(firstHeader->width() / 2, firstHeader->height() / 2)).toPoint());
        QTRY_COMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QTRY_VERIFY(composer->hasActiveFocus());
        QCOMPARE(composer->property("text").toString(), QString("Draft"));

        // Leave room for the tall image row and its reply preview while checking the arrow.
        const auto initialSecondHeight = secondList->height();
        window->resize(singleChatSize + QSize(0, 96));
        QTRY_VERIFY(secondList->height() > initialSecondHeight);
        const auto secondHeightWithoutPreview = secondList->height();
        const auto openSplitReply = [&] {
            QTRY_COMPARE(secondList->height(), secondHeightWithoutPreview);
            QVERIFY(QMetaObject::invokeMethod(secondList, "positionViewAtEnd"));
            QTRY_VERIFY(item(secondList, "messageReplyButton", true));
            auto *arrow = item(secondList, "messageReplyButton", true);
            const auto *bubble = item(arrow->parentItem(), "messageBubble", true);
            QVERIFY(bubble);
            QVERIFY(arrow->mapToScene({}).x() > bubble->mapToScene({bubble->width(), 0}).x());
            const auto visibleArea = [secondList](const QQuickItem *target) {
                return target->mapRectToItem(secondList, QRectF({}, target->size()))
                    .intersected(QRectF({}, secondList->size()));
            };
            QTRY_VERIFY(visibleArea(arrow).height() >= 8 && visibleArea(arrow).width() >= 8);
            const auto buttonCenter = secondList->mapToScene(visibleArea(arrow).center()).toPoint();
            const auto bubbleCenter = secondList->mapToScene(visibleArea(bubble).center()).toPoint();
            const auto composerCenter = composer->mapToScene({composer->width() / 2, composer->height() / 2}).toPoint();
            QTest::mouseMove(window, composerCenter);
            QTRY_COMPARE(arrow->opacity(), 0.0);
            QTest::mouseMove(window, bubbleCenter);
            QTRY_COMPARE(arrow->opacity(), 1.0);
            QTest::mouseMove(window, composerCenter);
            QTRY_COMPARE(arrow->opacity(), 0.0);
            QTest::mouseMove(window, buttonCenter);
            QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier, buttonCenter);
            QTRY_COMPARE(backend.chatId(), notificationChat);
            QTRY_VERIFY(composer->hasActiveFocus());
            QTRY_VERIFY(item(window->contentItem(), "replyDraftPreview", true));
        };
        openSplitReply();
        auto *cancelReply = item(window->contentItem(), "cancelReplyButton", true);
        QVERIFY(cancelReply);
        click(cancelReply);
        QTRY_VERIFY(!item(window->contentItem(), "replyDraftPreview", true));
        QCOMPARE(composer->property("text").toString(), QString());
        openSplitReply();

        const auto sendsBeforeReply = server.sends;
        server.failSend = true;
        server.deferSend = true;
        typeInComposer("Okay");
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(server.sends, sendsBeforeReply + 1);
        QCOMPARE(server.sent.value("chatGuid").toString(), notificationChat);
        QCOMPARE(server.sent.value("selectedMessageGuid").toString(), QString("second-chat"));
        QTRY_VERIFY(!item(window->contentItem(), "replyDraftPreview", true));
        server.completeSend();
        QTRY_COMPARE(composer->property("text").toString(), QString("Okay"));
        QTRY_VERIFY(item(window->contentItem(), "replyDraftPreview", true));

        server.failSend = false;
        server.deferSend = false;
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(server.sends, sendsBeforeReply + 2);
        QTRY_VERIFY(!backend.sending());
        QCOMPARE(server.sent.value("selectedMessageGuid").toString(), QString("second-chat"));
        QTRY_VERIFY(!item(window->contentItem(), "replyDraftPreview", true));

        const auto *secondContent = secondList->property("contentItem").value<QQuickItem *>();
        QVERIFY(secondContent);
        const auto outgoingReply = [secondContent]() -> QQuickItem * {
            for (auto *row : secondContent->childItems()) {
                if (row->property("outgoing").toBool())
                    return item(row, "messageReplyButton", true);
            }
            return nullptr;
        };
        QTRY_VERIFY(outgoingReply());
        const auto *outgoingArrow = outgoingReply();
        const auto *outgoingBubble = item(outgoingArrow->parentItem(), "messageBubble", true);
        QVERIFY(outgoingBubble);
        QVERIFY(outgoingArrow->mapToScene({outgoingArrow->width(), 0}).x() < outgoingBubble->mapToScene({}).x());

        // Copy sits just beyond Reply and puts the message's text on the clipboard.
        const auto copyInView = [secondContent, secondList]() -> QQuickItem * {
            for (auto *row : secondContent->childItems()) {
                auto *copy = item(row, "messageCopyButton", true);
                if (!copy || row->property("modelData").toMap().value("text").toString().isEmpty())
                    continue;
                const auto area = copy->mapRectToItem(secondList, QRectF({}, copy->size()));
                if (QRectF({}, secondList->size()).contains(area))
                    return copy;
            }
            return nullptr;
        };
        QTRY_VERIFY(copyInView());
        auto *copyButton = copyInView();
        auto *copyRow = copyButton->parentItem();
        const auto copiedText = copyRow->property("modelData").toMap().value("text").toString();
        const auto *copyBubble = item(copyRow, "messageBubble", true);
        const auto *copyReply = item(copyRow, "messageReplyButton", true);
        QVERIFY(copyBubble);
        if (copyRow->property("senderRight").toBool()) {
            QVERIFY(copyButton->mapToScene({copyButton->width(), 0}).x() < copyBubble->mapToScene({}).x());
            if (copyReply)
                QVERIFY(copyButton->mapToScene({copyButton->width(), 0}).x() <= copyReply->mapToScene({}).x());
        } else {
            QVERIFY(copyButton->mapToScene({}).x() > copyBubble->mapToScene({copyBubble->width(), 0}).x());
            if (copyReply)
                QVERIFY(copyButton->mapToScene({}).x() >= copyReply->mapToScene({copyReply->width(), 0}).x());
        }
        QGuiApplication::clipboard()->clear();
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          copyButton->mapToScene({copyButton->width() / 2, copyButton->height() / 2}).toPoint());
        QTRY_COMPARE(QGuiApplication::clipboard()->text(), copiedText);
        QVERIFY(copyButton->property("copied").toBool());
        QCOMPARE(copyButton->opacity(), 1.0);
        QTRY_VERIFY_WITH_TIMEOUT(!copyButton->property("copied").toBool(), 3000);

        click(firstHeader);
        QTRY_COMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QTRY_VERIFY(composer->hasActiveFocus());
        QCOMPARE(composer->property("text").toString(), QString("Draft"));
        window->resize(singleChatSize);
        QTest::keyClick(window, Qt::Key_D, Qt::ControlModifier);
        QTRY_COMPARE(backend.panes().size(), 1);
        QTRY_VERIFY(!item(window->contentItem(), "secondMessageList", true));
        QCOMPARE(backend.chatId(), QString(BlueBubblesFixture::chatId));
        QCOMPARE(window->size(), singleChatSize);

        auto *help = window->findChild<QObject *>("help");
        QVERIFY(help);
        QTest::keyClick(window, Qt::Key_F1);
        QTRY_VERIFY(help->property("opened").toBool());
        // A Material popup animates out: `opened` drops at once, `visible` after.
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!help->property("visible").toBool());

        // Ctrl+K finds a conversation by name and opens it; Esc closes it unused.
        auto *palette = window->findChild<QObject *>("palette");
        QVERIFY(palette);
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        QTRY_VERIFY(item(window->contentItem(), "paletteField", true));
        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(!palette->property("visible").toBool());
        QTRY_VERIFY(composer->hasActiveFocus());
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        for (const char key : QByteArray("notification"))
            QTest::keyClick(window, key);
        QTRY_VERIFY(!palette->property("results").toList().isEmpty());
        QCOMPARE(palette->property("results").toList().first().toMap().value("kind").toString(), QString("chat"));
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_COMPARE(backend.chatId(), notificationChat);
        QTRY_VERIFY(!palette->property("visible").toBool());

        QTest::keyClick(window, Qt::Key_Escape);
        QTRY_VERIFY(backend.chatId().isEmpty());
        QTRY_VERIFY(item(window->contentItem(), "chatFilter_all"));
        // Ctrl+Shift+A hides the avatars and shows them again.
        const auto avatarShown = [&] {
            const auto *avatar = item(window->contentItem(), "chatRowAvatar", true);
            return avatar && avatar->isVisible();
        };
        QTRY_VERIFY(avatarShown());
        // The contact's photo replaces the initials once it loads.
        QTRY_VERIFY(item(window->contentItem(), "avatarPhoto", true));
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(!avatarShown());
        QVERIFY(!backend.showAvatars());
        QTest::keyClick(window, Qt::Key_A, Qt::ControlModifier | Qt::ShiftModifier);
        QTRY_VERIFY(avatarShown());
        QTRY_VERIFY(list->hasActiveFocus() && !search->isVisible());

        // A question goes under "Needs a reply"; Delete on the list takes it out.
        QTRY_VERIFY(server.canPublish());
        auto question = BlueBubblesFixture::message("question", "Lunch?", QDateTime::currentMSecsSinceEpoch());
        question.insert("chatGuid", notificationChat);
        server.publish(question);
        QTRY_VERIFY(chatRow(backend, notificationChat).value("awaitingReply").toBool());
        list->setProperty("currentIndex", 0);
        QTRY_VERIFY(item(window->contentItem(), "dismissReplyButton", true));
        QTest::keyClick(window, Qt::Key_Delete);
        QTRY_VERIFY(!chatRow(backend, notificationChat).value("awaitingReply").toBool());
        QTRY_VERIFY(!item(window->contentItem(), "dismissReplyButton", true));

        // Mention names are set from the palette; a message naming one marks its chat with @.
        auto *mentionDialog = window->findChild<QObject *>("mentionDialog");
        QVERIFY(mentionDialog && palette);
        QTest::keyClick(window, Qt::Key_K, Qt::ControlModifier);
        QTRY_VERIFY(palette->property("opened").toBool());
        for (const char key : QByteArray("mention"))
            QTest::keyClick(window, key);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(mentionDialog->property("opened").toBool());
        for (const char key : QByteArray("@stevoo"))
            QTest::keyClick(window, key);
        QTest::keyClick(window, Qt::Key_Return);
        QTRY_VERIFY(!mentionDialog->property("visible").toBool());
        QCOMPARE(backend.mentionNames(), QStringList{"stevoo"});
        QVERIFY(!item(window->contentItem(), "mentionBadge", true));
        auto mention = BlueBubblesFixture::message("mention", "stevoo, see this", QDateTime::currentMSecsSinceEpoch());
        mention.insert("chatGuid", notificationChat);
        server.publish(mention);
        QTRY_VERIFY(item(window->contentItem(), "mentionBadge", true));
        backend.setMentionNames({});

        QVERIFY2(warnings.isEmpty(), qPrintable(warnings.join('\n')));
        QCoreApplication::removeTranslator(&translator);
    }
private:
    QTemporaryDir m_settingsDirectory;
    QTemporaryDir m_cacheDirectory;
};

int main(int argc, char **argv) {
    if (argc == 2 && QByteArrayView(argv[1]) == "serve")
        return TelegramFixture::serve();

    QApplication app(argc, argv);
    app.setAttribute(Qt::AA_Use96Dpi, true);
    ViskTests tests;
    QTEST_SET_MAIN_SOURCE_PATH
    return QTest::qExec(&tests, argc, argv);
}
#include "visk_tests.moc"

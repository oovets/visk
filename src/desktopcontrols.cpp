#include "desktopcontrols.h"

#include <QAction>
#ifdef Q_OS_MACOS
#include <QDir>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <limits.h>
#include <unistd.h>
#else
#include <QDBusConnection>
#include <QDBusConnectionInterface>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDBusReply>
#include <QDBusServiceWatcher>
#endif
#include <QGuiApplication>
#include <QIcon>
#include <QMenu>
#include <QQuickWindow>
#include <QSystemTrayIcon>

#include <utility>

namespace {

constexpr int activationTimeoutMs = 1500;
constexpr qsizetype notificationPreviewLimit = 180;
#ifdef Q_OS_MACOS
QString activationSocketPath() {
    // Finder and terminal launches use the same private per-user directory.
    char tempPath[PATH_MAX];
    const auto length = confstr(_CS_DARWIN_USER_TEMP_DIR, tempPath, sizeof(tempPath));
    if (length == 0 || length > sizeof(tempPath))
        return {};
    return QDir(QString::fromLocal8Bit(tempPath)).filePath("org.oovets.Visk.socket");
}

DesktopControls::Startup forwardActivation(const QString &socketPath, bool toggle) {
    using Startup = DesktopControls::Startup;
    if (socketPath.isEmpty())
        return Startup::Failed;

    QLocalSocket running;
    running.connectToServer(socketPath);
    if (running.waitForConnected(activationTimeoutMs)) {
        const char request = toggle ? 'T' : 'S';
        if (running.write(&request, 1) != 1)
            return Startup::Failed;
        const bool sent = running.bytesToWrite() == 0 || running.waitForBytesWritten(activationTimeoutMs);
        return sent ? Startup::Forwarded : Startup::Failed;
    }

    if (running.error() == QLocalSocket::ServerNotFoundError || running.error() == QLocalSocket::ConnectionRefusedError)
        return Startup::Primary;
    return Startup::Failed;
}
#else
constexpr auto service = "org.oovets.Visk";
constexpr auto path = "/org/oovets/Visk";
constexpr auto notificationService = "org.freedesktop.Notifications";
constexpr auto notificationPath = "/org/freedesktop/Notifications";
constexpr int notificationTimeoutMs = 2000;
constexpr qsizetype notificationChatLimit = 256;
#endif

QString notificationPreview(QString preview) {
    preview.remove(QChar::Null);
    if (preview.size() > notificationPreviewLimit) {
        auto keep = notificationPreviewLimit - 1;
        if (preview.at(keep - 1).isHighSurrogate())
            --keep;
        preview.truncate(keep);
        preview.append(u'…');
    }
    return preview;
}

}

#ifdef Q_OS_MACOS
DesktopControls::DesktopControls(QObject *parent) : QObject(parent) {}
DesktopControls::~DesktopControls() = default;

DesktopControls::Startup DesktopControls::toggleRunningInstance() {
    return forwardActivation(activationSocketPath(), true);
}

DesktopControls::Startup DesktopControls::start(bool toggle) {
    if (m_activationServer)
        return Startup::Primary;

    const auto socketPath = activationSocketPath();
    if (socketPath.isEmpty())
        return Startup::Failed;
    QLockFile startupLock(socketPath + ".lock");
    if (!startupLock.tryLock(activationTimeoutMs))
        return Startup::Failed;

    const auto activation = forwardActivation(socketPath, toggle);
    if (activation != Startup::Primary)
        return activation;

    // A previous instance may have exited without unlinking its socket.
    QLocalServer::removeServer(socketPath);
    auto server = std::make_unique<QLocalServer>();
    server->setSocketOptions(QLocalServer::UserAccessOption);
    if (!server->listen(socketPath))
        return Startup::Failed;
    connect(server.get(), &QLocalServer::newConnection, this, [this] {
        auto *client = m_activationServer->nextPendingConnection();
        connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
        const auto dispatch = [this, client] {
            const auto request = client->read(1);
            if (request == "T")
                Toggle();
            else if (request == "S")
                Show();
            client->disconnectFromServer();
        };
        connect(client, &QLocalSocket::readyRead, this, dispatch);
        if (client->bytesAvailable())
            dispatch();
    });
    m_activationServer = std::move(server);
    return Startup::Primary;
}
#else
DesktopControls::DesktopControls(QObject *parent)
    : QObject(parent), m_notificationChats(notificationChatLimit) {
    auto bus = QDBusConnection::sessionBus();
    if (!bus.isConnected())
        return;

    bus.connect(notificationService, notificationPath, notificationService, "ActionInvoked", "us",
                this, SLOT(notificationActionInvoked(uint,QString)));
    bus.connect(notificationService, notificationPath, notificationService, "NotificationClosed", "uu",
                this, SLOT(notificationClosed(uint,uint)));
    // The next service owner can reuse IDs from the current daemon.
    auto *watcher = new QDBusServiceWatcher(notificationService, bus,
                                            QDBusServiceWatcher::WatchForUnregistration, this);
    connect(watcher, &QDBusServiceWatcher::serviceUnregistered, this, &DesktopControls::clearNotificationChats);
}

DesktopControls::~DesktopControls() {
    if (!m_serviceRegistered)
        return;
    auto bus = QDBusConnection::sessionBus();
    bus.unregisterService(service);
    bus.unregisterObject(path);
}

DesktopControls::Startup DesktopControls::start(bool toggle) {
    auto bus = QDBusConnection::sessionBus();
    if (m_serviceRegistered || !bus.isConnected())
        return Startup::Primary;

    // Export the methods before claiming the name so a simultaneous launcher
    // can forward as soon as the bus reports an owner.
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (!bus.registerObject(path, this, QDBusConnection::ExportScriptableSlots))
            return Startup::Failed;

        const auto registration = bus.interface()->registerService(service);
        if (registration.isValid() && registration.value() == QDBusConnectionInterface::ServiceRegistered) {
            m_serviceRegistered = true;
            return Startup::Primary;
        }
        bus.unregisterObject(path);
        if (!bus.isConnected())
            return Startup::Primary;
        if (!registration.isValid() || registration.value() != QDBusConnectionInterface::ServiceNotRegistered)
            return Startup::Failed;

        auto activation = QDBusMessage::createMethodCall(service, path, service, toggle ? "Toggle" : "Show");
        activation.setAutoStartService(false);
        const auto reply = bus.call(activation, QDBus::Block, activationTimeoutMs);
        if (reply.type() == QDBusMessage::ReplyMessage)
            return Startup::Forwarded;
        if (reply.errorName() != "org.freedesktop.DBus.Error.ServiceUnknown"
            && reply.errorName() != "org.freedesktop.DBus.Error.NameHasNoOwner") {
            return Startup::Failed;
        }
        // The owner can exit between name registration and the activation call.
    }
    return Startup::Failed;
}
#endif

void DesktopControls::attach(QQuickWindow *window, const QIcon &icon) {
    m_window = window;
    m_menu = std::make_unique<QMenu>();
    m_visibilityAction = m_menu->addAction(QString());
    m_quitAction = m_menu->addAction(QString());
    m_tray = std::make_unique<QSystemTrayIcon>(icon);
    m_tray->setContextMenu(m_menu.get());

    connect(m_visibilityAction, &QAction::triggered, this, &DesktopControls::Toggle);
    connect(m_quitAction, &QAction::triggered, this, [this] {
        if (m_window)
            QMetaObject::invokeMethod(m_window.data(), "requestQuit");
    });
#ifdef Q_OS_MACOS
    // On macOS, the menu bar icon opens its menu and the Dock reopens the window.
    connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
        if (state == Qt::ApplicationActive && !windowShown())
            Show();
    });
    connect(m_tray.get(), &QSystemTrayIcon::messageClicked, this, &DesktopControls::Show);
#else
    connect(m_tray.get(), &QSystemTrayIcon::activated, this, [this](QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger)
            Toggle();
    });
#endif
    connect(window, &QWindow::visibilityChanged, this, &DesktopControls::retranslate);
    connect(window, SIGNAL(imageViewerOpenChanged()), this, SLOT(retranslate()));

    switch (std::exchange(m_pending, PendingVisibility::None)) {
    case PendingVisibility::Show: Show(); break;
    case PendingVisibility::Hide: window->hide(); break;
    case PendingVisibility::Toggle: Toggle(); break;
    case PendingVisibility::None: break;
    }
    retranslate();
    m_tray->show();
}

void DesktopControls::notifyIncoming(const QString &chatId, const QString &title, const QString &body) {
    auto summary = title;
    summary.remove(QChar::Null);
    const auto preview = notificationPreview(body);
#ifdef Q_OS_MACOS
    if (!chatId.isEmpty() && m_tray && QSystemTrayIcon::supportsMessages())
        m_tray->showMessage(summary, preview, m_tray->icon());
#else
    const auto bus = QDBusConnection::sessionBus();
    if (chatId.isEmpty() || !bus.isConnected())
        return;

    const auto capabilities = QDBusMessage::createMethodCall(
        notificationService, notificationPath, notificationService, "GetCapabilities");
    auto *call = new QDBusPendingCallWatcher(bus.asyncCall(capabilities, notificationTimeoutMs), this);
    const auto generation = m_notificationGeneration;
    connect(call, &QDBusPendingCallWatcher::finished, this, [this, bus, chatId, summary, preview, generation](QDBusPendingCallWatcher *finished) {
        const QDBusPendingReply<QStringList> supported = *finished;
        finished->deleteLater();
        if (generation != m_notificationGeneration)
            return;

        const QVariantMap hints{{"desktop-entry", "visk"}, {"category", "im.received"}};
        auto notification = QDBusMessage::createMethodCall(
            notificationService, notificationPath, notificationService, "Notify");
        const QStringList actions{"default", tr("Open conversation")};
        const auto bodyText = supported.isError() || supported.value().contains("body-markup")
            ? preview.toHtmlEscaped() : preview;
        notification << "Visk" << 0u << "visk" << summary << bodyText << actions << hints << -1;
        auto *posted = new QDBusPendingCallWatcher(bus.asyncCall(notification, notificationTimeoutMs), this);
        connect(posted, &QDBusPendingCallWatcher::finished, this, [this, chatId, generation](QDBusPendingCallWatcher *finished) {
            const QDBusPendingReply<uint> result = *finished;
            finished->deleteLater();
            if (generation != m_notificationGeneration || result.isError() || !result.value())
                return;

            m_notificationChats.insert(result.value(), new QString(chatId));
        });
    });
#endif
}

void DesktopControls::clearNotificationChats() {
#ifndef Q_OS_MACOS
    ++m_notificationGeneration;
    m_notificationChats.clear();
#endif
}

#ifndef Q_OS_MACOS
void DesktopControls::notificationActionInvoked(uint id, const QString &action) {
    if (action != "default")
        return;

    const std::unique_ptr<QString> chatId(m_notificationChats.take(id));
    if (chatId)
        emit notificationChatRequested(*chatId);
}

void DesktopControls::notificationClosed(uint id, uint) {
    m_notificationChats.remove(id);
}
#endif

void DesktopControls::retranslate() {
    if (!m_tray)
        return;
    const auto action = windowShown() ? tr("Hide Visk") : tr("Show Visk");
    m_visibilityAction->setText(action);
    m_quitAction->setText(tr("Quit Visk"));
    m_tray->setToolTip(action);
}

void DesktopControls::Show() {
    if (!m_window) {
        m_pending = PendingVisibility::Show;
        return;
    }
    QMetaObject::invokeMethod(m_window.data(), "showVisk");
}

void DesktopControls::Toggle() {
    if (!m_window) {
        switch (m_pending) {
        case PendingVisibility::None: m_pending = PendingVisibility::Toggle; break;
        case PendingVisibility::Toggle: m_pending = PendingVisibility::None; break;
        case PendingVisibility::Show: m_pending = PendingVisibility::Hide; break;
        case PendingVisibility::Hide: m_pending = PendingVisibility::Show; break;
        }
    } else if (windowShown()) {
        QMetaObject::invokeMethod(m_window.data(), "hideVisk");
    } else {
        Show();
    }
}

bool DesktopControls::windowShown() const {
    return m_window && (m_window->property("imageViewerOpen").toBool()
                        || (m_window->isVisible() && m_window->visibility() != QWindow::Minimized));
}

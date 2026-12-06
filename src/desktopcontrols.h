#pragma once

#include <QCache>
#include <QObject>
#include <QPointer>

#include <memory>

class QAction;
class QIcon;
class QLocalServer;
class QMenu;
class QQuickWindow;
class QSystemTrayIcon;

class DesktopControls : public QObject {
    Q_OBJECT
#ifndef Q_OS_MACOS
    Q_CLASSINFO("D-Bus Interface", "org.oovets.Visk")
#endif

public:
    enum class Startup { Primary, Forwarded, Failed };

    explicit DesktopControls(QObject *parent = nullptr);
    ~DesktopControls() override;

#ifdef Q_OS_MACOS
    static Startup toggleRunningInstance();
#endif
    Startup start(bool toggle);
    void attach(QQuickWindow *window, const QIcon &icon);
    void notifyIncoming(const QString &chatId, const QString &title, const QString &body);
    void clearNotificationChats();

signals:
    void notificationChatRequested(const QString &chatId);

public slots:
    void retranslate();
    Q_SCRIPTABLE void Show();
    Q_SCRIPTABLE void Toggle();

private:
    enum class PendingVisibility { None, Show, Hide, Toggle };

    bool windowShown() const;

    std::unique_ptr<QMenu> m_menu;
    std::unique_ptr<QSystemTrayIcon> m_tray;
    QPointer<QQuickWindow> m_window;
    QAction *m_visibilityAction = nullptr;
    QAction *m_quitAction = nullptr;
    PendingVisibility m_pending = PendingVisibility::None;
#ifdef Q_OS_MACOS
    std::unique_ptr<QLocalServer> m_activationServer;
#else
    bool m_serviceRegistered = false;
    quint64 m_notificationGeneration = 0;
    QCache<uint, QString> m_notificationChats;

private slots:
    void notificationActionInvoked(uint id, const QString &action);
    void notificationClosed(uint id, uint reason);
#endif
};

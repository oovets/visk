#include <QApplication>
#ifndef Q_OS_MACOS
#include <LayerShellQt/Window>
#endif
#include <QByteArrayView>
#include <QDebug>
#include <QIcon>
#include <QKeyEvent>
#include <QKeySequence>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickImageProvider>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScreen>
#include <QTimer>
#include <QUrl>

#include <algorithm>

#include "attachmentimages.h"
#include "attachmentmedia.h"
#include "backend.h"
#include "composeredits.h"
#include "connectionsettings.h"
#include "desktopcontrols.h"
#include "smarttext.h"
#include "theme.h"
#include "translator.h"

namespace {

int importEnvironment(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    ConnectionSettings connection;
    const auto address = qEnvironmentVariable("BB_SERVER_URL");
    const auto password = qEnvironmentVariable("BB_PASSWORD");
    if (address.isEmpty() || password.isEmpty()) {
        qCritical("Set BB_SERVER_URL and BB_PASSWORD to import the connection.");
        return 1;
    }

    bool finished = false;
    const auto finish = [&] {
        if (finished)
            return;
        finished = true;
        const auto warning = connection.warning();
        if (!warning.isEmpty())
            qCritical().noquote() << warning;
        app.exit(warning.isEmpty() ? 0 : 1);
    };
    QObject::connect(&connection, &ConnectionSettings::setupAccepted, &app, finish);
    QTimer::singleShot(0, &app, [&] {
        connection.save(address, password);
        if (!connection.busy())
            finish();
    });
    return app.exec();
}

}

int main(int argc, char *argv[]) {
    if (argc == 2 && QByteArrayView(argv[1]) == "--import-environment")
        return importEnvironment(argc, argv);

#ifdef Q_OS_MACOS
    if (qEnvironmentVariableIsEmpty("OMARCHY_LOOK_SCREENSHOT")
        && std::any_of(argv + 1, argv + argc, [](const char *argument) { return QByteArrayView(argument) == "--toggle"; })) {
        // A second Cocoa app could take focus and reopen the first as it exits.
        QCoreApplication probe(argc, argv);
        switch (DesktopControls::toggleRunningInstance()) {
        case DesktopControls::Startup::Forwarded:
            return 0;
        case DesktopControls::Startup::Failed:
            qCritical("Unable to activate the running Visk instance.");
            return 1;
        case DesktopControls::Startup::Primary:
            break;
        }
    }
#endif

    // The player only ever opens attachments Visk downloaded itself, so it
    // never needs a network protocol, even when a file asks for one.
    if (!qEnvironmentVariableIsSet("QT_FFMPEG_PROTOCOL_WHITELIST"))
        qputenv("QT_FFMPEG_PROTOCOL_WHITELIST", "file");

    QApplication app(argc, argv);
    app.setApplicationName("visk");
    app.setApplicationVersion("0.3.0");

    // Matches the window to visk.desktop, so the compositor (Wayland app_id)
    // and the launcher pick up the installed icon. The compiled-in copy covers
    // a run from build/, and needs qt6-svg's icon engine.
    app.setDesktopFileName("visk");
    const auto icon = QIcon::fromTheme("visk", QIcon(":/visk.svg"));
    app.setWindowIcon(icon);
    const QString shot = qEnvironmentVariable("OMARCHY_LOOK_SCREENSHOT");
    DesktopControls desktop;
    if (shot.isEmpty()) {
        switch (desktop.start(app.arguments().contains("--toggle"))) {
        case DesktopControls::Startup::Forwarded:
            return 0;
        case DesktopControls::Startup::Failed:
            qCritical("Unable to activate the running Visk instance.");
            return 1;
        case DesktopControls::Startup::Primary:
            break;
        }
        app.setQuitOnLastWindowClosed(false);
    }

    QQuickStyle::setStyle("Material");

    // Installed before anything is translated, and every qsTr() binding is
    // re-evaluated when the Omarchy language changes.
    Translator translator;
    app.installTranslator(&translator);
    QObject::connect(&translator, &Translator::changed, &desktop, &DesktopControls::retranslate);

    Theme theme;
    Backend backend;
    AttachmentMedia attachmentMedia(backend);
    AttachmentImages attachmentImages(backend, &attachmentMedia);
    ComposerEdits composerEdits;
    ConnectionSettings connection;
    QObject::connect(&connection, &ConnectionSettings::connectionAvailable, &backend, &Backend::openConnection);
    QObject::connect(&translator, &Translator::changed, &backend, &Backend::retranslate);
    QObject::connect(&translator, &Translator::changed, &connection, &ConnectionSettings::retranslate);

    QQmlApplicationEngine engine;
    engine.addImageProvider("attachments", attachmentImages.createProvider());
    engine.addImageProvider("avatars", backend.createAvatarProvider());
    QObject::connect(&translator, &Translator::changed, &engine, &QQmlEngine::retranslate);
    engine.rootContext()->setContextProperty("translator", &translator);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("attachmentImages", &attachmentImages);
    engine.rootContext()->setContextProperty("attachmentMedia", &attachmentMedia);
    engine.rootContext()->setContextProperty("composerEdits", &composerEdits);
    engine.rootContext()->setContextProperty("connection", &connection);
    SmartText smartText;
    engine.rootContext()->setContextProperty("smartText", &smartText);
    engine.load(QUrl("qrc:/Main.qml"));
    if (engine.rootObjects().isEmpty())
        return 1;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    if (!window)
        return 1;
    const auto updateActivity = [window, &backend] {
        backend.setWindowActive(window->isActive() && window->isVisible());
    };
    QObject::connect(window, &QWindow::activeChanged, &backend, updateActivity);
    QObject::connect(window, &QWindow::visibleChanged, &backend, updateActivity);

#ifdef Q_OS_MACOS
    window->setFlag(Qt::FramelessWindowHint, false);
#else
    if (QGuiApplication::platformName().startsWith("wayland")) {
        auto *layer = LayerShellQt::Window::get(window);
        layer->setScope("visk");
        layer->setLayer(LayerShellQt::Window::LayerTop);
        layer->setAnchors(LayerShellQt::Window::Anchors(LayerShellQt::Window::AnchorBottom)
                          | LayerShellQt::Window::AnchorRight);
        layer->setWantsToBeOnActiveScreen(true);
        layer->setMargins(QMargins(16, 16, 16, 16));
        layer->setExclusiveZone(0);
        layer->setKeyboardInteractivity(LayerShellQt::Window::KeyboardInteractivityOnDemand);
    } else if (QGuiApplication::platformName() == "xcb") {
        const auto placeInCorner = [window] {
            const QRect area = window->screen()->availableGeometry();
            window->setPosition(area.right() - window->width() - 15, area.bottom() - window->height() - 15);
        };
        window->setFlag(Qt::WindowStaysOnTopHint);
        QObject::connect(window, &QWindow::widthChanged, window, placeInCorner);
        QObject::connect(window, &QWindow::heightChanged, window, placeInCorner);
        placeInCorner();
    }
#endif

    if (shot.isEmpty()) {
        QObject::connect(&backend, &Backend::incomingNotification, &desktop, &DesktopControls::notifyIncoming);
        QObject::connect(&backend, &Backend::configuredChanged, &desktop, &DesktopControls::clearNotificationChats);
        QObject::connect(&desktop, &DesktopControls::notificationChatRequested, window, [window](const QString &id) {
            QMetaObject::invokeMethod(window, "openNotificationChat", Q_ARG(QVariant, QVariant(id)));
        });
        connection.load();
        backend.restoreTelegram();
    } else {
        // Offscreen previews may use a loopback fixture but never the user's
        // saved account or the BlueBubbles environment from their session.
        const QUrl fixture(qEnvironmentVariable("VISK_LOOK_SERVER_URL"));
        if (fixture.scheme() == "http" && fixture.host() == "127.0.0.1")
            backend.openConnection(fixture.toString(), "demo");
    }
    window->show();
    if (shot.isEmpty())
        desktop.attach(window, icon);

    // `omarchy agent look app` runs the app offscreen with these set, to see
    // the window without a display: size it to OMARCHY_LOOK_SIZE when given,
    // press the keys in OMARCHY_LOOK_KEYS through the window's Shortcuts,
    // save it once it has settled, and quit.
    if (!shot.isEmpty()) {
        window->requestActivate();
        const QStringList size = qEnvironmentVariable("OMARCHY_LOOK_SIZE").split('x');
        if (size.size() == 2)
            window->resize(size[0].toInt(), size[1].toInt());
        const QStringList keys = qEnvironmentVariable("OMARCHY_LOOK_KEYS").split(' ', Qt::SkipEmptyParts);
        for (int i = 0; i < keys.size(); ++i) {
            QTimer::singleShot(800 + i * 300, &app, [window, key = QKeySequence(keys[i])] {
                for (QObject *shortcut : window->findChildren<QObject *>()) {
                    if (qstrcmp(shortcut->metaObject()->className(), "QQuickShortcut") == 0
                        && shortcut->property("enabled").toBool()
                        && QKeySequence(shortcut->property("sequence").toString()) == key) {
                        QMetaObject::invokeMethod(shortcut, "activated");
                        return;
                    }
                }
                if (key.isEmpty())
                    return;
                const auto combination = key[0];
                QKeyEvent press(QEvent::KeyPress, combination.key(), combination.keyboardModifiers());
                QCoreApplication::sendEvent(window, &press);
                QKeyEvent release(QEvent::KeyRelease, combination.key(), combination.keyboardModifiers());
                QCoreApplication::sendEvent(window, &release);
            });
        }
        const int delay = qEnvironmentVariableIsSet("OMARCHY_LOOK_DELAY_MS") ? qEnvironmentVariableIntValue("OMARCHY_LOOK_DELAY_MS") : 1500;
        QTimer::singleShot(800 + keys.size() * 300 + delay, &app, [window, shot] {
            QCoreApplication::exit(window->grabWindow().save(shot) ? 0 : 1);
        });
    }

    return app.exec();
}

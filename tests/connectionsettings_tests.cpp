#include "connectionsettings.h"

#include <QDir>
#include <QFile>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

namespace {

bool writeFile(const QString &path, const QByteArray &contents) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

}

class ConnectionSettingsTests : public QObject {
    Q_OBJECT

private slots:
    void init() {
        m_temp = std::make_unique<QTemporaryDir>();
        QVERIFY(m_temp->isValid());
        QVERIFY(QDir().mkpath(m_temp->filePath(".config/imessage-tui")));

        const auto tool = m_temp->filePath("secret-tool");
        QVERIFY(writeFile(tool, R"(#!/bin/sh
[ -z "${BB_PASSWORD+x}" ] || exit 1
[ -z "$VISK_TEST_KEYRING_FAILURE" ] || exit 1
case "$1" in
    store)
        [ "$2" = "--label=Visk BlueBubbles" ] || exit 1
        [ "$3" = service ] && [ "$4" = visk ] && [ "$5" = server ] || exit 1
        /bin/cat > "$VISK_TEST_DIR/secret-$6"
        ;;
    lookup)
        [ "$2" = service ] || exit 1
        case "$3" in
            visk)
                [ "$4" = server ] || exit 1
                /bin/cat "$VISK_TEST_DIR/secret-$5"
                ;;
            bluebubbles-tui)
                [ "$4" = username ] && [ "$5" = default ] || exit 1
                /bin/cat "$VISK_TEST_DIR/legacy-password"
                ;;
            *) exit 1 ;;
        esac
        ;;
    *) exit 1 ;;
esac
)"));
        QVERIFY(QFile::setPermissions(tool, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));
        setEnv("HOME", m_temp->path().toUtf8());
        setEnv("VISK_TEST_DIR", m_temp->path().toUtf8());
        setEnv("VISK_TEST_KEYRING_FAILURE", {});
        setEnv("BB_SERVER_URL", {});
        setEnv("BB_PASSWORD", {});
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_temp->filePath("visk-settings"));
    }

    void cleanup() {
        for (auto it = m_previousEnv.cbegin(); it != m_previousEnv.cend(); ++it) {
            if (it.value().isNull())
                qunsetenv(it.key().constData());
            else
                qputenv(it.key().constData(), it.value());
        }
        m_previousEnv.clear();
        m_temp.reset();
    }

    void environmentPair() {
        qputenv("BB_SERVER_URL", " HTTPS://Example.test:443/blue/ ");
        qputenv("BB_PASSWORD", " sample +&= password ");
        ConnectionSettings settings(nullptr, m_temp->filePath("secret-tool"));
        QSignalSpy connection(&settings, &ConnectionSettings::connectionAvailable);
        settings.load();
        QCOMPARE(connection.size(), 1);
        QCOMPARE(connection.first().at(0).toString(), "https://example.test/blue");
        QCOMPARE(connection.first().at(1).toString(), " sample +&= password ");
    }

    void existingYaml() {
        const auto path = m_temp->filePath(".config/imessage-tui/imessage.yaml");
        const QByteArray yaml = "server_url: 'https://example.test/blue/'\npassword: 'sample :# password' # outside\n";
        QVERIFY(writeFile(path, yaml));
        ConnectionSettings settings(nullptr, m_temp->filePath("secret-tool"));
        QSignalSpy connection(&settings, &ConnectionSettings::connectionAvailable);
        settings.load();
        QCOMPARE(connection.size(), 1);
        QCOMPARE(connection.first().at(0).toString(), "https://example.test/blue");
        QCOMPARE(connection.first().at(1).toString(), "sample :# password");
        QFile config(path);
        QVERIFY(config.open(QIODevice::ReadOnly));
        QCOMPARE(config.readAll(), yaml);
    }

    void legacyKeyring() {
        QVERIFY(writeFile(m_temp->filePath(".config/imessage-tui/imessage.yaml"),
                          "server_url: https://example.test\n"));
        QVERIFY(writeFile(m_temp->filePath("legacy-password"), "legacy example"));
        ConnectionSettings settings(nullptr, m_temp->filePath("secret-tool"));
        QSignalSpy connection(&settings, &ConnectionSettings::connectionAvailable);
        settings.load();
        QVERIFY(settings.busy());
        QTRY_COMPARE(connection.size(), 1);
        QCOMPARE(connection.first().at(1).toString(), "legacy example");
        QVERIFY(!settings.busy());
    }

    void savesThroughStdinAndReloads() {
        const QString url = "https://example.test";
        const QString password = " a s&f€ password ";
        {
            ConnectionSettings settings(nullptr, m_temp->filePath("secret-tool"));
            QSignalSpy saved(&settings, &ConnectionSettings::setupAccepted);
            settings.save(url, password);
            QVERIFY(settings.busy());
            QTRY_COMPARE(saved.size(), 1);
            QVERIFY(settings.warning().isEmpty());
            QVERIFY(!settings.busy());
        }
        QSettings stored(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
        QCOMPARE(stored.allKeys(), QStringList{"serverUrl"});
        QCOMPARE(stored.value("serverUrl").toString(), url);

        ConnectionSettings reopened(nullptr, m_temp->filePath("secret-tool"));
        QSignalSpy connection(&reopened, &ConnectionSettings::connectionAvailable);
        reopened.load();
        QTRY_COMPARE(connection.size(), 1);
        QCOMPARE(connection.first().at(0).toString(), url);
        QCOMPARE(connection.first().at(1).toString(), password);
    }

    void savesForCurrentSessionWhenKeyringFails() {
        qputenv("VISK_TEST_KEYRING_FAILURE", "1");
        ConnectionSettings settings(nullptr, m_temp->filePath("secret-tool"));
        QSignalSpy saved(&settings, &ConnectionSettings::setupAccepted);
        QSignalSpy connection(&settings, &ConnectionSettings::connectionAvailable);
        settings.save("https://example.test", "some password");
        QTRY_COMPARE(saved.size(), 1);
        QCOMPARE(connection.size(), 1);
        QCOMPARE(connection.first().at(1).toString(), "some password");
        QVERIFY(!settings.warning().isEmpty());
        QSettings stored(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
        QVERIFY(stored.allKeys().isEmpty());
    }

    void passwordStaysWithItsServer() {
        QVERIFY(writeFile(m_temp->filePath(".config/imessage-tui/imessage.yaml"),
                          "server_url: https://original.test\npassword: original secret\n"));
        qputenv("BB_SERVER_URL", "https://different.test");
        ConnectionSettings settings(nullptr, m_temp->filePath("secret-tool"));
        QSignalSpy connection(&settings, &ConnectionSettings::connectionAvailable);
        settings.load();
        QTRY_VERIFY(!settings.busy());
        QCOMPARE(settings.serverUrl(), "https://different.test");
        QVERIFY(connection.isEmpty());
    }

    void rejectsUnsupportedAddresses_data() {
        QTest::addColumn<QString>("url");
        QTest::newRow("scheme") << QString("file:///example");
        QTest::newRow("host") << QString("https:///example");
        QTest::newRow("user info") << QString("https://user:password@example.test");
        QTest::newRow("query") << QString("https://example.test/?token=sample");
        QTest::newRow("fragment") << QString("https://example.test/#sample");
    }

    void rejectsUnsupportedAddresses() {
        QFETCH(QString, url);
        ConnectionSettings settings(nullptr, m_temp->filePath("secret-tool"));
        QSignalSpy connection(&settings, &ConnectionSettings::connectionAvailable);
        settings.save(url, "some password");
        QVERIFY(!settings.busy());
        QVERIFY(!settings.warning().isEmpty());
        QVERIFY(connection.isEmpty());
    }

private:
    void setEnv(const QByteArray &name, const QByteArray &value) {
        m_previousEnv.insert(name, qgetenv(name.constData()));
        if (value.isNull())
            qunsetenv(name.constData());
        else
            qputenv(name.constData(), value);
    }

    std::unique_ptr<QTemporaryDir> m_temp;
    QHash<QByteArray, QByteArray> m_previousEnv;
};

QTEST_GUILESS_MAIN(ConnectionSettingsTests)
#include "connectionsettings_tests.moc"

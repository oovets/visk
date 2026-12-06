#pragma once

#include <QObject>
#include <QProcess>
#include <QTimer>

#include <functional>

class ConnectionSettings : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString serverUrl READ serverUrl NOTIFY serverUrlChanged)
    Q_PROPERTY(QString warning READ warning NOTIFY warningChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)

public:
    explicit ConnectionSettings(QObject *parent = nullptr, const QString &secretTool = {});
    ~ConnectionSettings() override;

    QString serverUrl() const { return m_serverUrl; }
    QString warning() const;
    bool busy() const { return m_busy; }

    void load();
    Q_INVOKABLE void save(const QString &url, const QString &password);

public slots:
    void retranslate();

signals:
    void serverUrlChanged();
    void warningChanged();
    void busyChanged();
    void connectionAvailable(const QString &url, const QString &password);
    void setupAccepted();

private:
    enum class Issue { None, InvalidAddress, MissingPassword, ReadPassword, SavePassword, SaveAddress };
    using Completion = std::function<void(bool, const QByteArray &)>;

    void setServerUrl(const QString &url);
    void setIssue(Issue issue);
    void setBusy(bool busy);
    void loadShared(const QString &requestedUrl, const QString &sharedUrl, const QString &password);
    void useCredentials(const QString &url, const QString &password);
    void lookupPassword(const QString &service, const QString &account, Completion completion);
    void savePassword(const QString &url, const QByteArray &password, Completion completion);
    void runSecretTool(const QStringList &arguments, const QByteArray &input, Completion completion);
    void finishSecretTool(bool success);

    QString m_serverUrl;
    Issue m_issue = Issue::None;
    bool m_busy = false;
    QProcess m_process;
    QTimer m_timeout;
    QByteArray m_input;
    Completion m_completion;
};

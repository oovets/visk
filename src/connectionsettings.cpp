#include "connectionsettings.h"

#include <QCryptographicHash>
#include <QDir>
#include <QEventLoopLocker>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QSettings>
#include <QUrl>
#include <yaml.h>

#ifdef Q_OS_MACOS
#include <QFutureWatcher>
#include <QPromise>
#include <QThreadPool>
#include <Security/Security.h>
#endif

#include <memory>
#include <type_traits>
#include <utility>

namespace {

constexpr auto serverUrlKey = "serverUrl";
constexpr qint64 maxConfigSize = 1024 * 1024;
constexpr qsizetype maxPasswordLength = 8192;

QString normalizedUrl(const QString &input) {
    QUrl url(input.trimmed(), QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || url.hasQuery() || url.hasFragment()
        || url.authority(QUrl::FullyEncoded).contains('@')
        || (url.scheme() != "http" && url.scheme() != "https")) {
        return {};
    }
    if ((url.scheme() == "https" && url.port() == 443) || (url.scheme() == "http" && url.port() == 80))
        url.setPort(-1);
    return url.toString(QUrl::FullyEncoded | QUrl::StripTrailingSlash);
}

QString accountForUrl(const QString &url) {
    // Keep an old keyring entry from being paired with a different server address.
    return QString::fromLatin1(QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Sha256).toHex());
}

#ifdef Q_OS_MACOS
template <typename T>
using CFPointer = std::unique_ptr<std::remove_pointer_t<T>, decltype(&CFRelease)>;

using KeychainResult = std::pair<bool, QByteArray>;

KeychainResult keychainItem(const QString &service, const QString &account, const QByteArray &password) {
    const CFPointer<CFStringRef> serviceName(service.toCFString(), CFRelease);
    const CFPointer<CFStringRef> accountName(account.toCFString(), CFRelease);
    const CFPointer<CFMutableDictionaryRef> query(CFDictionaryCreateMutable(nullptr, 5,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks), CFRelease);
    CFDictionarySetValue(query.get(), kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query.get(), kSecAttrService, serviceName.get());
    CFDictionarySetValue(query.get(), kSecAttrAccount, accountName.get());

    if (!password.isEmpty()) {
        const CFPointer<CFDataRef> data(password.toCFData(), CFRelease);
        const void *keys[]{kSecValueData};
        const void *values[]{data.get()};
        const CFPointer<CFDictionaryRef> update(CFDictionaryCreate(nullptr, keys, values, 1,
            &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks), CFRelease);
        auto status = SecItemUpdate(query.get(), update.get());
        if (status == errSecItemNotFound) {
            CFDictionarySetValue(query.get(), kSecValueData, data.get());
            CFDictionarySetValue(query.get(), kSecAttrLabel, CFSTR("Visk BlueBubbles"));
            status = SecItemAdd(query.get(), nullptr);
            if (status == errSecDuplicateItem) {
                CFDictionaryRemoveValue(query.get(), kSecValueData);
                CFDictionaryRemoveValue(query.get(), kSecAttrLabel);
                status = SecItemUpdate(query.get(), update.get());
            }
        }
        return {status == errSecSuccess, {}};
    }

    CFDictionarySetValue(query.get(), kSecReturnData, kCFBooleanTrue);
    CFTypeRef found = nullptr;
    if (SecItemCopyMatching(query.get(), &found) != errSecSuccess)
        return {false, {}};
    const CFPointer<CFTypeRef> result(found, CFRelease);
    auto bytes = QByteArray::fromCFData(static_cast<CFDataRef>(result.get()));
    // imessage-tui's Go keyring adapter marks secrets it encodes for `security`.
    if (service != u"visk") {
        constexpr QByteArrayView base64Prefix("go-keyring-base64:");
        constexpr QByteArrayView hexPrefix("go-keyring-encoded:");
        if (bytes.startsWith(base64Prefix)) {
            auto decoded = QByteArray::fromBase64Encoding(bytes.sliced(base64Prefix.size()), QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded)
                return {false, {}};
            bytes = std::move(decoded.decoded);
        } else if (bytes.startsWith(hexPrefix)) {
            const auto encoded = bytes.sliced(hexPrefix.size());
            bytes = QByteArray::fromHex(encoded);
            if (bytes.toHex() != encoded.toLower())
                return {false, {}};
        }
    }
    return {true, std::move(bytes)};
}

void runKeychainItem(QObject *owner, const QString &service, const QString &account,
                     const QByteArray &password, std::function<void(bool, const QByteArray &)> completion) {
    QPromise<KeychainResult> promise;
    auto *watcher = new QFutureWatcher<KeychainResult>(owner);
    QObject::connect(watcher, &QFutureWatcherBase::finished, owner, [watcher, completion = std::move(completion)] {
        const auto result = watcher->result();
        watcher->deleteLater();
        completion(result.first, result.second);
    });
    promise.start();
    watcher->setFuture(promise.future());
    QThreadPool::globalInstance()->start([promise = std::move(promise), service, account, password]() mutable {
        promise.addResult(keychainItem(service, account, password));
        promise.finish();
    });
}
#endif

struct SharedSettings {
    QString url;
    QString password;
};

QString scalar(const yaml_node_t *node) {
    if (!node || node->type != YAML_SCALAR_NODE)
        return {};
    const auto text = QString::fromUtf8(reinterpret_cast<const char *>(node->data.scalar.value),
                                        node->data.scalar.length);
    if (node->data.scalar.style == YAML_PLAIN_SCALAR_STYLE
        && (text == "~" || text.compare("null", Qt::CaseInsensitive) == 0)) {
        return {};
    }
    return text;
}

SharedSettings readSharedSettings() {
    const auto configDir = QDir::homePath() + "/.config/";
    const QStringList bases{
        configDir + "imessage-tui/imessage",
        configDir + "bluebubbles-tui/bluebubbles",
        configDir + "imessage-tui/bluebubbles",
    };
    for (const auto &base : bases) {
        for (const auto &suffix : {".yaml", ".yml"}) {
            QFile file(base + suffix);
            if (!QFileInfo(file).isFile() || !file.open(QIODevice::ReadOnly))
                continue;
            const auto bytes = file.read(maxConfigSize + 1);
            if (bytes.size() > maxConfigSize)
                return {};
            yaml_parser_t parser;
            if (!yaml_parser_initialize(&parser))
                return {};
            yaml_parser_set_input_string(&parser, reinterpret_cast<const unsigned char *>(bytes.constData()),
                                         bytes.size());
            yaml_document_t document;
            const bool parsed = yaml_parser_load(&parser, &document);
            yaml_parser_delete(&parser);
            if (!parsed)
                return {};

            SharedSettings settings;
            const auto *root = yaml_document_get_root_node(&document);
            if (root && root->type == YAML_MAPPING_NODE) {
                for (auto *pair = root->data.mapping.pairs.start; pair != root->data.mapping.pairs.top; ++pair) {
                    const auto key = scalar(yaml_document_get_node(&document, pair->key)).toLower();
                    const auto *value = yaml_document_get_node(&document, pair->value);
                    if (key == "server_url")
                        settings.url = normalizedUrl(scalar(value));
                    else if (key == "password")
                        settings.password = scalar(value);
                }
            }
            yaml_document_delete(&document);
            return settings;
        }
    }
    return {};
}

}

ConnectionSettings::ConnectionSettings(QObject *parent, const QString &secretTool) : QObject(parent) {
#ifdef Q_OS_MACOS
    if (secretTool.isEmpty())
        return;
    m_process.setProgram(secretTool);
#else
    m_process.setProgram(secretTool.isEmpty() ? QStringLiteral("secret-tool") : secretTool);
#endif
    m_process.setStandardErrorFile(QProcess::nullDevice());
    m_timeout.setSingleShot(true);
    m_timeout.setInterval(30000);
    connect(&m_timeout, &QTimer::timeout, &m_process, &QProcess::kill);
    connect(&m_process, &QProcess::started, this, [this] {
        if (!m_input.isEmpty())
            m_process.write(m_input);
        m_input.clear();
        m_process.closeWriteChannel();
    });
    connect(&m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        finishSecretTool(code == 0 && status == QProcess::NormalExit);
    });
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finishSecretTool(false);
    });
}

ConnectionSettings::~ConnectionSettings() {
    m_process.disconnect(this);
    if (m_process.state() != QProcess::NotRunning)
        m_process.kill();
}

QString ConnectionSettings::warning() const {
    switch (m_issue) {
    case Issue::InvalidAddress:
        return tr("Enter a valid http:// or https:// server address.");
    case Issue::MissingPassword:
        return tr("Enter the BlueBubbles password.");
    case Issue::ReadPassword:
        return tr("Could not read the BlueBubbles password from the keyring.");
    case Issue::SavePassword:
        return tr("Could not save the password to the keyring. Re-enter it next time.");
    case Issue::SaveAddress:
        return tr("Could not save the server address. Re-enter it next time.");
    case Issue::None:
        return {};
    }
    return {};
}

void ConnectionSettings::retranslate() {
    emit warningChanged();
}

void ConnectionSettings::load() {
    if (m_busy)
        return;
    setIssue(Issue::None);
    const auto environmentAddress = qEnvironmentVariable("BB_SERVER_URL").trimmed();
    const auto environmentUrl = normalizedUrl(environmentAddress);
    const auto environmentPassword = qEnvironmentVariable("BB_PASSWORD");
    if (!environmentAddress.isEmpty() && environmentUrl.isEmpty()) {
        setIssue(Issue::InvalidAddress);
        return;
    }
    if (!environmentUrl.isEmpty() && !environmentPassword.isEmpty()) {
        useCredentials(environmentUrl, environmentPassword);
        return;
    }

    const auto shared = readSharedSettings();
    QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
    settings.setFallbacksEnabled(false);
    const auto ownUrl = normalizedUrl(settings.value(serverUrlKey).toString());
    const auto requestedUrl = environmentUrl.isEmpty() ? ownUrl : environmentUrl;
    if (requestedUrl.isEmpty()) {
        const auto password = environmentPassword.isEmpty() ? shared.password : environmentPassword;
        loadShared({}, shared.url, password);
        return;
    }

    setServerUrl(requestedUrl);
    if (!environmentPassword.isEmpty()) {
        useCredentials(requestedUrl, environmentPassword);
        return;
    }
    setBusy(true);
    lookupPassword("visk", accountForUrl(requestedUrl),
                   [this, requestedUrl, shared](bool success, const QByteArray &output) {
        if (success && !output.isEmpty()) {
            useCredentials(requestedUrl, QString::fromUtf8(output));
            return;
        }
        loadShared(requestedUrl, shared.url, shared.password);
    });
}

void ConnectionSettings::loadShared(const QString &requestedUrl, const QString &sharedUrl,
                                    const QString &password) {
    // The TUI's keyring entry is global. Use it only with its own configured server.
    if (sharedUrl.isEmpty() || (!requestedUrl.isEmpty() && requestedUrl != sharedUrl)) {
        if (!requestedUrl.isEmpty())
            setIssue(Issue::ReadPassword);
        setBusy(false);
        return;
    }
    setServerUrl(sharedUrl);
    if (!password.isEmpty()) {
        useCredentials(sharedUrl, password);
        return;
    }
    setBusy(true);
    lookupPassword("imessage-tui", "default", [this, sharedUrl](bool success, const QByteArray &output) {
        const auto password = QString::fromUtf8(output).trimmed();
        if (success && !password.isEmpty()) {
            useCredentials(sharedUrl, password);
            return;
        }
        lookupPassword("bluebubbles-tui", "default", [this, sharedUrl](bool found, const QByteArray &legacyOutput) {
            const auto legacyPassword = QString::fromUtf8(legacyOutput).trimmed();
            if (found && !legacyPassword.isEmpty()) {
                useCredentials(sharedUrl, legacyPassword);
            } else {
                setIssue(Issue::ReadPassword);
                setBusy(false);
            }
        });
    });
}

void ConnectionSettings::save(const QString &inputUrl, const QString &password) {
    if (m_busy)
        return;
    const auto url = normalizedUrl(inputUrl);
    if (url.isEmpty()) {
        setIssue(Issue::InvalidAddress);
        return;
    }
    if (password.trimmed().isEmpty() || password.contains(QChar::Null)) {
        setIssue(Issue::MissingPassword);
        return;
    }

    const auto encodedPassword = password.toUtf8();
    if (encodedPassword.size() > maxPasswordLength) {
        setIssue(Issue::SavePassword);
        useCredentials(url, password);
        emit setupAccepted();
        return;
    }
    setIssue(Issue::None);
    setBusy(true);
    auto locker = std::make_shared<QEventLoopLocker>();
    savePassword(url, encodedPassword, [this, url, password, locker = std::move(locker)](bool success, const QByteArray &) {
        if (success) {
            QSettings settings(QSettings::IniFormat, QSettings::UserScope, "visk", "visk");
            settings.setFallbacksEnabled(false);
            settings.setValue(serverUrlKey, url);
            settings.sync();
            if (settings.status() != QSettings::NoError)
                setIssue(Issue::SaveAddress);
        } else {
            setIssue(Issue::SavePassword);
        }
        useCredentials(url, password);
        emit setupAccepted();
    });
}

void ConnectionSettings::setServerUrl(const QString &url) {
    if (m_serverUrl != url) {
        m_serverUrl = url;
        emit serverUrlChanged();
    }
}

void ConnectionSettings::setIssue(Issue issue) {
    if (m_issue != issue) {
        m_issue = issue;
        emit warningChanged();
    }
}

void ConnectionSettings::setBusy(bool busy) {
    if (m_busy != busy) {
        m_busy = busy;
        emit busyChanged();
    }
}

void ConnectionSettings::useCredentials(const QString &url, const QString &password) {
    setServerUrl(url);
    setBusy(false);
    emit connectionAvailable(url, password);
}

void ConnectionSettings::lookupPassword(const QString &service, const QString &account, Completion completion) {
#ifdef Q_OS_MACOS
    if (m_process.program().isEmpty()) {
        runKeychainItem(this, service, account, {}, std::move(completion));
        return;
    }
#endif
    runSecretTool({"lookup", "service", service, service == u"visk" ? "server" : "username", account},
                  {}, std::move(completion));
}

void ConnectionSettings::savePassword(const QString &url, const QByteArray &password, Completion completion) {
    const auto account = accountForUrl(url);
#ifdef Q_OS_MACOS
    if (m_process.program().isEmpty()) {
        runKeychainItem(this, "visk", account, password, std::move(completion));
        return;
    }
#endif
    runSecretTool({"store", "--label=Visk BlueBubbles", "service", "visk", "server", account},
                  password, std::move(completion));
}

void ConnectionSettings::runSecretTool(const QStringList &arguments, const QByteArray &input,
                                       Completion completion) {
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove("BB_PASSWORD");
    m_process.setProcessEnvironment(environment);
    m_process.setArguments(arguments);
    m_input = input;
    m_completion = std::move(completion);
    m_timeout.start();
    m_process.start();
}

void ConnectionSettings::finishSecretTool(bool success) {
    m_timeout.stop();
    m_input.clear();
    const auto output = m_process.readAllStandardOutput();
    auto completion = std::exchange(m_completion, {});
    if (completion)
        completion(success, output);
}

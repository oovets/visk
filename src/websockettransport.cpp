#include <libsoup/soup.h>

#include "websockettransport.h"

#include <QPointer>
#include <QTimer>

#include <utility>

namespace {

constexpr guint64 maxPayload = 16 * 1024 * 1024;
constexpr int handshakeTimeout = 15000;

struct Handshake {
    QPointer<WebSocketTransport> owner;
    quint64 generation;
    SoupMessage *request;

    ~Handshake() { g_object_unref(request); }
};

void closeSocket(SoupWebsocketConnection *socket) {
    if (soup_websocket_connection_get_state(socket) == SOUP_WEBSOCKET_STATE_OPEN)
        soup_websocket_connection_close(socket, SOUP_WEBSOCKET_CLOSE_NORMAL, nullptr);
}

void releaseSocketAfterDispatch(SoupWebsocketConnection *socket) {
    // A packet handler may close the socket while libsoup is still reading it.
    // Keep our reference until the current GLib dispatch has unwound.
    auto *release = g_idle_source_new();
    g_source_set_callback(release, +[](gpointer) -> gboolean { return G_SOURCE_REMOVE; },
                          socket, g_object_unref);
    g_source_attach(release, g_main_context_get_thread_default());
    g_source_unref(release);
}

} // namespace

struct WebSocketTransport::State {
    SoupSession *session = soup_session_new();
    SoupWebsocketConnection *socket = nullptr;
    GCancellable *pending = nullptr;
    quint64 generation = 0;
    QTimer timeout;

    ~State() { g_object_unref(session); }
};

WebSocketTransport::WebSocketTransport(QObject *parent)
    : QObject(parent), m_state(std::make_unique<State>()) {
    m_state->timeout.setSingleShot(true);
    m_state->timeout.setInterval(handshakeTimeout);
    connect(&m_state->timeout, &QTimer::timeout, this, [this] {
        close();
        emit disconnected(false);
    });
}

WebSocketTransport::~WebSocketTransport() {
    close();
}

void WebSocketTransport::open(const QUrl &url) {
    close();
    if (!url.isValid() || url.host().isEmpty() || (url.scheme() != "ws" && url.scheme() != "wss")
        || url.authority().contains('@') || url.hasFragment()) {
        emit disconnected(false);
        return;
    }

    const auto encodedUrl = url.toEncoded();
    auto *request = soup_message_new("GET", encodedUrl.constData());
    if (!request) {
        emit disconnected(false);
        return;
    }

    // The BlueBubbles password is in the request query.
    soup_message_add_flags(request, SOUP_MESSAGE_NO_REDIRECT);
    soup_message_disable_feature(request, SOUP_TYPE_WEBSOCKET_EXTENSION_DEFLATE);
    if (qEnvironmentVariable("BB_INSECURE_TLS") == "1") {
        g_signal_connect(request, "accept-certificate",
                         G_CALLBACK(+[](SoupMessage *, GTlsCertificate *, GTlsCertificateFlags, gpointer) -> gboolean {
                             return TRUE;
                         }), nullptr);
    }

    m_state->pending = g_cancellable_new();
    m_state->timeout.start();
    auto *context = new Handshake{this, m_state->generation, request};
    // Omarchy's Qt event dispatcher runs the thread's GLib main context.
    soup_session_websocket_connect_async(m_state->session, request, nullptr, nullptr, G_PRIORITY_DEFAULT,
        m_state->pending, +[](GObject *source, GAsyncResult *result, gpointer data) {
            std::unique_ptr<Handshake> context(static_cast<Handshake *>(data));
            auto *socket = soup_session_websocket_connect_finish(SOUP_SESSION(source), result, nullptr);
            auto *owner = context->owner.data();
            if (!owner || owner->m_state->generation != context->generation) {
                if (socket) {
                    closeSocket(socket);
                    g_object_unref(socket);
                }
                return;
            }

            auto &state = *owner->m_state;
            state.timeout.stop();
            g_clear_object(&state.pending);
            if (!socket) {
                const auto status = soup_message_get_status(context->request);
                emit owner->disconnected(status == SOUP_STATUS_UNAUTHORIZED || status == SOUP_STATUS_FORBIDDEN);
                return;
            }

            state.socket = socket;
            soup_websocket_connection_set_max_incoming_payload_size(socket, maxPayload);
            soup_websocket_connection_set_max_total_message_size(socket, maxPayload);
            g_signal_connect(socket, "message",
                G_CALLBACK(+[](SoupWebsocketConnection *, gint type, GBytes *bytes, gpointer data) {
                    if (type != SOUP_WEBSOCKET_DATA_TEXT)
                        return;
                    gsize size = 0;
                    const auto *text = static_cast<const char *>(g_bytes_get_data(bytes, &size));
                    auto *owner = static_cast<WebSocketTransport *>(data);
                    emit owner->packetReceived(QByteArray(text, static_cast<qsizetype>(size)));
                }), owner);
            g_signal_connect(socket, "closed",
                G_CALLBACK(+[](SoupWebsocketConnection *, gpointer data) {
                    auto *owner = static_cast<WebSocketTransport *>(data);
                    owner->close();
                    emit owner->disconnected(false);
                }), owner);
        }, context);
}

void WebSocketTransport::close() {
    ++m_state->generation;
    m_state->timeout.stop();
    if (auto *pending = std::exchange(m_state->pending, nullptr)) {
        g_cancellable_cancel(pending);
        g_object_unref(pending);
    }
    if (auto *socket = std::exchange(m_state->socket, nullptr)) {
        g_signal_handlers_disconnect_by_data(socket, this);
        closeSocket(socket);
        releaseSocketAfterDispatch(socket);
    }
}

void WebSocketTransport::send(const QByteArray &packet) {
    auto *socket = m_state->socket;
    if (!socket || soup_websocket_connection_get_state(socket) != SOUP_WEBSOCKET_STATE_OPEN)
        return;
    auto *bytes = g_bytes_new(packet.constData(), static_cast<gsize>(packet.size()));
    soup_websocket_connection_send_message(socket, SOUP_WEBSOCKET_DATA_TEXT, bytes);
    g_bytes_unref(bytes);
}

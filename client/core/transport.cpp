#include "transport.h"

#include <QJsonDocument>
#include <QNetworkProxy>

namespace chronicle {
namespace {
constexpr int pingMs = 10000;
constexpr int deadMs = 30000;
constexpr int handshakeMs = 15000;
} // namespace

Transport::Transport(QObject *parent) : QObject(parent)
{
    m_reconnect.setSingleShot(true);
    m_handshake.setSingleShot(true);
    connect(&m_handshake, &QTimer::timeout, this, [this] { abandon("no answer from the server"); });
    // The server is on the LAN: a system proxy would only get in the way.
    m_socket.setProxy(QNetworkProxy::NoProxy);
    connect(&m_reconnect, &QTimer::timeout, this, &Transport::open);
    connect(&m_heartbeat, &QTimer::timeout, this, &Transport::heartbeat);
    connect(&m_socket, &QWebSocket::connected, this, [this] {
        m_handshake.stop();
        m_lastError.clear();
        m_lastPong.start();
        m_heartbeat.start(pingMs);
        send(m_hello);
        emit connected();
    });
    connect(&m_socket, &QWebSocket::pong, this, [this] {
        m_lastPong.restart();
        m_delayMs = 0; // the link has proved stable
    });
    connect(&m_socket, &QWebSocket::textMessageReceived, this, [this](const QString &text) {
        const QJsonObject message = QJsonDocument::fromJson(text.toUtf8()).object();
        if (message.value("type") == QJsonValue("error"))
            m_lastError = "server: " + message.value("reason").toString();
    });
    connect(&m_socket, &QWebSocket::errorOccurred, this, [this] {
        if (!m_lastError.startsWith("server: "))
            m_lastError = m_socket.errorString();
        scheduleReconnect();
    });
    connect(&m_socket, &QWebSocket::disconnected, this, [this] {
        m_heartbeat.stop();
        emit disconnected();
        scheduleReconnect();
    });
}

void Transport::start(const Config &config, const QJsonObject &hello)
{
    stop();
    m_config = config;
    m_hello = hello;
    m_running = true;
    m_delayMs = 0;
    m_lastError.clear();
    open();
}

void Transport::stop()
{
    m_running = false;
    m_reconnect.stop();
    m_heartbeat.stop();
    m_handshake.stop();
    m_socket.abort();
}

bool Transport::isConnected() const
{
    return m_socket.state() == QAbstractSocket::ConnectedState;
}

bool Transport::send(const QJsonObject &message)
{
    if (!isConnected())
        return false;
    m_socket.sendTextMessage(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    return true;
}

void Transport::open()
{
    if (!m_running)
        return;
    m_handshake.start(handshakeMs);
    m_socket.open(QUrl(agentSocketUrl(m_config.serverUrl)));
}

void Transport::scheduleReconnect()
{
    m_handshake.stop();
    if (!m_running || m_reconnect.isActive())
        return;
    m_delayMs = m_delayMs ? qMin(m_delayMs * 2, m_config.reconnectMaxMs) : m_config.reconnectMinMs;
    m_reconnect.start(m_delayMs);
}

void Transport::heartbeat()
{
    if (m_lastPong.elapsed() > deadMs)
        abandon("connection timed out");
    else
        m_socket.ping();
}

void Transport::abandon(const QString &reason)
{
    m_socket.abort();
    m_lastError = reason;
    scheduleReconnect();
}

} // namespace chronicle

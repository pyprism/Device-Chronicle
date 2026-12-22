#pragma once

#include "config.h"

#include <QElapsedTimer>
#include <QJsonObject>
#include <QTimer>
#include <QWebSocket>

namespace chronicle {

// Keeps one WebSocket to the server open, reconnecting with exponential backoff.
class Transport : public QObject {
    Q_OBJECT
public:
    explicit Transport(QObject *parent = nullptr);

    void start(const Config &config, const QJsonObject &hello);
    void stop();
    // False if there is no connection; samples are not queued.
    bool send(const QJsonObject &message);

    bool isConnected() const;
    QString lastError() const { return m_lastError; }

signals:
    void connected();
    void disconnected();

private:
    void open();
    void scheduleReconnect();
    void heartbeat();
    void abandon(const QString &reason);

    QWebSocket m_socket;
    QTimer m_reconnect;
    QTimer m_heartbeat;
    QTimer m_handshake;
    QElapsedTimer m_lastPong;
    Config m_config;
    QJsonObject m_hello;
    QString m_lastError;
    int m_delayMs = 0;
    bool m_running = false;
};

} // namespace chronicle

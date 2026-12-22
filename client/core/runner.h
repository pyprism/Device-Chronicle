#pragma once

#include "collector.h"
#include "config.h"
#include "transport.h"

#include <QLocalServer>

namespace chronicle {

// Name of the local socket between the GUI and the agent of the current user.
QString ipcName();
// Sends {"cmd": command} to a running agent. Empty if none answered.
QJsonObject askAgent(const QString &command, const QString &name = ipcName(), int timeoutMs = 1000);

// The agent: collects on a timer, sends to the server and answers the GUI.
class Runner : public QObject {
    Q_OBJECT
public:
    Runner(QString configPath, std::unique_ptr<Collector> collector, QObject *parent = nullptr);

    // False if the config cannot be used or another agent is already running.
    bool start(QString *error, const QString &socketName = ipcName());
    bool reload(QString *error);
    QJsonObject status() const;
    static QJsonObject helloMessage(const Config &config, const QJsonObject &hardware);

signals:
    void quitRequested();

private:
    void tick();
    void serve();

    QString m_configPath;
    Config m_config;
    std::unique_ptr<Collector> m_collector;
    Transport m_transport;
    QTimer m_timer;
    QLocalServer m_ipc;
    QJsonObject m_lastSample;
    // Names before exclusions, so the GUI can offer to turn them back on.
    QJsonObject m_available;
};

} // namespace chronicle

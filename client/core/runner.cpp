#include "runner.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QSysInfo>

#ifndef Q_OS_WIN
#include <unistd.h>
#endif

namespace chronicle {

QString ipcName()
{
#ifdef Q_OS_WIN
    QString user = qEnvironmentVariable("USERNAME");
    user.remove('/').remove('\\');
#else
    // Service managers do not always set USER.
    const QString user = QString::number(getuid());
#endif
    return "chronicle-agent-" + user;
}

QJsonObject askAgent(const QString &command, const QString &name, int timeoutMs)
{
    QLocalSocket socket;
    socket.connectToServer(name);
    if (!socket.waitForConnected(timeoutMs))
        return {};
    socket.write(QJsonDocument(QJsonObject{{"cmd", command}}).toJson(QJsonDocument::Compact) + '\n');
    QByteArray reply;
    while (!reply.contains('\n') && socket.waitForReadyRead(timeoutMs))
        reply += socket.readAll();
    reply += socket.readAll();
    return QJsonDocument::fromJson(reply.trimmed()).object();
}

QJsonObject Runner::helloMessage(const Config &config, const QJsonObject &hardware)
{
    const QString kernel = QSysInfo::kernelType();
    return {
        {"type", "hello"},
        {"protocol", 2},
        {"device_id", config.deviceId},
        {"name", config.deviceName},
        {"os", kernel == "winnt" ? "windows" : kernel == "darwin" ? "macos" : kernel},
        {"arch", QSysInfo::currentCpuArchitecture()},
        {"agent_version", QCoreApplication::applicationVersion()},
        {"interval_ms", config.intervalMs},
        {"hardware", hardware},
    };
}

Runner::Runner(QString configPath, std::unique_ptr<Collector> collector, QObject *parent)
    : QObject(parent), m_configPath(std::move(configPath)), m_collector(std::move(collector))
{
    connect(&m_timer, &QTimer::timeout, this, &Runner::tick);
    connect(&m_ipc, &QLocalServer::newConnection, this, &Runner::serve);
}

bool Runner::start(QString *error, const QString &socketName)
{
    // Connecting is enough: a busy agent may be slow to answer, and removing its
    // socket below would orphan it.
    QLocalSocket probe;
    probe.connectToServer(socketName);
    if (probe.waitForConnected(1000)) {
        *error = "another agent is already running";
        return false;
    }
    probe.abort();
    if (!reload(error))
        return false;
    QLocalServer::removeServer(socketName); // left behind by a crash
    m_ipc.setSocketOptions(QLocalServer::UserAccessOption);
    if (!m_ipc.listen(socketName)) {
        *error = "cannot listen on local socket: " + m_ipc.errorString();
        return false;
    }
    return true;
}

bool Runner::reload(QString *error)
{
    Config config;
    if (!Config::load(m_configPath, config, error))
        return false;
    *error = config.validate();
    if (!error->isEmpty())
        return false;
    // Keep the generated device ID and name.
    if (!config.save(m_configPath, error))
        return false;
    m_config = config;
    m_collector->setProcessScan(config.processIo, config.processUsage);
    m_transport.start(m_config, helloMessage(m_config, m_collector->hardware()));
    m_timer.start(m_config.intervalMs);
    m_collector->collect(); // primes the rate counters
    return true;
}

void Runner::tick()
{
    Sample sample = m_collector->collect();

    QJsonArray disks, interfaces, gpus, sensors;
    for (const Disk &d : sample.disks)
        disks.append(d.mount);
    for (const Interface &i : sample.network)
        interfaces.append(i.name);
    for (const Gpu &g : sample.gpus)
        gpus.append(QJsonObject{{"id", g.id}, {"name", g.name}});
    for (const Temperature &t : sample.sensors)
        sensors.append(t.name);
    m_available = {{"disks", disks}, {"interfaces", interfaces}, {"gpus", gpus}, {"sensors", sensors}};

    applyConfig(sample, m_config);
    m_lastSample = toJson(sample, QDateTime::currentMSecsSinceEpoch());
    m_transport.send(m_lastSample);
}

QJsonObject Runner::status() const
{
    return {
        {"connected", m_transport.isConnected()},
        {"error", m_transport.lastError()},
        {"server_url", m_config.serverUrl},
        {"version", QCoreApplication::applicationVersion()},
        {"sample", m_lastSample},
        {"available", m_available},
    };
}

void Runner::serve()
{
    while (QLocalSocket *socket = m_ipc.nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] {
            if (!socket->canReadLine()) {
                if (socket->bytesAvailable() > 4096)
                    socket->abort();
                return;
            }
            const QString cmd = QJsonDocument::fromJson(socket->readLine()).object().value("cmd").toString();
            QJsonObject reply{{"ok", true}};
            QString error;
            if (cmd == "status")
                reply = status();
            else if (cmd == "reload" && !reload(&error))
                reply = {{"ok", false}, {"error", error}};
            socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact) + '\n');
            socket->flush();
            socket->disconnectFromServer();
            if (cmd == "quit")
                emit quitRequested();
        });
    }
}

} // namespace chronicle

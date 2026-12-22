#include "config.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>

namespace chronicle {
namespace {

void readStrings(const QJsonObject &o, const char *key, QStringList &into)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (!v.isArray())
        return;
    into.clear();
    for (const QJsonValue &item : v.toArray())
        into.append(item.toString());
}

QUrl parseServer(const QString &serverUrl)
{
    QString text = serverUrl.trimmed();
    if (!text.contains("://"))
        text.prepend("http://");
    QUrl url(text, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || url.host().isEmpty()
        || (scheme != "http" && scheme != "https" && scheme != "ws" && scheme != "wss"))
        return {};
    QString path = url.path();
    while (path.endsWith('/'))
        path.chop(1);
    url.setPath(path);
    url.setQuery(QString());
    url.setFragment(QString());
    return url;
}

QString withScheme(const QString &serverUrl, const char *plain, const char *secure)
{
    QUrl url = parseServer(serverUrl);
    if (url.isEmpty())
        return {};
    const bool tls = url.scheme() == "https" || url.scheme() == "wss";
    url.setScheme(QLatin1String(tls ? secure : plain));
    return url.toString();
}

} // namespace

QString agentSocketUrl(const QString &serverUrl)
{
    const QString base = withScheme(serverUrl, "ws", "wss");
    return base.isEmpty() ? base : base + "/ws";
}

QString apiBaseUrl(const QString &serverUrl)
{
    return withScheme(serverUrl, "http", "https");
}

QString Config::defaultPath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath("chronicle/agent.json");
}

QJsonObject Config::toJson() const
{
    return {
        {"server_url", serverUrl}, {"device_name", deviceName}, {"device_id", deviceId},
        {"interval_ms", intervalMs}, {"reconnect_min_ms", reconnectMinMs},
        {"reconnect_max_ms", reconnectMaxMs}, {"cpu", cpu}, {"memory", memory},
        {"disks", disks}, {"network", network}, {"gpu", gpu}, {"sensors", sensors},
        {"system", system}, {"process_io", processIo}, {"process_usage", processUsage}, {"autostart", autostart},
        {"excluded_disks", QJsonArray::fromStringList(excludedDisks)},
        {"excluded_interfaces", QJsonArray::fromStringList(excludedInterfaces)},
        {"excluded_gpus", QJsonArray::fromStringList(excludedGpus)},
        {"excluded_sensors", QJsonArray::fromStringList(excludedSensors)},
        {"log_level", logLevel},
    };
}

void Config::readJson(const QJsonObject &o)
{
    serverUrl = o.value("server_url").toString(serverUrl);
    deviceName = o.value("device_name").toString(deviceName);
    deviceId = o.value("device_id").toString(deviceId);
    intervalMs = o.value("interval_ms").toInt(intervalMs);
    reconnectMinMs = o.value("reconnect_min_ms").toInt(reconnectMinMs);
    reconnectMaxMs = o.value("reconnect_max_ms").toInt(reconnectMaxMs);
    cpu = o.value("cpu").toBool(cpu);
    memory = o.value("memory").toBool(memory);
    disks = o.value("disks").toBool(disks);
    network = o.value("network").toBool(network);
    gpu = o.value("gpu").toBool(gpu);
    sensors = o.value("sensors").toBool(sensors);
    system = o.value("system").toBool(system);
    processIo = o.value("process_io").toBool(processIo);
    processUsage = o.value("process_usage").toBool(processUsage);
    autostart = o.value("autostart").toBool(autostart);
    readStrings(o, "excluded_disks", excludedDisks);
    readStrings(o, "excluded_interfaces", excludedInterfaces);
    readStrings(o, "excluded_gpus", excludedGpus);
    readStrings(o, "excluded_sensors", excludedSensors);
    logLevel = o.value("log_level").toString(logLevel);
}

void Config::normalize()
{
    if (deviceName.trimmed().isEmpty())
        deviceName = QHostInfo::localHostName();
    deviceName = deviceName.trimmed().left(64);
    if (deviceName.isEmpty())
        deviceName = "device";
    static const QString allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    bool validId = !deviceId.isEmpty() && deviceId.size() <= 64;
    for (const QChar c : std::as_const(deviceId))
        validId = validId && allowed.contains(c);
    if (!validId)
        deviceId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    intervalMs = qBound(500, intervalMs, 3600000);
    reconnectMinMs = qBound(250, reconnectMinMs, 600000);
    reconnectMaxMs = qBound(reconnectMinMs, reconnectMaxMs, 600000);
    if (logLevel != "debug" && logLevel != "warning")
        logLevel = "info";
}

QString Config::validate() const
{
    if (agentSocketUrl(serverUrl).isEmpty())
        return QStringLiteral("invalid server URL: %1").arg(serverUrl);
    return {};
}

bool Config::load(const QString &path, Config &out, QString *error)
{
    out = Config();
    QFile file(path);
    if (file.exists()) {
        if (!file.open(QIODevice::ReadOnly)) {
            if (error)
                *error = file.errorString();
            return false;
        }
        QJsonParseError parse;
        const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parse);
        if (!doc.isObject()) {
            if (error)
                *error = QStringLiteral("%1: %2").arg(path, parse.errorString());
            return false;
        }
        out.readJson(doc.object());
    }
    out.normalize();
    return true;
}

bool Config::save(const QString &path, QString *error) const
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(QJsonDocument(toJson()).toJson());
        if (file.commit())
            return true;
    }
    if (error)
        *error = file.errorString();
    return false;
}

bool Config::set(const QString &key, const QString &value, QString *error)
{
    QJsonObject o = toJson();
    auto fail = [error](const QString &message) {
        if (error)
            *error = message;
        return false;
    };
    if (!o.contains(key))
        return fail(QStringLiteral("unknown key \"%1\"").arg(key));
    const QJsonValue current = o.value(key);
    if (current.isBool()) {
        if (value != "true" && value != "false")
            return fail(key + " expects true or false");
        o.insert(key, value == "true");
    } else if (current.isDouble()) {
        bool ok = false;
        const int number = value.toInt(&ok);
        if (!ok)
            return fail(key + " expects a whole number");
        o.insert(key, number);
    } else if (current.isArray()) {
        o.insert(key, QJsonArray::fromStringList(value.split(',', Qt::SkipEmptyParts)));
    } else {
        o.insert(key, value);
    }
    readJson(o);
    normalize();
    return true;
}

void applyConfig(Sample &s, const Config &c)
{
    if (!c.cpu) {
        s.cpuUsage.reset();
        s.coreUsage.clear();
        s.cpuFreqMhz.reset();
        s.cpuTempC.reset();
        s.load.clear();
    }
    if (!c.memory) {
        s.memTotal.reset();
        s.memUsed.reset();
        s.memAvailable.reset();
        s.swapTotal.reset();
        s.swapUsed.reset();
    }
    if (!c.disks)
        s.disks.clear();
    if (!c.network)
        s.network.clear();
    if (!c.gpu)
        s.gpus.clear();
    if (!c.sensors)
        s.sensors.clear();
    if (!c.processIo) {
        s.processIo.clear();
        s.processIoNotes.clear();
    }
    if (!c.processUsage) {
        s.processUsage.clear();
        s.processUsageNotes.clear();
    }
    if (!c.system) {
        s.uptimeSeconds.reset();
        s.processes.reset();
    }
    s.disks.removeIf([&](const Disk &d) { return c.excludedDisks.contains(d.mount); });
    s.network.removeIf([&](const Interface &i) { return c.excludedInterfaces.contains(i.name); });
    s.gpus.removeIf([&](const Gpu &g) { return c.excludedGpus.contains(g.id); });
    s.sensors.removeIf([&](const Temperature &t) { return c.excludedSensors.contains(t.name); });
}

} // namespace chronicle

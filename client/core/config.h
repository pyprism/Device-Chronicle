#pragma once

#include "model.h"

#include <QJsonObject>
#include <QStringList>

namespace chronicle {

struct Config {
    QString serverUrl = QStringLiteral("http://localhost:8000");
    QString deviceName;
    QString deviceId;
    int intervalMs = 2000;
    int reconnectMinMs = 1000;
    int reconnectMaxMs = 30000;
    bool cpu = true, memory = true, disks = true, network = true;
    bool gpu = true, sensors = true, system = true;
    bool processIo = true;     // disk activity by process
    bool processUsage = true;  // CPU and memory by process
    bool autostart = true;  // the GUI installs and starts the agent at login
    QStringList excludedDisks;      // mount points
    QStringList excludedInterfaces; // interface names
    QStringList excludedGpus;       // GPU ids
    QStringList excludedSensors;    // sensor names
    QString logLevel = QStringLiteral("info"); // debug, info, warning

    static QString defaultPath();
    // A missing file gives defaults. Returns false and sets error if it cannot be parsed.
    static bool load(const QString &path, Config &out, QString *error = nullptr);
    bool save(const QString &path, QString *error = nullptr) const;
    // Sets one JSON key from text, as used by the agent's --set option.
    bool set(const QString &key, const QString &value, QString *error = nullptr);

    QJsonObject toJson() const;
    void readJson(const QJsonObject &object);
    // Gives defaults to empty fields and clamps numbers into range.
    void normalize();
    // Empty when the config can be used.
    QString validate() const;
};

// WebSocket URL for agents, or empty if the server URL is not usable.
QString agentSocketUrl(const QString &serverUrl);
// HTTP base URL without a trailing slash, or empty.
QString apiBaseUrl(const QString &serverUrl);

// Removes what the config turns off.
void applyConfig(Sample &sample, const Config &config);

} // namespace chronicle

#pragma once

#include <QString>
#include <QStringList>

namespace chronicle::service {

// File contents and command lines, separate from running them so they can be tested.
QString systemdUnit(const QString &agent, const QString &config);
QString launchdPlist(const QString &agent, const QString &config);
QString windowsRunCommand(const QString &agent, const QString &config);

// Autostart of the agent for the current user; no administrator rights needed.
bool isInstalled();
bool install(const QString &agent, const QString &config, QString *error);
bool uninstall(QString *error);
bool start(const QString &agent, const QString &config, QString *error);
bool stop(QString *error);

// Starts the agent as a plain process with this config, without the service manager.
bool startProcess(const QString &agent, const QString &config, QString *error);

enum class AutostartAction { Nothing, Install, StartService, StartProcess };
// What the GUI does when it opens. Only the default config is installed as autostart,
// because there is one entry per user and a test config would replace the real one.
// With another config the agent is just started if none is running.
AutostartAction autostartAction(bool wanted, bool defaultConfig, bool installed, bool running);

// The agent binary shipped next to the running program.
QString agentPath();

} // namespace chronicle::service

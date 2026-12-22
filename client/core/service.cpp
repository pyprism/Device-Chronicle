#include "service.h"
#include "runner.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFile>
#include <QProcess>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace chronicle::service {
namespace {

constexpr auto label = "io.github.pyprism.chronicle.agent";

// systemd: quote, and escape what it would otherwise expand.
QString unitQuote(QString s)
{
    s.replace('\\', "\\\\").replace('"', "\\\"").replace('%', "%%").replace('$', "$$");
    return '"' + s + '"';
}

[[maybe_unused]] bool run(const QString &program, const QStringList &args, QString *error)
{
    QProcess p;
    p.start(program, args);
    if (p.waitForFinished(15000) && p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0)
        return true;
    if (error) {
        QString detail = QString::fromLocal8Bit(p.readAllStandardError()).trimmed();
        if (detail.isEmpty())
            detail = p.errorString();
        *error = QStringLiteral("%1 %2: %3").arg(program, args.join(' '), detail);
    }
    return false;
}

[[maybe_unused]] bool writeFile(const QString &path, const QString &content, QString *error)
{
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly)) {
        file.write(content.toUtf8());
        if (file.commit())
            return true;
    }
    if (error)
        *error = path + ": " + file.errorString();
    return false;
}

#if defined(Q_OS_LINUX)
constexpr auto unitName = "chronicle-agent.service";
QString installedPath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation))
        .filePath(QStringLiteral("systemd/user/") + unitName);
}
#elif defined(Q_OS_MACOS)
QString installedPath()
{
    return QDir::homePath() + "/Library/LaunchAgents/" + label + ".plist";
}
QString domain()
{
    return "gui/" + QString::number(getuid());
}
#elif defined(Q_OS_WIN)
constexpr auto runKey = "HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr auto runValue = "ChronicleAgent";
#endif

bool startDetached(const QString &agent, const QString &config, QString *error)
{
    if (!QFileInfo::exists(agent)) {
        if (error)
            *error = "the agent program is missing: " + agent;
        return false;
    }
    if (QProcess::startDetached(agent, {"--config", config}))
        return true;
    if (error)
        *error = "cannot start " + agent;
    return false;
}

} // namespace

bool startProcess(const QString &agent, const QString &config, QString *error)
{
    return startDetached(agent, config, error);
}

AutostartAction autostartAction(bool wanted, bool defaultConfig, bool installed, bool running)
{
    if (!wanted)
        return AutostartAction::Nothing;
    if (!defaultConfig)
        return running ? AutostartAction::Nothing : AutostartAction::StartProcess;
    if (!installed)
        return AutostartAction::Install;
    return running ? AutostartAction::Nothing : AutostartAction::StartService;
}

QString systemdUnit(const QString &agent, const QString &config)
{
    return QStringLiteral("[Unit]\nDescription=Device Chronicle agent\n\n"
                          "[Service]\nExecStart=%1 --config %2\nRestart=on-failure\nRestartSec=5\n\n"
                          "[Install]\nWantedBy=default.target\n")
        .arg(unitQuote(agent), unitQuote(config));
}

QString launchdPlist(const QString &agent, const QString &config)
{
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
               "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
               "<plist version=\"1.0\">\n<dict>\n"
               "  <key>Label</key><string>%1</string>\n"
               "  <key>ProgramArguments</key>\n"
               "  <array><string>%2</string><string>--config</string><string>%3</string></array>\n"
               "  <key>RunAtLoad</key><true/>\n"
               "  <key>KeepAlive</key><dict><key>SuccessfulExit</key><false/></dict>\n"
               "</dict>\n</plist>\n")
        .arg(QLatin1String(label), agent.toHtmlEscaped(), config.toHtmlEscaped());
}

QString windowsRunCommand(const QString &agent, const QString &config)
{
    return QStringLiteral("\"%1\" --config \"%2\"")
        .arg(QDir::toNativeSeparators(agent), QDir::toNativeSeparators(config));
}

bool isInstalled()
{
#if defined(Q_OS_WIN)
    return QSettings(runKey, QSettings::NativeFormat).contains(runValue);
#else
    return QFile::exists(installedPath());
#endif
}

bool install(const QString &agent, const QString &config, QString *error)
{
    if (!QFileInfo::exists(agent)) {
        if (error)
            *error = "the agent program is missing: " + agent;
        return false;
    }
#if defined(Q_OS_LINUX)
    return writeFile(installedPath(), systemdUnit(agent, config), error)
        && run("systemctl", {"--user", "daemon-reload"}, error)
        && run("systemctl", {"--user", "enable", unitName}, error)
        // An agent started by hand would make the service exit as a duplicate.
        && (askAgent("quit"), true)
        && run("systemctl", {"--user", "restart", unitName}, error);
#elif defined(Q_OS_MACOS)
    if (!writeFile(installedPath(), launchdPlist(agent, config), error))
        return false;
    run("launchctl", {"bootout", domain() + '/' + label}, nullptr); // if already loaded
    if (!askAgent("ping", ipcName(), 300).isEmpty())
        askAgent("quit");
    return run("launchctl", {"bootstrap", domain(), installedPath()}, error);
#else
    QSettings settings(runKey, QSettings::NativeFormat);
    settings.setValue(runValue, windowsRunCommand(agent, config));
    settings.sync();
    if (settings.status() != QSettings::NoError) {
        if (error)
            *error = "cannot write the Run registry key";
        return false;
    }
    return !askAgent("ping", ipcName(), 300).isEmpty() || startDetached(agent, config, error);
#endif
}

bool uninstall(QString *error)
{
    const bool wasInstalled = isInstalled();
#if defined(Q_OS_LINUX)
    if (wasInstalled) {
        run("systemctl", {"--user", "disable", "--now", unitName}, nullptr);
        if (!QFile::remove(installedPath())) {
            if (error)
                *error = "cannot remove " + installedPath();
            return false;
        }
        run("systemctl", {"--user", "daemon-reload"}, nullptr);
    }
#elif defined(Q_OS_MACOS)
    if (wasInstalled) {
        run("launchctl", {"bootout", domain() + '/' + label}, nullptr);
        if (!QFile::remove(installedPath())) {
            if (error)
                *error = "cannot remove " + installedPath();
            return false;
        }
    }
#else
    Q_UNUSED(error);
    if (wasInstalled)
        QSettings(runKey, QSettings::NativeFormat).remove(runValue);
#endif
    askAgent("quit"); // an agent started by hand
    return true;
}

bool start(const QString &agent, const QString &config, QString *error)
{
#if defined(Q_OS_LINUX)
    if (isInstalled())
        return run("systemctl", {"--user", "start", unitName}, error);
#elif defined(Q_OS_MACOS)
    if (isInstalled()) {
        run("launchctl", {"bootstrap", domain(), installedPath()}, nullptr); // if not loaded
        return run("launchctl", {"kickstart", domain() + '/' + label}, error);
    }
#endif
    return startDetached(agent, config, error);
}

bool stop(QString *error)
{
#if defined(Q_OS_LINUX)
    if (isInstalled() && !run("systemctl", {"--user", "stop", unitName}, error))
        return false;
#else
    Q_UNUSED(error);
#endif
    askAgent("quit"); // exits successfully, so no service manager restarts it
    return true;
}

QString agentPath()
{
    // Inside an AppImage-like or bundle layout the agent sits next to the GUI.
    const QString name =
#ifdef Q_OS_WIN
        "chronicle-agent.exe";
#else
        "chronicle-agent";
#endif
    const QDir here(QCoreApplication::applicationDirPath());
    QStringList candidates{here.filePath(name)};
#ifdef Q_OS_MACOS
    // A build tree keeps the agent beside "Device Chronicle.app", not inside it.
    candidates << here.filePath("../../../" + name);
#endif
    for (const QString &candidate : candidates) {
        if (QFileInfo::exists(candidate))
            return QDir::cleanPath(candidate);
    }
    return candidates.first();
}

} // namespace chronicle::service

#include "collector.h"
#include "config.h"
#include "logging.h"
#include "runner.h"
#include "service.h"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QThread>

#include <cstdio>

#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#include <QSocketNotifier>
#endif

using namespace chronicle;

namespace {

int fail(const QString &message)
{
    fprintf(stderr, "chronicle-agent: %s\n", qPrintable(message));
    return 1;
}

void print(const QJsonObject &o)
{
    fputs(QJsonDocument(o).toJson().constData(), stdout);
}

#ifndef Q_OS_WIN
int signalPipe[2];
#endif

// Ctrl+C and service stop must exit successfully, so nothing restarts the agent.
void quitOnSignals(QCoreApplication &app)
{
#ifndef Q_OS_WIN
    if (pipe(signalPipe) != 0)
        return;
    auto *notifier = new QSocketNotifier(signalPipe[0], QSocketNotifier::Read, &app);
    QObject::connect(notifier, &QSocketNotifier::activated, &app, &QCoreApplication::quit);
    const auto forward = [](int) { const char c = 1; (void)!write(signalPipe[1], &c, 1); };
    std::signal(SIGINT, forward);
    std::signal(SIGTERM, forward);
#else
    Q_UNUSED(app);
#endif
}

} // namespace

int main(int argc, char *argv[])
{
#ifdef Q_OS_WIN
    // Built without a console window; attach to the caller's terminal if there is one.
    if (!GetStdHandle(STD_OUTPUT_HANDLE) && AttachConsole(ATTACH_PARENT_PROCESS)) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
#endif
    QCoreApplication app(argc, argv);
    app.setApplicationName("chronicle-agent");
    app.setApplicationVersion(CHRONICLE_VERSION);

    QCommandLineParser parser;
    parser.setApplicationDescription("Device Chronicle agent: sends this machine's metrics to the server.");
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption configOption("config", "Config file.", "path", Config::defaultPath());
    const QCommandLineOption setOption("set", "Change a setting and exit. Repeatable.", "key=value");
    const QCommandLineOption showOption("show-config", "Print the settings and exit.");
    const QCommandLineOption onceOption("once", "Print one sample and exit, sending nothing.");
    const QCommandLineOption statusOption("status", "Print the status of the running agent.");
    const QCommandLineOption installOption("install-service", "Start the agent now and at login.");
    const QCommandLineOption uninstallOption("uninstall-service", "Stop the agent and remove autostart.");
    parser.addOptions({configOption, setOption, showOption, onceOption, statusOption, installOption, uninstallOption});
    parser.process(app);

    const QString path = QFileInfo(parser.value(configOption)).absoluteFilePath();
    QString error;

    if (parser.isSet(uninstallOption))
        return service::uninstall(&error) ? 0 : fail(error);
    if (parser.isSet(statusOption)) {
        const QJsonObject status = askAgent("status");
        if (status.isEmpty())
            return fail("no agent is running");
        print(status);
        return 0;
    }

    Config config;
    if (!Config::load(path, config, &error))
        return fail(error);

    if (parser.isSet(setOption)) {
        for (const QString &pair : parser.values(setOption)) {
            const qsizetype at = pair.indexOf('=');
            if (at < 1)
                return fail("--set expects key=value");
            if (!config.set(pair.left(at), pair.mid(at + 1), &error))
                return fail(error);
        }
        if (error = config.validate(); !error.isEmpty())
            return fail(error);
        if (!config.save(path, &error))
            return fail(error);
        askAgent("reload");
        return 0;
    }
    if (parser.isSet(showOption)) {
        print(config.toJson());
        return 0;
    }
    if (parser.isSet(onceOption)) {
        auto collector = createCollector();
        collector->setProcessScan(config.processIo, config.processUsage);
        collector->collect();
        QThread::msleep(1000); // rates need two readings
        Sample sample = collector->collect();
        applyConfig(sample, config);
        print(toJson(sample, QDateTime::currentMSecsSinceEpoch()));
        return 0;
    }
    if (parser.isSet(installOption)) {
        if (error = config.validate(); !error.isEmpty())
            return fail(error);
        if (!config.save(path, &error)
            || !service::install(QCoreApplication::applicationFilePath(), path, &error))
            return fail(error);
        return 0;
    }

    installLogging(config.logLevel);
    Runner runner(path, createCollector());
    if (!runner.start(&error))
        return fail(error);
    QObject::connect(&runner, &Runner::quitRequested, &app, &QCoreApplication::quit);
    quitOnSignals(app);
    qInfo().noquote() << "agent started, server" << config.serverUrl;
    return app.exec();
}

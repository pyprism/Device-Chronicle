#include "mainwindow.h"
#include "runner.h"

#include <QApplication>
#include <QCommandLineParser>
#include <QFileInfo>
#include <QMenu>
#include <QPainter>
#include <QSystemTrayIcon>

namespace {

// Drawn in code so no image has to be shipped.
QIcon appIcon()
{
    QPixmap pixmap(64, 64);
    pixmap.fill(Qt::transparent);
    QPainter p(&pixmap);
    p.setRenderHint(QPainter::Antialiasing);
    p.setBrush(QColor("#1f6feb"));
    p.setPen(Qt::NoPen);
    p.drawEllipse(2, 2, 60, 60);
    p.setPen(QPen(Qt::white, 5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.drawPolyline(QPolygon{{QPoint(12, 36), QPoint(22, 36), QPoint(29, 20), QPoint(37, 46), QPoint(43, 30), QPoint(52, 30)}});
    return QIcon(pixmap);
}

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName("chronicle");
    app.setApplicationDisplayName("Device Chronicle");
    app.setApplicationVersion(CHRONICLE_VERSION);
    app.setWindowIcon(appIcon());

    QCommandLineParser parser;
    parser.addHelpOption();
    parser.addVersionOption();
    const QCommandLineOption configOption("config", "Config file.", "path", chronicle::Config::defaultPath());
    parser.addOption(configOption);
    parser.process(app);

    MainWindow window(QFileInfo(parser.value(configOption)).absoluteFilePath());
    QSystemTrayIcon tray(appIcon());
    QMenu menu;
    if (QSystemTrayIcon::isSystemTrayAvailable()) {
        auto show = [&window] {
            window.show();
            window.raise();
            window.activateWindow();
        };
        menu.addAction("Open", &window, show);
        menu.addAction("Quit window (agent keeps running)", &app, &QApplication::quit);
        QObject::connect(&tray, &QSystemTrayIcon::activated, &window, [show](QSystemTrayIcon::ActivationReason r) {
            if (r == QSystemTrayIcon::Trigger)
                show();
        });
        tray.setContextMenu(&menu);
        tray.setToolTip("Device Chronicle");
        tray.show();
        window.setKeepInTray(true);
        app.setQuitOnLastWindowClosed(false);
#ifdef Q_OS_MACOS
        // Clicking the Dock icon brings a closed window back.
        QObject::connect(&app, &QGuiApplication::applicationStateChanged, &window, [&window, show](Qt::ApplicationState s) {
            if (s == Qt::ApplicationActive && !window.isVisible())
                show();
        });
#endif
    }
    window.show();
    return app.exec();
}

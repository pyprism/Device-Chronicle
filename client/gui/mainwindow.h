#pragma once

#include "collector.h"
#include "config.h"

#include <QCheckBox>
#include <QComboBox>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QNetworkAccessManager>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>

#include <functional>

class QNetworkReply;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QString configPath, QWidget *parent = nullptr);
    // When true, closing the window hides it (there is a tray icon).
    void setKeepInTray(bool keep) { m_keepInTray = keep; }

protected:
    void closeEvent(QCloseEvent *event) override;
    void showEvent(QShowEvent *event) override;

private:
    QWidget *connectionPage();
    QWidget *metricsPage();
    QWidget *servicePage();
    QWidget *serverPage();
    QWidget *statusPage();

    void showConfig();
    chronicle::Config readForm() const;
    bool apply();
    void refreshStatus();
    void runAutostart();
    void refreshChoices(const QJsonObject &available);
    void refreshServer();
    void request(const QByteArray &method, const QString &path, const QJsonObject &body,
                 std::function<void(const QJsonObject &)> done);
    void report(const QString &message, bool isError = false);

    QString m_configPath;
    chronicle::Config m_config;
    bool m_keepInTray = false;
    bool m_autostartDone = false;
    QNetworkAccessManager m_network;
    QTimer m_statusTimer;
    std::unique_ptr<chronicle::Collector> m_localCollector;

    QTabWidget *m_tabs = nullptr;
    QLineEdit *m_server = nullptr, *m_name = nullptr;
    QSpinBox *m_interval = nullptr, *m_reconnectMin = nullptr, *m_reconnectMax = nullptr;
    QLabel *m_testResult = nullptr;
    QList<QPair<QCheckBox *, bool chronicle::Config::*>> m_groups;
    QListWidget *m_disks = nullptr, *m_interfaces = nullptr, *m_gpus = nullptr, *m_sensors = nullptr;
    QLabel *m_serviceState = nullptr;
    QComboBox *m_logLevel = nullptr;
    QPlainTextEdit *m_log = nullptr;
    QSpinBox *m_retention = nullptr;
    QTableWidget *m_devices = nullptr;
    QLabel *m_connectionState = nullptr;
    QLabel *m_version = nullptr;
    QTableWidget *m_values = nullptr;
};

#include "mainwindow.h"

#include "logging.h"
#include "runner.h"
#include "service.h"

#include <QCloseEvent>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QPushButton>
#include <QScrollBar>
#include <QStatusBar>
#include <QVBoxLayout>

using namespace chronicle;

namespace {

QSpinBox *spin(int min, int max, const QString &suffix)
{
    auto *box = new QSpinBox;
    box->setRange(min, max);
    box->setSuffix(suffix);
    return box;
}

QPushButton *button(const QString &text, QWidget *parent, std::function<void()> onClick)
{
    auto *b = new QPushButton(text);
    QObject::connect(b, &QPushButton::clicked, parent, std::move(onClick));
    return b;
}

QTableWidget *table(const QStringList &headers)
{
    auto *t = new QTableWidget(0, int(headers.size()));
    t->setHorizontalHeaderLabels(headers);
    t->horizontalHeader()->setStretchLastSection(true);
    t->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    t->verticalHeader()->hide();
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setSelectionMode(QAbstractItemView::SingleSelection);
    return t;
}

// Checked means "send it". Entries already excluded stay listed even if absent.
void fillChoices(QListWidget *list, const QList<QPair<QString, QString>> &items, const QStringList &excluded)
{
    QHash<QString, Qt::CheckState> current;
    for (int i = 0; i < list->count(); ++i)
        current.insert(list->item(i)->data(Qt::UserRole).toString(), list->item(i)->checkState());
    auto all = items;
    for (const QString &id : excluded) {
        if (std::none_of(all.begin(), all.end(), [&](const auto &p) { return p.first == id; }))
            all.append({id, id});
    }
    list->clear();
    for (const auto &[id, label] : std::as_const(all)) {
        auto *item = new QListWidgetItem(label, list);
        item->setData(Qt::UserRole, id);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(current.value(id, excluded.contains(id) ? Qt::Unchecked : Qt::Checked));
    }
}

QStringList unchecked(const QListWidget *list)
{
    QStringList out;
    for (int i = 0; i < list->count(); ++i) {
        if (list->item(i)->checkState() == Qt::Unchecked)
            out.append(list->item(i)->data(Qt::UserRole).toString());
    }
    return out;
}

void flatten(const QString &prefix, const QJsonValue &value, QList<QPair<QString, QString>> &out)
{
    if (value.isObject()) {
        const QJsonObject o = value.toObject();
        for (auto it = o.begin(); it != o.end(); ++it)
            flatten(prefix.isEmpty() ? it.key() : prefix + '.' + it.key(), it.value(), out);
    } else if (value.isArray()) {
        const QJsonArray a = value.toArray();
        for (qsizetype i = 0; i < a.size(); ++i)
            flatten(prefix + '[' + QString::number(i) + ']', a[i], out);
    } else {
        out.append({prefix, value.isDouble() ? QString::number(value.toDouble(), 'g', 12)
                                             : value.toVariant().toString()});
    }
}

} // namespace

MainWindow::MainWindow(QString configPath, QWidget *parent)
    : QMainWindow(parent), m_configPath(std::move(configPath))
{
    setWindowTitle(QStringLiteral("Device Chronicle %1").arg(QCoreApplication::applicationVersion()));
    resize(720, 560);
    m_network.setProxy(QNetworkProxy::NoProxy);

    QString error;
    if (!Config::load(m_configPath, m_config, &error))
        QMessageBox::warning(this, "Device Chronicle", "The config file could not be read; showing defaults.\n" + error);
    else if (!QFile::exists(m_configPath))
        m_config.save(m_configPath); // so the agent and this window agree on the device ID

    m_tabs = new QTabWidget;
    m_tabs->addTab(connectionPage(), "Connection");
    m_tabs->addTab(metricsPage(), "Metrics");
    m_tabs->addTab(servicePage(), "Service");
    m_tabs->addTab(serverPage(), "Server");
    m_tabs->addTab(statusPage(), "Status");

    auto *central = new QWidget;
    auto *layout = new QVBoxLayout(central);
    layout->addWidget(m_tabs);
    auto *applyButton = button("Save and apply", this, [this] { apply(); });
    layout->addWidget(applyButton, 0, Qt::AlignRight);
    setCentralWidget(central);
    // Always visible, so a bug report can say which build it came from.
    m_version = new QLabel(QStringLiteral("Version %1").arg(QCoreApplication::applicationVersion()));
    m_version->setTextInteractionFlags(Qt::TextSelectableByMouse);
    statusBar()->addPermanentWidget(m_version);

    showConfig();
    connect(&m_statusTimer, &QTimer::timeout, this, &MainWindow::refreshStatus);
    m_statusTimer.start(2000);
    // The Server tab has its own buttons; it loads when first opened.
    connect(m_tabs, &QTabWidget::currentChanged, this, [this, applyButton](int index) {
        const QString title = m_tabs->tabText(index);
        applyButton->setVisible(title == "Connection" || title == "Metrics" || title == "Service");
        if (title == "Server")
            refreshServer();
    });
}

QWidget *MainWindow::connectionPage()
{
    auto *page = new QWidget;
    auto *form = new QFormLayout(page);
    form->setFieldGrowthPolicy(QFormLayout::ExpandingFieldsGrow);
    m_server = new QLineEdit;
    m_server->setPlaceholderText("http://192.168.1.10:8000");
    m_name = new QLineEdit;
    m_name->setMaxLength(64);
    m_interval = spin(500, 3600000, " ms");
    m_reconnectMin = spin(250, 600000, " ms");
    m_reconnectMax = spin(250, 600000, " ms");
    m_testResult = new QLabel;
    m_testResult->setTextFormat(Qt::PlainText);
    m_testResult->setWordWrap(true);
    form->addRow("Server URL", m_server);
    form->addRow("Device name", m_name);
    form->addRow("Send every", m_interval);
    form->addRow("First retry after", m_reconnectMin);
    form->addRow("Longest retry delay", m_reconnectMax);
    form->addRow(button("Test connection", this, [this] {
        m_testResult->setText("Testing...");
        request("GET", "/healthz", {}, [this](const QJsonObject &reply) {
            m_testResult->setText(reply.value("protocol").toInt() == 2 ? "Server reachable."
                                                                       : "That server speaks another protocol.");
        });
    }), m_testResult);
    return page;
}

QWidget *MainWindow::metricsPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    auto *groups = new QHBoxLayout;
    const QList<QPair<QString, bool Config::*>> names{
        {"CPU", &Config::cpu}, {"Memory", &Config::memory}, {"Disks", &Config::disks},
        {"Network", &Config::network}, {"GPU", &Config::gpu}, {"Temperatures", &Config::sensors},
        {"System", &Config::system}, {"Disk activity by process", &Config::processIo},
        {"CPU and memory by process", &Config::processUsage}};
    for (const auto &[text, member] : names) {
        auto *box = new QCheckBox(text);
        groups->addWidget(box);
        m_groups.append({box, member});
    }
    layout->addLayout(groups);

    auto *grid = new QGridLayout;
    const QList<QPair<QString, QListWidget **>> lists{
        {"Disks", &m_disks}, {"Network interfaces", &m_interfaces}, {"GPUs", &m_gpus},
        {"Temperature sensors", &m_sensors}};
    for (int i = 0; i < lists.size(); ++i) {
        auto *group = new QGroupBox(lists[i].first);
        auto *inner = new QVBoxLayout(group);
        *lists[i].second = new QListWidget;
        inner->addWidget(*lists[i].second);
        grid->addWidget(group, i / 2, i % 2);
    }
    layout->addLayout(grid);
    return page;
}

QWidget *MainWindow::servicePage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    m_serviceState = new QLabel;
    layout->addWidget(m_serviceState);

    auto *buttons = new QHBoxLayout;
    auto act = [this](const QString &done, std::function<bool(QString *)> action) {
        QString error;
        if (action(&error))
            report(done);
        else
            report(error, true);
        refreshStatus();
    };
    buttons->addWidget(button("Install autostart", this, [this, act] {
        m_config.autostart = true; // what the GUI restores the next time it opens
        if (apply())
            act("Autostart installed.", [this](QString *e) {
                return service::install(service::agentPath(), m_configPath, e);
            });
    }));
    buttons->addWidget(button("Remove autostart", this, [this, act] {
        act("Autostart removed.", [this](QString *e) {
            if (!service::uninstall(e))
                return false;
            // Without this the GUI would install it again at the next start.
            m_config.autostart = false;
            return m_config.save(m_configPath, e);
        });
    }));
    buttons->addWidget(button("Start", this, [this, act] {
        if (apply())
            act("Start requested.", [this](QString *e) {
                return service::start(service::agentPath(), m_configPath, e);
            });
    }));
    buttons->addWidget(button("Stop", this, [act] {
        act("Stop requested.", [](QString *e) { return service::stop(e); });
    }));
    buttons->addStretch();
    layout->addLayout(buttons);
#ifdef Q_OS_LINUX
    auto *hint = new QLabel("On a machine nobody logs in to, also run once: loginctl enable-linger $USER");
    hint->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(hint);
#endif

    auto *level = new QFormLayout;
    m_logLevel = new QComboBox;
    m_logLevel->addItems({"debug", "info", "warning"});
    level->addRow("Log level (applies after agent restart)", m_logLevel);
    layout->addLayout(level);
    m_log = new QPlainTextEdit;
    m_log->setReadOnly(true);
    m_log->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    layout->addWidget(m_log);
    return page;
}

QWidget *MainWindow::serverPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    auto *note = new QLabel("These settings live on the server. There is no login: anyone on your network can change them.");
    note->setWordWrap(true);
    layout->addWidget(note);

    auto *row = new QHBoxLayout;
    row->addWidget(new QLabel("Keep history for"));
    m_retention = spin(1, 1440, " min");
    row->addWidget(m_retention);
    row->addWidget(button("Save", this, [this] {
        request("PUT", "/api/v1/settings", {{"retention_seconds", m_retention->value() * 60}},
                [this](const QJsonObject &) { report("Server settings saved."); });
    }));
    row->addStretch();
    row->addWidget(button("Refresh", this, [this] { refreshServer(); }));
    layout->addLayout(row);

    m_devices = table({"Name", "State", "ID"});
    layout->addWidget(m_devices);

    auto selected = [this] {
        const int current = m_devices->currentRow();
        return current < 0 ? QString() : m_devices->item(current, 2)->text();
    };
    auto *actions = new QHBoxLayout;
    actions->addWidget(button("Rename...", this, [this, selected] {
        const QString id = selected();
        if (id.isEmpty())
            return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, "Rename device", "Name (empty restores the agent's name)",
                                                   QLineEdit::Normal,
                                                   m_devices->item(m_devices->currentRow(), 0)->text(), &ok);
        if (ok)
            request("PATCH", "/api/v1/devices/" + id, {{"name", name.trimmed().left(64)}},
                    [this](const QJsonObject &) { refreshServer(); });
    }));
    actions->addWidget(button("Remove", this, [this, selected] {
        const QString id = selected();
        if (!id.isEmpty()
            && QMessageBox::question(this, "Remove device", "Remove this device and its history from the server?")
                   == QMessageBox::Yes)
            request("DELETE", "/api/v1/devices/" + id, {}, [this](const QJsonObject &) { refreshServer(); });
    }));
    actions->addStretch();
    layout->addLayout(actions);
    return page;
}

QWidget *MainWindow::statusPage()
{
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    m_connectionState = new QLabel;
    m_connectionState->setTextFormat(Qt::PlainText);
    m_connectionState->setWordWrap(true);
    layout->addWidget(m_connectionState);
    m_values = table({"Metric", "Value"});
    layout->addWidget(m_values);
    return page;
}

void MainWindow::showConfig()
{
    m_server->setText(m_config.serverUrl);
    m_name->setText(m_config.deviceName);
    m_interval->setValue(m_config.intervalMs);
    m_reconnectMin->setValue(m_config.reconnectMinMs);
    m_reconnectMax->setValue(m_config.reconnectMaxMs);
    for (const auto &[box, member] : std::as_const(m_groups))
        box->setChecked(m_config.*member);
    m_logLevel->setCurrentText(m_config.logLevel);
}

Config MainWindow::readForm() const
{
    Config c = m_config;
    c.serverUrl = m_server->text().trimmed();
    c.deviceName = m_name->text();
    c.intervalMs = m_interval->value();
    c.reconnectMinMs = m_reconnectMin->value();
    c.reconnectMaxMs = m_reconnectMax->value();
    for (const auto &[box, member] : m_groups)
        c.*member = box->isChecked();
    // A list that was never filled keeps what the file said.
    if (m_disks->count())
        c.excludedDisks = unchecked(m_disks);
    if (m_interfaces->count())
        c.excludedInterfaces = unchecked(m_interfaces);
    if (m_gpus->count())
        c.excludedGpus = unchecked(m_gpus);
    if (m_sensors->count())
        c.excludedSensors = unchecked(m_sensors);
    c.logLevel = m_logLevel->currentText();
    c.normalize();
    return c;
}

bool MainWindow::apply()
{
    const Config config = readForm();
    QString error = config.validate();
    if (!error.isEmpty() || !config.save(m_configPath, &error)) {
        report(error, true);
        return false;
    }
    m_config = config;
    showConfig();
    const QJsonObject reply = askAgent("reload");
    if (reply.isEmpty())
        report("Saved. The agent is not running; start it on the Service tab.");
    else if (!reply.value("ok").toBool())
        report(reply.value("error").toString(), true);
    else
        report("Saved and applied.");
    return true;
}

void MainWindow::refreshStatus()
{
    if (!isVisible())
        return;
    const QJsonObject status = askAgent("status", ipcName(), 300);
    const bool running = !status.isEmpty();
    const QString gui = QCoreApplication::applicationVersion();
    const QString agent = status.value("version").toString();
    m_version->setText(!running || agent.isEmpty() ? QStringLiteral("Version %1").arg(gui)
                       : agent == gui ? QStringLiteral("Version %1").arg(gui)
                                      : QStringLiteral("App %1 · agent %2 (restart the agent to update it)").arg(gui, agent));
    m_serviceState->setText(QStringLiteral("Autostart: %1.   Agent: %2.")
                                .arg(service::isInstalled() ? "installed" : "not installed",
                                     running ? "running" : "stopped"));

    if (!running) {
        m_connectionState->setText("The agent is not running.");
        m_values->setRowCount(0);
    } else {
        const QString error = status.value("error").toString();
        m_connectionState->setText(status.value("connected").toBool()
                                       ? "Connected to " + status.value("server_url").toString()
                                       : "Not connected" + (error.isEmpty() ? QString() : ": " + error));
        QList<QPair<QString, QString>> values;
        QJsonObject sample = status.value("sample").toObject();
        sample.remove("type");
        sample.remove("ts");
        flatten({}, sample, values);
        m_values->setRowCount(int(values.size()));
        for (int i = 0; i < values.size(); ++i) {
            m_values->setItem(i, 0, new QTableWidgetItem(values[i].first));
            m_values->setItem(i, 1, new QTableWidgetItem(values[i].second));
        }
        refreshChoices(status.value("available").toObject());
    }

    QFile log(logPath());
    if (m_log->isVisible() && log.open(QIODevice::ReadOnly)) {
        log.seek(qMax<qint64>(0, log.size() - 16384));
        const QString text = QString::fromUtf8(log.readAll());
        if (text != m_log->toPlainText()) {
            m_log->setPlainText(text);
            m_log->verticalScrollBar()->setValue(m_log->verticalScrollBar()->maximum());
        }
    }
}

void MainWindow::refreshChoices(const QJsonObject &available)
{
    if (available.isEmpty())
        return;
    auto plain = [&](const char *key) {
        QList<QPair<QString, QString>> out;
        for (const QJsonValue &v : available.value(QLatin1String(key)).toArray())
            out.append({v.toString(), v.toString()});
        return out;
    };
    QList<QPair<QString, QString>> gpus;
    for (const QJsonValue &v : available.value("gpus").toArray())
        gpus.append({v["id"].toString(), v["name"].toString() + " (" + v["id"].toString() + ")"});
    fillChoices(m_disks, plain("disks"), m_config.excludedDisks);
    fillChoices(m_interfaces, plain("interfaces"), m_config.excludedInterfaces);
    fillChoices(m_gpus, gpus, m_config.excludedGpus);
    fillChoices(m_sensors, plain("sensors"), m_config.excludedSensors);
}

void MainWindow::runAutostart()
{
    const QString agent = service::agentPath();
    const bool defaultConfig = QFileInfo(m_configPath).absoluteFilePath()
                               == QFileInfo(Config::defaultPath()).absoluteFilePath();
    const bool running = !askAgent("ping", ipcName(), 300).isEmpty();
    QString error;
    switch (service::autostartAction(m_config.autostart, defaultConfig, service::isInstalled(), running)) {
    case service::AutostartAction::Nothing:
        break;
    case service::AutostartAction::Install:
        if (service::install(agent, m_configPath, &error)) {
            report("Autostart installed: the agent now starts at login. Turn it off with Remove autostart.");
        } else {
            // For example Linux without a systemd user session. Run it this once anyway.
            report("Autostart could not be installed (" + error + "). The agent runs for this session only.", true);
            service::startProcess(agent, m_configPath, &error);
        }
        break;
    case service::AutostartAction::StartService:
        if (!service::start(agent, m_configPath, &error))
            report("The agent could not be started: " + error, true);
        break;
    case service::AutostartAction::StartProcess:
        if (!service::startProcess(agent, m_configPath, &error))
            report("The agent could not be started: " + error, true);
        break;
    }
    refreshStatus();
}

void MainWindow::showEvent(QShowEvent *event)
{
    QMainWindow::showEvent(event);
    if (!m_autostartDone) {
        m_autostartDone = true;
        QTimer::singleShot(0, this, [this] { runAutostart(); }); // after the window is on screen
    }
    // Without a running agent, look at the hardware here so the lists are usable.
    if (!m_localCollector && askAgent("ping", ipcName(), 300).isEmpty()) {
        m_localCollector = createCollector();
        const Sample s = m_localCollector->collect();
        QJsonArray disks, interfaces, gpus, sensors;
        for (const Disk &d : s.disks)
            disks.append(d.mount);
        for (const Interface &i : s.network)
            interfaces.append(i.name);
        for (const Gpu &g : s.gpus)
            gpus.append(QJsonObject{{"id", g.id}, {"name", g.name}});
        for (const Temperature &t : s.sensors)
            sensors.append(t.name);
        refreshChoices({{"disks", disks}, {"interfaces", interfaces}, {"gpus", gpus}, {"sensors", sensors}});
    }
    QTimer::singleShot(0, this, &MainWindow::refreshStatus);
}

void MainWindow::refreshServer()
{
    request("GET", "/api/v1/settings", {}, [this](const QJsonObject &reply) {
        m_retention->setValue(reply.value("retention_seconds").toInt() / 60);
    });
    request("GET", "/api/v1/devices", {}, [this](const QJsonObject &reply) {
        const QJsonArray devices = reply.value("devices").toArray();
        m_devices->setRowCount(int(devices.size()));
        for (int i = 0; i < devices.size(); ++i) {
            const QJsonValue d = devices[i];
            m_devices->setItem(i, 0, new QTableWidgetItem(d["name"].toString()));
            m_devices->setItem(i, 1, new QTableWidgetItem(d["online"].toBool() ? "online" : "offline"));
            m_devices->setItem(i, 2, new QTableWidgetItem(d["id"].toString()));
        }
    });
}

// Talks to the server named on the Connection tab, saved or not.
void MainWindow::request(const QByteArray &method, const QString &path, const QJsonObject &body,
                         std::function<void(const QJsonObject &)> done)
{
    const QString base = apiBaseUrl(m_server->text());
    if (base.isEmpty()) {
        report("Invalid server URL.", true);
        return;
    }
    QNetworkRequest req{QUrl(base + path)};
    req.setTransferTimeout(5000);
    QByteArray data;
    if (!body.isEmpty()) {
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        data = QJsonDocument(body).toJson(QJsonDocument::Compact);
    }
    QNetworkReply *reply = m_network.sendCustomRequest(req, method, data);
    connect(reply, &QNetworkReply::finished, this, [this, reply, done = std::move(done)] {
        reply->deleteLater();
        const QJsonObject result = QJsonDocument::fromJson(reply->readAll()).object();
        if (reply->error() != QNetworkReply::NoError) {
            const QString detail = result.value("error").toString(reply->errorString());
            m_testResult->setText(detail);
            report(detail, true);
            return;
        }
        done(result);
    });
}

void MainWindow::report(const QString &message, bool isError)
{
    statusBar()->showMessage(message, isError ? 0 : 5000);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (m_keepInTray) {
        hide();
        event->ignore();
    } else {
        QMainWindow::closeEvent(event);
    }
}

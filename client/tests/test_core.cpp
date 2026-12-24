#include "config.h"
#include "runner.h"
#include "service.h"
#include "trackers.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QWebSocket>
#include <QWebSocketServer>

using namespace chronicle;

namespace {

class FakeCollector : public Collector {
public:
    Sample collect() override
    {
        Sample s;
        s.cpuUsage = 42;
        s.disks = {{"a", "/", 10, 5}, {"b", "/data", 10, 5}};
        return s;
    }
    QJsonObject hardware() override { return {{"cpu_cores", 4}}; }
};

QJsonObject parse(const QString &text)
{
    return QJsonDocument::fromJson(text.toUtf8()).object();
}

} // namespace

class TestCore : public QObject {
    Q_OBJECT
private slots:
    void configRoundTrip()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("sub/agent.json");
        Config c;
        QVERIFY(Config::load(path, c));
        QVERIFY(!c.deviceId.isEmpty());
        QVERIFY(c.set("server_url", "http://nas:9000"));
        QVERIFY(c.set("gpu", "false"));
        QVERIFY(c.set("excluded_disks", "/a,/b"));
        QVERIFY(c.set("interval_ms", "1"));
        QCOMPARE(c.intervalMs, 500);
        QString error;
        QVERIFY(!c.set("nope", "1", &error));
        QVERIFY(!c.set("interval_ms", "fast", &error));
        QVERIFY(!c.set("gpu", "yes", &error));
        QVERIFY(c.save(path));

        Config again;
        QVERIFY(Config::load(path, again));
        QCOMPARE(again.toJson(), c.toJson());
    }

    void brokenConfigIsAnError()
    {
        QTemporaryDir dir;
        QFile file(dir.filePath("agent.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("{nope");
        file.close();
        Config c;
        QString error;
        QVERIFY(!Config::load(file.fileName(), c, &error));
        QVERIFY(!error.isEmpty());
    }

    void urls()
    {
        QCOMPARE(agentSocketUrl("nas:8000"), QString("ws://nas:8000/ws"));
        QCOMPARE(agentSocketUrl("https://host/chronicle/"), QString("wss://host/chronicle/ws"));
        QCOMPARE(apiBaseUrl("ws://10.0.0.2:8000?x=1"), QString("http://10.0.0.2:8000"));
        QVERIFY(agentSocketUrl("ftp://nas").isEmpty());
        QVERIFY(agentSocketUrl("").isEmpty());
    }

    void missingValuesAreOmitted()
    {
        Sample s;
        s.memTotal = 8;
        const QJsonObject o = toJson(s, 5);
        QCOMPARE(o.keys(), QStringList({"memory", "ts", "type"}));
        QCOMPARE(o["memory"].toObject().keys(), QStringList({"total_bytes"}));
    }

    void exclusions()
    {
        Sample s = FakeCollector().collect();
        Config c;
        c.excludedDisks = {"/data"};
        applyConfig(s, c);
        QCOMPARE(s.disks.size(), 1);
        c.cpu = false;
        applyConfig(s, c);
        QVERIFY(!s.cpuUsage);
    }

    void trackers()
    {
        CpuTracker cpu;
        Sample first, second;
        cpu.update({{10, 100}, {0, 100}}, first);
        QVERIFY(!first.cpuUsage);
        cpu.update({{60, 200}, {0, 200}}, second);
        QCOMPARE(*second.cpuUsage, 25.0);
        QCOMPARE(second.coreUsage, QList<double>({50, 0}));

        NetTracker net;
        QVERIFY(!net.update({{"eth0", 1000, 1000}}, 1000)[0].rxPerSecond);
        const auto rates = net.update({{"eth0", 3000, 500}}, 3000);
        QCOMPARE(*rates[0].rxPerSecond, 1000.0);
        QVERIFY(!rates[0].txPerSecond); // counter reset

        RateTracker rate;
        rate.update("gone", 1, 100);
        rate.update("kept", 1, 100);
        rate.update("kept", 2, 200);
        rate.prune(200);
        QCOMPARE(rate.size(), qsizetype(1));
    }

    void processTracker()
    {
        ProcessIoTracker tracker;
        QList<ProcessCounter> counters;
        for (int i = 1; i <= 30; ++i)
            counters.append({i, 1, "p" + QString::number(i), quint64(i) * 100, 0});
        QVERIFY(tracker.update(counters, 0, 3).size() <= 6);
        counters[4].readBytes += 1000000; // p5 is busiest now
        counters[28].readBytes += 10;     // p29 has the most data in total
        const QList<ProcessIo> out = tracker.update(counters, 1000000, 3);
        QCOMPARE(out[0].name, QString("p5"));
        QCOMPARE(*out[0].readPerSecond, 1000000.0);
        QVERIFY(out.size() <= 6);
        bool total = false;
        for (const ProcessIo &p : out)
            total |= p.name == "p30"; // biggest total, nearly idle
        QVERIFY(total);
        // Idle processes are not sent, and the list is not padded.
        ProcessIoTracker idle;
        idle.update({{1, 1, "x", 0, 0}}, 0);
        QVERIFY(idle.update({{1, 1, "x", 0, 0}}, 1000000).isEmpty());
    }

    void usageTracker()
    {
        ProcessUsageTracker tracker;
        auto proc = [](int pid, quint64 start, quint64 cpuMicros, quint64 memory) {
            ProcessCounter c;
            c.pid = pid;
            c.startKey = start;
            c.name = "p" + QString::number(pid);
            c.cpuMicros = cpuMicros;
            c.memoryBytes = memory;
            return c;
        };
        QVERIFY(!tracker.update({proc(1, 1, 0, 10), proc(2, 1, 0, 20)}, 0)[0].cpuPercent);
        // Two seconds: p1 used 3 s of CPU (150 percent, 1.5 cores), p2 none but holds more memory.
        const auto out = tracker.update({proc(1, 1, 3000000, 10), proc(2, 1, 0, 90)}, 2000000);
        QCOMPARE(out[0].pid, qint64(1));
        QCOMPARE(*out[0].cpuPercent, 150.0);
        QCOMPARE(out[1].pid, qint64(2));
        QCOMPARE(out[1].memoryBytes, 90.0);
        // PID 1 restarted: a different start time means no rate, not a huge one.
        const auto reused = tracker.update({proc(1, 99, 5, 10)}, 4000000);
        QVERIFY(!reused[0].cpuPercent);
        // A process whose usage could not be read is skipped.
        ProcessCounter hidden = proc(3, 1, 0, 1);
        hidden.hasUsage = false;
        QVERIFY(tracker.update({hidden}, 5000000).isEmpty());
    }

    void processIoJsonAndConfig()
    {
        Sample s;
        QVERIFY(!toJson(s, 1).contains("process_io"));
        ProcessIo p;
        p.pid = 7;
        p.name = "<b>x</b>";
        p.readBytes = 5;
        p.readPerSecond = 2;
        s.processIo = {p};
        const QJsonObject io = toJson(s, 1).value("process_io").toObject();
        const QJsonObject item = io.value("processes").toArray()[0].toObject();
        QCOMPARE(item.value("name").toString(), QString("<b>x</b>"));
        QVERIFY(item.contains("read_bytes_per_s"));
        QVERIFY(!item.contains("write_bytes_per_s")); // unknown is omitted, not zero
        Config off;
        off.processIo = false;
        applyConfig(s, off);
        QVERIFY(!toJson(s, 1).contains("process_io"));
        QVERIFY(Config().processIo);
        QVERIFY(Config().processUsage);
        ProcessUsage u;
        u.pid = 9;
        u.name = "app";
        u.memoryBytes = 1024;
        s.processUsage = {u};
        const QJsonObject usage = toJson(s, 1).value("process_usage").toObject().value("processes").toArray()[0].toObject();
        QVERIFY(!usage.contains("cpu_percent")); // unknown is omitted, not zero
        QCOMPARE(usage.value("memory_bytes").toDouble(), 1024.0);
        off.processUsage = false;
        applyConfig(s, off);
        QVERIFY(!toJson(s, 1).contains("process_usage"));
        QVERIFY(Config().autostart);
    }

    void autostartDecision()
    {
        using A = service::AutostartAction;
        // wanted, default config, installed, running
        QCOMPARE(service::autostartAction(false, true, false, false), A::Nothing); // the user turned it off
        QCOMPARE(service::autostartAction(true, true, false, false), A::Install);
        QCOMPARE(service::autostartAction(true, true, false, true), A::Install);   // running by hand: still set it up
        QCOMPARE(service::autostartAction(true, true, true, false), A::StartService);
        QCOMPARE(service::autostartAction(true, true, true, true), A::Nothing);
        // A test config never replaces the real autostart entry.
        QCOMPARE(service::autostartAction(true, false, false, false), A::StartProcess);
        QCOMPARE(service::autostartAction(true, false, true, false), A::StartProcess);
        QCOMPARE(service::autostartAction(true, false, true, true), A::Nothing);
    }

    void gpuMerge()
    {
        Gpu os;
        os.id = "0000:03:00.0";
        os.vendor = "intel";
        os.name = "Intel GPU 0x56a0";
        os.freqMhz = 100;
        os.notes = {"partial"};
        Gpu lib = os;
        lib.name = "Intel Arc A770";
        lib.freqMhz = 200;
        lib.utilization = 30;
        os.utilization = 3; // only this user's processes
        lib.memoryUsed = 1;
        lib.notes.clear();
        Gpu other;
        other.id = "x";
        other.vendor = "nvidia";
        QList<Gpu> base{os};
        mergeGpus(base, {lib, other});
        QCOMPARE(base.size(), 2);
        QCOMPARE(base[0].name, QString("Intel Arc A770"));
        QCOMPARE(*base[0].freqMhz, 100.0);
        QCOMPARE(*base[0].utilization, 30.0);
        QVERIFY(base[0].notes.isEmpty());
    }

    void gpuMergeWindowsLevelZero()
    {
        Gpu dxgi;
        dxgi.id = "luid_0x00000000_0x0000C13F";
        dxgi.vendor = "intel";
        dxgi.name = "Intel(R) Arc(TM) A750 Graphics";
        dxgi.memoryShared = false;
        dxgi.memoryTotal = 8491368448.0;
        Gpu lib = dxgi;
        lib.id = "0000:25:00.0";
        lib.name = "Intel(R) Graphics [0x56a1]";
        lib.powerW = 54;

        QList<Gpu> base{dxgi};
        mergeGpus(base, {lib});
        QCOMPARE(base.size(), 1);
        QCOMPARE(base[0].id, lib.id);
        QCOMPARE(base[0].name, dxgi.name);
        QCOMPARE(*base[0].powerW, 54.0);

        // An integrated GPU beside the card does not make the pairing ambiguous.
        Gpu integrated;
        integrated.id = "luid_0x00000000_0x0000D000";
        integrated.vendor = "intel";
        integrated.name = "Intel(R) UHD Graphics";
        integrated.memoryShared = true;
        base = {integrated, dxgi};
        mergeGpus(base, {lib});
        QCOMPARE(base.size(), 2);
        QCOMPARE(base[1].id, lib.id);

        // Two identical cards cannot be told apart, so none is guessed.
        Gpu second = lib;
        second.id = "0000:26:00.0";
        base = {dxgi, dxgi};
        base[1].id = "luid_0x00000000_0x0000D001";
        mergeGpus(base, {lib, second});
        QCOMPARE(base.size(), 4);
    }

    void serviceFiles()
    {
        const QString unit = service::systemdUnit("/opt/a b/agent", "/home/u/100%/c.json");
        QVERIFY(unit.contains("ExecStart=\"/opt/a b/agent\" --config \"/home/u/100%%/c.json\"\n"));
        const QString plist = service::launchdPlist("/A & B/agent", "/c.json");
        QVERIFY(plist.contains("<string>/A &amp; B/agent</string>"));
        QVERIFY(service::windowsRunCommand("a.exe", "c.json").startsWith('"'));
    }

    void agentTalksToServerAndGui()
    {
        QWebSocketServer server("test", QWebSocketServer::NonSecureMode);
        QVERIFY(server.listen(QHostAddress::LocalHost));
        QStringList received;
        QList<QWebSocket *> sockets;
        connect(&server, &QWebSocketServer::newConnection, this, [&] {
            QWebSocket *socket = server.nextPendingConnection();
            socket->setParent(&server);
            sockets.append(socket);
            connect(socket, &QWebSocket::textMessageReceived, this,
                    [&](const QString &m) { received.append(m); });
        });

        QTemporaryDir dir;
        const QString path = dir.filePath("agent.json");
        Config c;
        c.normalize();
        c.serverUrl = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
        c.intervalMs = 500;
        c.reconnectMinMs = 250;
        c.excludedDisks = {"/data"};
        QVERIFY(c.save(path));

        const QString socketName = "chronicle-test-" + c.deviceId.left(8);
        Runner runner(path, std::make_unique<FakeCollector>());
        QString error;
        QVERIFY2(runner.start(&error, socketName), qPrintable(error));

        QTRY_VERIFY(received.size() >= 2);
        QCOMPARE(parse(received[0])["type"].toString(), QString("hello"));
        QCOMPARE(parse(received[0])["device_id"].toString(), c.deviceId);
        QCOMPARE(parse(received[1])["type"].toString(), QString("sample"));
        QCOMPARE(parse(received[1])["disks"].toArray().size(), 1);
        QCOMPARE(runner.status().value("available").toObject().value("disks").toArray().size(), 2);

        // The server drops the link: the agent comes back and says hello again.
        received.clear();
        sockets.first()->close();
        QTRY_VERIFY_WITH_TIMEOUT(!received.isEmpty(), 5000);
        QCOMPARE(parse(received[0])["type"].toString(), QString("hello"));

        // A second agent is refused while this one answers on the local socket.
        // askAgent blocks, so it is exercised from another thread.
        std::unique_ptr<QThread> thread(QThread::create([&] {
            Runner second(path, std::make_unique<FakeCollector>());
            QString why;
            if (second.start(&why, socketName))
                why.clear();
            error = why;
        }));
        thread->start();
        QTRY_VERIFY(thread->isFinished());
        QVERIFY(error.contains("already running"));
    }
};

QTEST_GUILESS_MAIN(TestCore)
#include "test_core.moc"

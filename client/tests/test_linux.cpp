#include "platform/linux/linux_collector.h"

#include <QDir>
#include <QTemporaryDir>
#include <QTest>

#include <unistd.h>

using namespace chronicle;

namespace {

void put(const QTemporaryDir &root, const QString &path, const QByteArray &content)
{
    const QFileInfo info(root.path() + path);
    QDir().mkpath(info.absolutePath());
    QFile file(info.absoluteFilePath());
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(content);
}

LinuxCollector::Capacity capacity() { return {1000, 400}; }

const Gpu *find(const Sample &s, const QString &vendor)
{
    for (const Gpu &g : s.gpus)
        if (g.vendor == vendor)
            return &g;
    return nullptr;
}

} // namespace

class TestLinux : public QObject {
    Q_OBJECT
private slots:
    void system()
    {
        QTemporaryDir root;
        put(root, "/proc/stat", "cpu  1 0 0 9\ncpu0 10 0 10 80 0 0 0 0\n");
        put(root, "/proc/meminfo", "MemTotal: 1000 kB\nMemAvailable: 250 kB\nSwapTotal: 10 kB\nSwapFree: 4 kB\n");
        put(root, "/proc/loadavg", "0.50 0.40 0.30 1/100 1\n");
        put(root, "/proc/uptime", "3600.5 100.0\n");
        put(root, "/proc/42/stat", "");
        put(root, "/proc/net/dev", "head\nhead\n    lo: 5 0 0 0 0 0 0 0 5 0 0 0 0 0 0 0\n"
                                   "  eth0: 100 0 0 0 0 0 0 0 200 0 0 0 0 0 0 0\n");
        put(root, "/proc/mounts",
            "/dev/sda2 /var/lib/bind ext4 rw 0 0\n/dev/sda2 / ext4 rw 0 0\nproc /proc proc rw 0 0\n"
            "/dev/loop0 /snap/x squashfs ro 0 0\ntank/a /tank/a zfs rw 0 0\ntank /tank zfs rw 0 0\n"
            "/dev/sdb1 /my\\040disk vfat rw 0 0\n");
        put(root, "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "2000000\n");
        put(root, "/sys/class/hwmon/hwmon0/name", "coretemp\n");
        put(root, "/sys/class/hwmon/hwmon0/temp1_input", "55000\n");
        put(root, "/sys/class/hwmon/hwmon0/temp1_label", "Package id 0\n");
        put(root, "/sys/class/hwmon/hwmon0/temp2_input", "70000\n");
        put(root, "/sys/class/hwmon/hwmon0/temp2_label", "Core 0\n");

        qint64 now = 0;
        LinuxCollector collector(root.path(), [](const QString &) { return capacity(); }, [&now] { return now; });
        collector.collect();
        now = 2000000;
        put(root, "/proc/stat", "cpu  1 0 0 9\ncpu0 40 0 30 130 0 0 0 0\n");
        put(root, "/proc/net/dev", "h\nh\nveth1a2b: 1 0 0 0 0 0 0 0 1 0 0 0 0 0 0 0\n  eth0: 2100 0 0 0 0 0 0 0 600 0 0 0 0 0 0 0\n");
        const Sample s = collector.collect();

        QCOMPARE(*s.cpuUsage, 50.0);
        QCOMPARE(*s.cpuFreqMhz, 2000.0);
        QCOMPARE(*s.cpuTempC, 55.0);
        QCOMPARE(s.sensors.size(), 2);
        QCOMPARE(*s.memUsed, 750.0 * 1024);
        QCOMPARE(*s.swapUsed, 6.0 * 1024);
        QCOMPARE(s.load, QList<double>({0.5, 0.4, 0.3}));
        QCOMPARE(*s.uptimeSeconds, 3600.5);
        QCOMPARE(*s.processes, 1.0);
        QCOMPARE(s.network.size(), 1);
        QCOMPARE(*s.network[0].rxPerSecond, 1000.0);
        QCOMPARE(*s.network[0].txPerSecond, 200.0);
        QStringList mounts;
        for (const Disk &d : s.disks)
            mounts << d.mount;
        QCOMPARE(mounts, QStringList({"/", "/my disk", "/tank"}));
    }

    void emptyRootDoesNotCrash()
    {
        QTemporaryDir root;
        LinuxCollector collector(root.path());
        const Sample s = collector.collect();
        QVERIFY(!s.cpuUsage && !s.memTotal && s.gpus.isEmpty() && s.disks.isEmpty());
    }

    void amdGpu()
    {
        QTemporaryDir root;
        const QString d = "/sys/class/drm/card0/device";
        put(root, "/sys/class/drm/card0-HDMI-A-1/status", "connected");
        put(root, d + "/vendor", "0x1002\n");
        put(root, d + "/uevent", "DRIVER=amdgpu\nPCI_SLOT_NAME=0000:0a:00.0\n");
        put(root, d + "/gpu_busy_percent", "37\n");
        put(root, d + "/mem_info_vram_used", "1024\n");
        put(root, d + "/mem_info_vram_total", "4096\n");
        put(root, d + "/hwmon/hwmon3/temp1_input", "61000\n");
        put(root, d + "/hwmon/hwmon3/temp1_label", "edge\n");
        put(root, d + "/hwmon/hwmon3/power1_average", "45000000\n");
        put(root, d + "/hwmon/hwmon3/freq1_input", "1800000000\n");
        put(root, d + "/hwmon/hwmon3/fan1_input", "1200\n");
        LinuxCollector collector(root.path());
        const Sample s = collector.collect();
        QCOMPARE(s.gpus.size(), 1);
        const Gpu &g = s.gpus[0];
        QCOMPARE(g.id, QString("0000:0a:00.0"));
        QCOMPARE(*g.utilization, 37.0);
        QCOMPARE(*g.memoryTotal, 4096.0);
        QCOMPARE(g.temperatures[0].name, QString("edge"));
        QCOMPARE(*g.powerW, 45.0);
        QCOMPARE(*g.freqMhz, 1800.0);
        QCOMPARE(*g.fanRpm, 1200.0);
    }

    void intelArcXe()
    {
        QTemporaryDir root;
        const QString d = "/sys/class/drm/card1/device";
        put(root, d + "/vendor", "0x8086\n");
        put(root, d + "/device", "0x56a0\n");
        put(root, d + "/uevent", "DRIVER=xe\nPCI_SLOT_NAME=0000:03:00.0\n");
        put(root, d + "/tile0/gt0/freq0/cur_freq", "2100\n");
        put(root, d + "/hwmon/hwmon1/energy1_input", "1000000\n");
        put(root, d + "/hwmon/hwmon1/energy1_label", "card\n");
        const QByteArray head = "drm-driver: xe\ndrm-pdev: 0000:03:00.0\ndrm-client-id: 7\n";
        put(root, "/proc/10/fdinfo/3", head + "drm-cycles-rcs: 100\ndrm-total-cycles-rcs: 1000\ndrm-resident-vram0: 2 MiB\n");
        put(root, "/proc/10/fdinfo/4", head + "drm-cycles-rcs: 100\ndrm-total-cycles-rcs: 1000\ndrm-resident-vram0: 2 MiB\n");

        qint64 now = 0;
        LinuxCollector collector(root.path(), {}, [&now] { return now; });
        const Sample first = collector.collect();
        QVERIFY(!find(first, "intel")->utilization);
        now = 2000000;
        put(root, d + "/hwmon/hwmon1/energy1_input", "121000000\n");
        put(root, "/proc/10/fdinfo/3", head + "drm-cycles-rcs: 600\ndrm-total-cycles-rcs: 2000\ndrm-resident-vram0: 2 MiB\n");
        const Sample second = collector.collect();
        const Gpu *g = find(second, "intel");
        QCOMPARE(*g->utilization, 50.0);
        QCOMPARE(*g->powerW, 60.0);
        QCOMPARE(*g->freqMhz, 2100.0);
        QCOMPARE(*g->memoryUsed, 2.0 * 1048576); // one client, counted once
        QVERIFY(!g->memoryTotal);
        QVERIFY(!g->notes.isEmpty());
    }

    void intelI915Engines()
    {
        QTemporaryDir root;
        const QString d = "/sys/class/drm/card0/device";
        put(root, d + "/vendor", "0x8086\n");
        put(root, d + "/uevent", "DRIVER=i915\nPCI_SLOT_NAME=0000:00:02.0\n");
        const QByteArray head = "drm-driver: i915\ndrm-pdev: 0000:00:02.0\ndrm-client-id: 1\n";
        put(root, "/proc/5/fdinfo/1", head + "drm-engine-render: 0 ns\n");
        qint64 now = 0;
        LinuxCollector collector(root.path(), {}, [&now] { return now; });
        collector.collect();
        now = 1000000;
        put(root, "/proc/5/fdinfo/1", head + "drm-engine-render: 250000000 ns\n");
        const Sample s = collector.collect();
        QCOMPARE(*s.gpus[0].utilization, 25.0);
    }

    void processIo()
    {
        QTemporaryDir root;
        // stat: pid (name), then the fields from the third on. utime and stime are indexes
        // 11 and 12 after the name, the start time 19, the resident pages 21.
        auto stat = [](const QByteArray &name, int start, int utime = 0, int stime = 0, int pages = 0) {
            QList<QByteArray> f(24, "0");
            f[0] = "S";
            f[11] = QByteArray::number(utime);
            f[12] = QByteArray::number(stime);
            f[19] = QByteArray::number(start);
            f[21] = QByteArray::number(pages);
            return "1 (" + name + ") " + f.join(' ') + "\n";
        };
        auto io = [](quint64 r, quint64 w) {
            return "rchar: 999\nwchar: 999\nsyscr: 1\nsyscw: 1\nread_bytes: " + QByteArray::number(r)
                   + "\nwrite_bytes: " + QByteArray::number(w) + "\ncancelled_write_bytes: 0\n";
        };
        put(root, "/proc/10/stat", stat("plain", 100));
        put(root, "/proc/10/io", io(1000, 0));
        put(root, "/proc/11/stat", stat("a) (b c", 100)); // spaces and parentheses in the name
        put(root, "/proc/11/io", io(0, 4000));
        put(root, "/proc/12/stat", stat("rootowned", 100)); // no io file: not readable by this user
        put(root, "/proc/self/stat", ""); // not numeric, ignored
        qint64 now = 0;
        LinuxCollector collector(root.path(), {}, [&now] { return now; });

        collector.collect();
        const Sample off = collector.collect();
        QVERIFY(off.processIo.isEmpty() && off.processUsage.isEmpty()); // off by default: no scan

        collector.setProcessScan(true, false);
        now = 1000000;
        const Sample first = collector.collect();
        QCOMPARE(first.processIo.size(), 2);
        QVERIFY(!first.processIo[0].readPerSecond); // first sight has no rate
        QVERIFY(!first.processIoNotes.isEmpty());

        now = 3000000; // two seconds later
        put(root, "/proc/10/io", io(5000, 0));
        put(root, "/proc/11/io", io(0, 10000));
        const Sample second = collector.collect();
        QCOMPARE(second.processIo.size(), 2);
        QCOMPARE(second.processIo[0].name, QString("a) (b c")); // 3000 B/s written beats 2000 B/s read
        QCOMPARE(*second.processIo[0].writePerSecond, 3000.0);
        QCOMPARE(second.processIo[0].writeBytes, 10000.0);
        QCOMPARE(second.processIo[1].name, QString("plain"));
        QCOMPARE(*second.processIo[1].readPerSecond, 2000.0);
        QCOMPARE(second.processIo[1].pid, qint64(10));

        // The same PID with another start time is a new process, so no false rate.
        now = 5000000;
        put(root, "/proc/10/stat", stat("plain", 777));
        put(root, "/proc/10/io", io(900000, 0));
        const Sample reused = collector.collect();
        for (const ProcessIo &p : reused.processIo)
            if (p.pid == 10)
                QVERIFY(!p.readPerSecond);
        QVERIFY(reused.processUsage.isEmpty()); // usage was not asked for
    }

    void processUsage()
    {
        QTemporaryDir root;
        auto stat = [](const QByteArray &name, int utime, int stime, int pages) {
            QList<QByteArray> f(24, "0");
            f[0] = "S";
            f[11] = QByteArray::number(utime);
            f[12] = QByteArray::number(stime);
            f[19] = "500";
            f[21] = QByteArray::number(pages);
            return "1 (" + name + ") " + f.join(' ') + "\n";
        };
        // No io file anywhere: CPU and memory must still be reported, as for other users' processes.
        put(root, "/proc/20/stat", stat("busy", 0, 0, 100));
        put(root, "/proc/21/stat", stat("big (x)", 0, 0, 5000));
        qint64 now = 0;
        LinuxCollector collector(root.path(), {}, [&now] { return now; });
        collector.setProcessScan(false, true);
        now = 1000000;
        collector.collect();
        now = 3000000; // two seconds: 100 ticks of busy = one second of CPU = 50 percent
        put(root, "/proc/20/stat", stat("busy", 60, 40, 100));
        const Sample s = collector.collect();
        QVERIFY(s.processIo.isEmpty());
        QCOMPARE(s.processUsage.size(), 2);
        QCOMPARE(s.processUsage[0].name, QString("busy"));
        QCOMPARE(*s.processUsage[0].cpuPercent, 50.0);
        const double page = double(sysconf(_SC_PAGESIZE));
        QCOMPARE(s.processUsage[0].memoryBytes, 100 * page);
        QCOMPARE(s.processUsage[1].name, QString("big (x)"));
        QCOMPARE(s.processUsage[1].memoryBytes, 5000 * page);
        QVERIFY(s.processUsageNotes.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestLinux)
#include "test_linux.moc"

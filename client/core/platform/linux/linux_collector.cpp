#include "linux_collector.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QStorageInfo>

#include <algorithm>
#include <cctype>

#ifdef Q_OS_UNIX
#include <unistd.h>
#endif

namespace chronicle {
namespace {

QList<QByteArray> fields(const QByteArray &line)
{
    return line.simplified().split(' ');
}

// "Key:   value" lines, as in /proc/meminfo, uevent and fdinfo.
QHash<QString, QString> keyValues(const QByteArray &text, char separator)
{
    QHash<QString, QString> out;
    for (const QByteArray &line : text.split('\n')) {
        const qsizetype at = line.indexOf(separator);
        if (at > 0)
            out.insert(QString::fromUtf8(line.left(at)).trimmed(), QString::fromUtf8(line.mid(at + 1)).trimmed());
    }
    return out;
}

// Sorted by the number inside each name, so temp2 comes before temp10.
QStringList entries(const QString &dir, const QString &pattern)
{
    QStringList names = QDir(dir).entryList({pattern}, QDir::AllEntries | QDir::NoDotAndDotDot);
    static const QRegularExpression digits("\\d+");
    std::sort(names.begin(), names.end(), [](const QString &a, const QString &b) {
        return digits.match(a).captured().toInt() < digits.match(b).captured().toInt();
    });
    return names;
}

QString unescapeMount(QByteArray path)
{
    path.replace("\\040", " ").replace("\\011", "\t").replace("\\134", "\\");
    return QString::fromUtf8(path);
}

std::optional<LinuxCollector::Capacity> storageCapacity(const QString &mount)
{
    const QStorageInfo info(mount);
    if (!info.isValid() || !info.isReady() || info.bytesTotal() <= 0)
        return std::nullopt;
    return LinuxCollector::Capacity{double(info.bytesTotal()), double(info.bytesTotal() - info.bytesFree())};
}

const QSet<QString> gpuChips{"amdgpu", "i915", "xe", "nouveau", "nvidia"};

} // namespace

LinuxCollector::LinuxCollector(QString root, CapacityReader capacity, Clock clock)
    : m_root(std::move(root)), m_capacity(std::move(capacity)), m_clock(std::move(clock))
{
    if (!m_capacity)
        m_capacity = storageCapacity;
    if (!m_clock) {
        QElapsedTimer timer;
        timer.start();
        m_clock = [timer] { return timer.nsecsElapsed() / 1000; };
    }
}

QByteArray LinuxCollector::read(const QString &path) const
{
    QFile file(m_root + path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

Value LinuxCollector::number(const QString &path, double scale) const
{
    bool ok = false;
    const double v = read(path).trimmed().toDouble(&ok);
    return ok ? Value(v * scale) : Value();
}

Sample LinuxCollector::collect()
{
    Sample s;
    readCpu(s);
    readMemory(s);
    readDisks(s);
    readNetwork(s);
    readSensors(s);
    readSystem(s);
    readGpus(s);
    readProcesses(s);
    return s;
}

QJsonObject LinuxCollector::hardware()
{
    QJsonObject o;
    int cores = 0;
    for (const QByteArray &line : read("/proc/stat").split('\n'))
        cores += line.startsWith("cpu") && line.size() > 3 && isdigit(uchar(line[3]));
    if (cores)
        o.insert("cpu_cores", cores);
    const auto info = keyValues(read("/proc/cpuinfo"), ':');
    const QString model = info.value("model name", info.value("Model"));
    if (!model.isEmpty())
        o.insert("cpu_model", model);
    const auto memory = keyValues(read("/proc/meminfo"), ':');
    if (memory.contains("MemTotal"))
        o.insert("ram_bytes", memory.value("MemTotal").section(' ', 0, 0).toDouble() * 1024);
    return o;
}

// The name sits between the first "(" and the last ")" and may contain both. After it
// come the fields from the third on: utime and stime are the 14th and 15th (indexes 11
// and 12), the start time the 22nd (19) and the resident set size, in pages, the 24th (21).
struct ProcStat {
    QString name;
    quint64 startTicks = 0, cpuTicks = 0, residentPages = 0;
};

static bool parseProcStat(const QByteArray &stat, ProcStat &out)
{
    const qsizetype open = stat.indexOf('('), close = stat.lastIndexOf(')');
    if (open < 0 || close < open)
        return false;
    out.name = QString::fromUtf8(stat.mid(open + 1, close - open - 1));
    const auto rest = stat.mid(close + 1).simplified().split(' ');
    if (rest.size() < 22)
        return false;
    bool ok = true, one = false;
    out.startTicks = rest[19].toULongLong(&one);
    ok &= one;
    out.cpuTicks = rest[11].toULongLong(&one) + rest[12].toULongLong(&one);
    out.residentPages = rest[21].toULongLong(&one);
    return ok;
}

static bool parseProcIo(const QByteArray &io, quint64 &readBytes, quint64 &writeBytes)
{
    bool haveRead = false, haveWrite = false;
    for (const QByteArray &line : io.split('\n')) {
        if (line.startsWith("read_bytes:"))
            readBytes = line.mid(11).trimmed().toULongLong(&haveRead);
        else if (line.startsWith("write_bytes:"))
            writeBytes = line.mid(12).trimmed().toULongLong(&haveWrite);
    }
    return haveRead && haveWrite;
}

quint64 LinuxCollector::pageSize()
{
#ifdef Q_OS_UNIX
    return quint64(sysconf(_SC_PAGESIZE));
#else
    return 4096; // this file also builds on Windows, for the tests
#endif
}

void LinuxCollector::readProcesses(Sample &s)
{
    if (!m_processIo && !m_processUsage)
        return;
    // USER_HZ is 100 on every Linux platform in practice.
    constexpr quint64 microsPerTick = 10000;
    const quint64 page = pageSize();
    QList<ProcessCounter> counters;
    int deniedIo = 0;
    const QStringList entries = QDir(m_root + "/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &entry : entries) {
        bool numeric = false;
        const qint64 pid = entry.toLongLong(&numeric);
        if (!numeric)
            continue;
        ProcStat stat;
        if (!parseProcStat(read("/proc/" + entry + "/stat"), stat))
            continue; // gone since the listing
        ProcessCounter c;
        c.pid = pid;
        c.name = stat.name;
        c.startKey = stat.startTicks;
        c.cpuMicros = stat.cpuTicks * microsPerTick;
        c.memoryBytes = stat.residentPages * page;
        // Readable only for this user's processes, unless the agent runs as root.
        c.hasIo = m_processIo && parseProcIo(read("/proc/" + entry + "/io"), c.readBytes, c.writeBytes);
        if (m_processIo && !c.hasIo)
            ++deniedIo;
        counters.append(c);
    }
    const qint64 now = m_clock();
    if (m_processIo) {
        s.processIo = m_ioTracker.update(counters, now);
        if (deniedIo > 0 && deniedIo == counters.size())
            s.processIoNotes << "no process allows its I/O counters to be read";
        else if (deniedIo > 0)
            s.processIoNotes << "only this user's processes are visible; others need root";
    }
    if (m_processUsage)
        s.processUsage = m_usageTracker.update(counters, now);
}

void LinuxCollector::readCpu(Sample &s)
{
    QList<CpuTicks> cores;
    for (const QByteArray &line : read("/proc/stat").split('\n')) {
        if (!line.startsWith("cpu") || line.size() < 4 || !isdigit(uchar(line[3])))
            continue;
        const auto f = fields(line);
        CpuTicks t;
        // user nice system idle iowait irq softirq steal; guest time is already in user.
        for (int i = 1; i < f.size() && i <= 8; ++i) {
            const quint64 v = f[i].toULongLong();
            t.total += v;
            if (i != 4 && i != 5)
                t.busy += v;
        }
        cores.append(t);
    }
    m_cpu.update(cores, s);

    double sum = 0;
    int n = 0;
    for (const QString &cpu : entries(m_root + "/sys/devices/system/cpu", "cpu*")) {
        if (const Value khz = number("/sys/devices/system/cpu/" + cpu + "/cpufreq/scaling_cur_freq")) {
            sum += *khz / 1000.0;
            ++n;
        }
    }
    if (!n) {
        for (const QByteArray &line : read("/proc/cpuinfo").split('\n')) {
            if (line.startsWith("cpu MHz")) {
                sum += line.mid(line.indexOf(':') + 1).trimmed().toDouble();
                ++n;
            }
        }
    }
    if (n)
        s.cpuFreqMhz = sum / n;
    else
        s.unavailable.append(Unavailable{"cpu.freq_mhz", "not reported by this kernel"});

    const auto load = fields(read("/proc/loadavg"));
    if (load.size() >= 3)
        s.load = {load[0].toDouble(), load[1].toDouble(), load[2].toDouble()};
}

void LinuxCollector::readMemory(Sample &s)
{
    const auto info = keyValues(read("/proc/meminfo"), ':');
    auto bytes = [&](const char *key) -> Value {
        const QString v = info.value(QLatin1String(key));
        return v.isEmpty() ? Value() : Value(v.section(' ', 0, 0).toDouble() * 1024);
    };
    s.memTotal = bytes("MemTotal");
    s.memAvailable = bytes("MemAvailable");
    if (s.memTotal && s.memAvailable)
        s.memUsed = *s.memTotal - *s.memAvailable;
    s.swapTotal = bytes("SwapTotal");
    const Value swapFree = bytes("SwapFree");
    if (s.swapTotal && swapFree)
        s.swapUsed = *s.swapTotal - *swapFree;
}

void LinuxCollector::readDisks(Sample &s)
{
    // Bind mounts, btrfs subvolumes and ZFS datasets share space: count each once,
    // at its shortest mount point.
    QMap<QString, QString> mounts;
    for (const QByteArray &line : read("/proc/mounts").split('\n')) {
        const auto f = fields(line);
        if (f.size() < 3)
            continue;
        QString device = unescapeMount(f[0]);
        const QString mount = unescapeMount(f[1]);
        if (f[2] == "zfs")
            device = device.section('/', 0, 0);
        else if (!device.startsWith("/dev/") || device.startsWith("/dev/loop") || f[2] == "squashfs")
            continue;
        const auto known = mounts.constFind(device);
        if (known == mounts.constEnd() || mount.size() < known->size())
            mounts.insert(device, mount);
    }
    for (auto it = mounts.constBegin(); it != mounts.constEnd(); ++it) {
        if (const auto c = m_capacity(it.value()))
            s.disks.append(Disk{it.key().section('/', -1), it.value(), c->total, c->used});
    }
    std::sort(s.disks.begin(), s.disks.end(), [](const Disk &a, const Disk &b) { return a.mount < b.mount; });
}

void LinuxCollector::readNetwork(Sample &s)
{
    QList<NetCounter> counters;
    for (const QByteArray &line : read("/proc/net/dev").split('\n')) {
        const qsizetype colon = line.indexOf(':');
        if (colon < 0)
            continue;
        const QString name = QString::fromUtf8(line.left(colon)).trimmed();
        const auto f = fields(line.mid(colon + 1));
        // Container veth pairs and Docker's generated bridges come and go with random names.
        static const QRegularExpression generated("^(veth.*|br-[0-9a-f]{12})$");
        if (name == "lo" || generated.match(name).hasMatch() || f.size() < 16)
            continue;
        counters.append(NetCounter{name, f[0].toULongLong(), f[8].toULongLong()});
    }
    s.network = m_net.update(counters, m_clock() / 1000);
}

void LinuxCollector::readSensors(Sample &s)
{
    Value cpuTemp;
    int cpuRank = 0;
    QHash<QString, int> seen;
    for (const QString &hwmon : entries(m_root + "/sys/class/hwmon", "hwmon*")) {
        const QString dir = "/sys/class/hwmon/" + hwmon + '/';
        const QString chip = QString::fromUtf8(read(dir + "name")).trimmed();
        if (gpuChips.contains(chip))
            continue; // reported with the GPU
        for (const QString &input : entries(m_root + dir, "temp*_input")) {
            const Value celsius = number(dir + input, 0.001);
            if (!celsius)
                continue;
            const QString base = input.chopped(6);
            const QString label = QString::fromUtf8(read(dir + base + "_label")).trimmed();
            QString name = chip + ' ' + (label.isEmpty() ? base : label);
            if (const int n = seen[name]++)
                name += QStringLiteral(" #%1").arg(n + 1);
            s.sensors.append(Temperature{name, *celsius});

            // Higher rank wins; the first sensor of a rank is kept.
            int rank = 0;
            if (chip == "coretemp")
                rank = label.startsWith("Package") ? 4 : 2;
            else if (chip == "k10temp" || chip == "zenpower")
                rank = label == "Tdie" ? 4 : label == "Tctl" ? 3 : 2;
            else if (chip.startsWith("cpu"))
                rank = 2;
            if (rank > cpuRank) {
                cpuRank = rank;
                cpuTemp = celsius;
            }
        }
    }
    if (!cpuTemp) {
        for (const QString &zone : entries(m_root + "/sys/class/thermal", "thermal_zone*")) {
            const QString type = QString::fromUtf8(read("/sys/class/thermal/" + zone + "/type")).toLower();
            if (type.contains("cpu") || type.contains("x86_pkg_temp") || type.contains("soc")) {
                cpuTemp = number("/sys/class/thermal/" + zone + "/temp", 0.001);
                break;
            }
        }
    }
    s.cpuTempC = cpuTemp;
    if (!cpuTemp)
        s.unavailable.append(Unavailable{"cpu.temp_c", "no readable CPU sensor"});
}

void LinuxCollector::readSystem(Sample &s)
{
    const auto uptime = fields(read("/proc/uptime"));
    if (!uptime.isEmpty() && !uptime.first().isEmpty())
        s.uptimeSeconds = uptime.first().toDouble();
    int processes = 0;
    for (const QString &name : QDir(m_root + "/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool ok = false;
        name.toUInt(&ok);
        processes += ok;
    }
    if (processes)
        s.processes = processes;
}

// Sensors that amdgpu, i915 and xe expose through hwmon in the same format.
void LinuxCollector::readHwmonGpu(const QString &device, Gpu &g)
{
    for (const QString &hwmon : entries(m_root + device + "/hwmon", "hwmon*")) {
        const QString dir = device + "/hwmon/" + hwmon + '/';
        for (const QString &input : entries(m_root + dir, "temp*_input")) {
            if (const Value celsius = number(dir + input, 0.001)) {
                const QString label = QString::fromUtf8(read(dir + input.chopped(6) + "_label")).trimmed();
                g.temperatures.append(Temperature{label.isEmpty() ? input.chopped(6) : label, *celsius});
            }
        }
        g.powerW = number(dir + "power1_average", 1e-6);
        if (!g.powerW)
            g.powerW = number(dir + "power1_input", 1e-6);
        if (!g.powerW) {
            // Intel reports energy only: power is its rate of change. Prefer the
            // whole-card channel over the package channel.
            QStringList inputs = entries(m_root + dir, "energy*_input");
            for (const QString &input : std::as_const(inputs)) {
                if (read(dir + input.chopped(6) + "_label").trimmed() == "card") {
                    inputs = {input};
                    break;
                }
            }
            if (!inputs.isEmpty()) {
                if (const Value uj = number(dir + inputs.first())) {
                    if (const Value rate = m_energy.update(g.id, quint64(*uj), m_clock()))
                        g.powerW = *rate * 1e-6;
                }
            }
        }
        if (const Value hz = number(dir + "freq1_input", 1e-6))
            g.freqMhz = hz;
        g.fanRpm = number(dir + "fan1_input");
        const Value pwm = number(dir + "pwm1"), max = number(dir + "pwm1_max");
        if (pwm)
            g.fanPercent = 100.0 * *pwm / max.value_or(255);
    }
}

void LinuxCollector::readGpus(Sample &s)
{
    static const QRegularExpression card("^card\\d+$");
    bool intel = false;
    for (const QString &name : entries(m_root + "/sys/class/drm", "card*")) {
        if (!card.match(name).hasMatch())
            continue; // connectors such as card0-HDMI-A-1
        const QString dir = "/sys/class/drm/" + name;
        const QString device = dir + "/device";
        const auto uevent = keyValues(read(device + "/uevent"), '=');
        const QString vendorId = QString::fromUtf8(read(device + "/vendor")).trimmed();

        Gpu g;
        g.id = uevent.value("PCI_SLOT_NAME", name);
        g.driver = uevent.value("DRIVER");
        g.vendor = vendorId == "0x8086" ? "intel" : vendorId == "0x1002" ? "amd"
                 : vendorId == "0x10de" ? "nvidia" : "other";
        // Firmware framebuffers are not GPUs.
        if (vendorId.isEmpty() && (g.driver.isEmpty() || g.driver.startsWith("simple")))
            continue;
        g.name = QString::fromUtf8(read(device + "/product_name")).trimmed();
        if (g.name.isEmpty()) {
            const QString model = QString::fromUtf8(read(device + "/device")).trimmed();
            const QString brand = g.vendor == "intel" ? "Intel" : g.vendor == "amd" ? "AMD"
                                : g.vendor == "nvidia" ? "NVIDIA" : "GPU";
            g.name = QStringLiteral("%1 GPU %2").arg(brand, model).trimmed();
        }

        if (g.vendor == "amd") {
            g.utilization = number(device + "/gpu_busy_percent");
            g.memoryUsed = number(device + "/mem_info_vram_used");
            g.memoryTotal = number(device + "/mem_info_vram_total");
            readHwmonGpu(device, g);
        } else if (g.vendor == "intel") {
            intel = true;
            readHwmonGpu(device, g);
            const QStringList frequencies{dir + "/gt_act_freq_mhz", dir + "/gt_cur_freq_mhz",
                                          device + "/tile0/gt0/freq0/act_freq",
                                          device + "/tile0/gt0/freq0/cur_freq"};
            for (const QString &path : frequencies) {
                if (g.freqMhz)
                    break;
                g.freqMhz = number(path);
            }
        } else if (g.vendor == "nvidia") {
            g.notes.append("metrics need NVIDIA's proprietary driver (NVML)");
        } else {
            readHwmonGpu(device, g);
        }
        s.gpus.append(g);
    }
    if (intel)
        readIntelClients(s.gpus);
}

// Intel has no system-wide busy counter in sysfs. DRM fdinfo gives per-client
// engine usage, limited to processes this user may inspect.
void LinuxCollector::readIntelClients(QList<Gpu> &gpus)
{
    struct Card {
        QMap<QString, double> engines; // percent
        double memory = 0;
        bool sawClient = false, sawMemory = false, sawRate = false;
    };
    QHash<QString, Card> cards;
    QSet<QString> clients;
    QSet<QString> cycleKeys;
    const qint64 now = m_clock();

    for (const QString &pid : QDir(m_root + "/proc").entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        bool numeric = false;
        pid.toUInt(&numeric);
        if (!numeric)
            continue;
        const QString dir = "/proc/" + pid + "/fdinfo/";
        for (const QString &fd : QDir(m_root + dir).entryList(QDir::Files | QDir::System)) {
            const QByteArray text = read(dir + fd);
            if (!text.contains("drm-driver"))
                continue;
            const auto info = keyValues(text, ':');
            const QString driver = info.value("drm-driver");
            if (driver != "i915" && driver != "xe")
                continue;
            const QString pdev = info.value("drm-pdev");
            const QString client = pdev + '/' + info.value("drm-client-id");
            if (clients.contains(client))
                continue; // the same client through another file descriptor
            clients.insert(client);
            Card &c = cards[pdev];
            c.sawClient = true;

            for (auto it = info.constBegin(); it != info.constEnd(); ++it) {
                const QString &key = it.key();
                const double value = it.value().section(' ', 0, 0).toDouble();
                if (key.startsWith("drm-engine-") && !key.startsWith("drm-engine-capacity-")) {
                    const QString engine = key.mid(11);
                    const int capacity = qMax(1, info.value("drm-engine-capacity-" + engine).toInt());
                    if (const Value rate = m_engineTime.update(client + engine, quint64(value), now)) {
                        c.engines[engine] += *rate / 1e7 / capacity; // ns per s to percent
                        c.sawRate = true;
                    }
                } else if (key.startsWith("drm-cycles-")) {
                    const QString engine = key.mid(11);
                    const quint64 busy = quint64(value);
                    const quint64 total = info.value("drm-total-cycles-" + engine).toULongLong();
                    const int capacity = qMax(1, info.value("drm-engine-capacity-" + engine).toInt());
                    const auto before = m_cycles.constFind(client + engine);
                    if (before != m_cycles.constEnd() && busy >= before->first && total > before->second) {
                        c.engines[engine] += 100.0 * (busy - before->first) / (total - before->second) / capacity;
                        c.sawRate = true;
                    }
                    m_cycles.insert(client + engine, {busy, total});
                    cycleKeys.insert(client + engine);
                } else if (key.startsWith("drm-resident-vram") || key.startsWith("drm-resident-local")) {
                    const QString unit = it.value().section(' ', 1, 1);
                    c.memory += value * (unit == "KiB" ? 1024.0 : unit == "MiB" ? 1048576.0 : 1.0);
                    c.sawMemory = true;
                }
            }
        }
    }

    // Processes come and go for as long as the agent runs.
    m_engineTime.prune(now);
    m_cycles.removeIf([&](const auto &it) { return !cycleKeys.contains(it.key()); });

    for (Gpu &g : gpus) {
        if (g.vendor != "intel")
            continue;
        const Card c = cards.value(g.id);
        if (c.sawRate) {
            double busiest = 0;
            for (auto it = c.engines.constBegin(); it != c.engines.constEnd(); ++it) {
                const double percent = qMin(100.0, it.value());
                g.engines.append(Engine{it.key(), percent});
                busiest = qMax(busiest, percent);
            }
            g.utilization = busiest;
        }
        if (c.sawMemory)
            g.memoryUsed = c.memory;
        g.notes.append(c.sawClient ? "usage and memory cover only processes this user can inspect"
                                   : "no GPU client visible to this user, so usage is unknown");
    }
}

} // namespace chronicle

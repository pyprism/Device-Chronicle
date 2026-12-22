#include "macos_collector.h"

#include <QSet>
#include <QStorageInfo>

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

#include <ifaddrs.h>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/time.h>

#include <vector>

namespace chronicle {
namespace {

template <typename T>
bool sysctlValue(const char *name, T &out)
{
    size_t size = sizeof out;
    return sysctlbyname(name, &out, &size, nullptr, 0) == 0;
}

// Each mach_host_self() call takes another port reference, so take one.
host_t host()
{
    static const host_t port = mach_host_self();
    return port;
}

QList<CpuTicks> cpuTicks()
{
    natural_t cpus = 0;
    processor_info_array_t info = nullptr;
    mach_msg_type_number_t count = 0;
    QList<CpuTicks> out;
    if (host_processor_info(host(), PROCESSOR_CPU_LOAD_INFO, &cpus, &info, &count) != KERN_SUCCESS)
        return out;
    const auto *load = reinterpret_cast<processor_cpu_load_info_t>(info);
    for (natural_t i = 0; i < cpus; ++i) {
        CpuTicks t;
        for (int state = 0; state < CPU_STATE_MAX; ++state)
            t.total += load[i].cpu_ticks[state];
        t.busy = t.total - load[i].cpu_ticks[CPU_STATE_IDLE];
        out.append(t);
    }
    vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(info), count * sizeof(integer_t));
    return out;
}

// NET_RT_IFLIST2 has 64-bit counters; getifaddrs' are 32-bit and wrap quickly.
QList<NetCounter> netCounters()
{
    int mib[] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST2, 0};
    size_t size = 0;
    QList<NetCounter> out;
    if (sysctl(mib, 6, nullptr, &size, nullptr, 0) != 0)
        return out;
    std::vector<char> buffer(size);
    if (sysctl(mib, 6, buffer.data(), &size, nullptr, 0) != 0)
        return out;
    for (size_t offset = 0; offset + sizeof(if_msghdr) <= size;) {
        const auto *header = reinterpret_cast<const if_msghdr *>(buffer.data() + offset);
        if (header->ifm_msglen == 0)
            break;
        if (header->ifm_type == RTM_IFINFO2) {
            const auto *info = reinterpret_cast<const if_msghdr2 *>(header);
            char name[IF_NAMESIZE] = {};
            if (!(info->ifm_flags & IFF_LOOPBACK) && (info->ifm_flags & IFF_UP)
                && if_indextoname(info->ifm_index, name)
                && (info->ifm_data.ifi_ibytes || info->ifm_data.ifi_obytes))
                out.append({QString::fromUtf8(name), info->ifm_data.ifi_ibytes, info->ifm_data.ifi_obytes});
        }
        offset += header->ifm_msglen;
    }
    return out;
}

double number(CFDictionaryRef dict, CFStringRef key, bool &ok)
{
    ok = false;
    double out = 0;
    const void *value = dict ? CFDictionaryGetValue(dict, key) : nullptr;
    if (value && CFGetTypeID(value) == CFNumberGetTypeID())
        ok = CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberDoubleType, &out);
    return out;
}

QString text(CFTypeRef value)
{
    if (!value)
        return {};
    if (CFGetTypeID(value) == CFStringGetTypeID())
        return QString::fromCFString(static_cast<CFStringRef>(value));
    if (CFGetTypeID(value) == CFDataGetTypeID()) {
        const auto data = static_cast<CFDataRef>(value);
        // The data may or may not end in a NUL byte.
        const auto *bytes = reinterpret_cast<const char *>(CFDataGetBytePtr(data));
        return QString::fromUtf8(bytes, qsizetype(qstrnlen(bytes, size_t(CFDataGetLength(data))))).trimmed();
    }
    return {};
}

// GPU statistics the driver publishes in the I/O registry; no privileges needed.
QList<Gpu> gpus()
{
    QList<Gpu> out;
    io_iterator_t iterator = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOAccelerator"), &iterator)
        != KERN_SUCCESS)
        return out;
    quint64 ram = 0;
    sysctlValue("hw.memsize", ram);
    while (io_object_t service = IOIteratorNext(iterator)) {
        CFMutableDictionaryRef properties = nullptr;
        if (IORegistryEntryCreateCFProperties(service, &properties, kCFAllocatorDefault, 0) == KERN_SUCCESS) {
            Gpu g;
            g.id = QStringLiteral("gpu%1").arg(out.size());
            g.name = text(CFDictionaryGetValue(properties, CFSTR("model")));
            const bool apple = g.name.startsWith("Apple");
            g.vendor = apple ? "apple" : g.name.contains("AMD") ? "amd"
                     : g.name.contains("Intel") ? "intel" : "other";
            g.driver = text(CFDictionaryGetValue(properties, CFSTR("IOClass")));
            if (g.name.isEmpty())
                g.name = g.driver;
            const auto stats = static_cast<CFDictionaryRef>(
                CFDictionaryGetValue(properties, CFSTR("PerformanceStatistics")));
            bool ok = false;
            double v = number(stats, CFSTR("Device Utilization %"), ok);
            if (ok)
                g.utilization = v;
            v = number(stats, CFSTR("Renderer Utilization %"), ok);
            if (ok)
                g.engines.append(Engine{"renderer", v});
            v = number(stats, CFSTR("Tiler Utilization %"), ok);
            if (ok)
                g.engines.append(Engine{"tiler", v});
            v = number(stats, CFSTR("In use system memory"), ok);
            if (ok && apple) {
                g.memoryUsed = v;
                g.memoryTotal = double(ram);
                g.memoryShared = true;
            }
            v = number(stats, CFSTR("Temperature(C)"), ok); // published by some AMD drivers
            if (ok && v > 0)
                g.temperatures.append(Temperature{"gpu", v});
            if (g.temperatures.isEmpty())
                g.notes.append("macOS does not publish GPU temperature, power or clock to normal users");
            out.append(g);
            CFRelease(properties);
        }
        IOObjectRelease(service);
    }
    IOObjectRelease(iterator);
    return out;
}

} // namespace

MacCollector::MacCollector()
{
    m_timer.start();
}

Sample MacCollector::collect()
{
    Sample s;
    m_cpu.update(cpuTicks(), s);
    s.unavailable.append(Unavailable{"cpu.freq_mhz", "not published by macOS"});
    s.unavailable.append(Unavailable{"cpu.temp_c", "needs private APIs or root on macOS"});
    double load[3];
    if (getloadavg(load, 3) == 3)
        s.load = {load[0], load[1], load[2]};

    quint64 ram = 0;
    vm_statistics64_data_t vm{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    vm_size_t page = 0;
    if (sysctlValue("hw.memsize", ram) && host_page_size(host(), &page) == KERN_SUCCESS
        && host_statistics64(host(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count)
               == KERN_SUCCESS) {
        // The same split Activity Monitor uses: app, wired and compressed memory.
        const quint64 app = vm.internal_page_count > vm.purgeable_count
                                ? vm.internal_page_count - vm.purgeable_count : 0;
        const double used = double(app + vm.wire_count + vm.compressor_page_count) * page;
        s.memTotal = double(ram);
        s.memUsed = used;
        s.memAvailable = qMax(0.0, double(ram) - used);
    }
    xsw_usage swap{};
    if (sysctlValue("vm.swapusage", swap)) {
        s.swapTotal = double(swap.xsu_total);
        s.swapUsed = double(swap.xsu_used);
    }

    for (const QStorageInfo &volume : QStorageInfo::mountedVolumes()) {
        const QString mount = volume.rootPath();
        // APFS system volumes share the container already reported for "/".
        if (!volume.isValid() || !volume.isReady() || volume.bytesTotal() <= 0
            || (volume.isReadOnly() && mount != "/")) // "/" is a sealed snapshot
            continue;
        if (mount != "/" && !mount.startsWith("/Volumes/"))
            continue;
        s.disks.append(Disk{QString::fromUtf8(volume.device()).section('/', -1), mount, double(volume.bytesTotal()),
                        double(volume.bytesTotal() - volume.bytesAvailable())});
    }

    s.network = m_net.update(netCounters(), m_timer.elapsed());

    timeval boot{};
    timeval now{};
    if (sysctlValue("kern.boottime", boot) && gettimeofday(&now, nullptr) == 0)
        s.uptimeSeconds = double(now.tv_sec - boot.tv_sec);
    int mib[] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL};
    size_t size = 0;
    if (sysctl(mib, 3, nullptr, &size, nullptr, 0) == 0)
        s.processes = double(size / sizeof(kinfo_proc));

    s.gpus = gpus();
    readProcesses(s);
    return s;
}

void MacCollector::readProcesses(Sample &s)
{
    if (!m_processIo && !m_processUsage)
        return;
    const int bytes = proc_listpids(PROC_ALL_PIDS, 0, nullptr, 0);
    if (bytes <= 0)
        return;
    std::vector<pid_t> pids(size_t(bytes) / sizeof(pid_t) + 32);
    const int filled = proc_listpids(PROC_ALL_PIDS, 0, pids.data(), int(pids.size() * sizeof(pid_t)));
    // CPU times are in Mach time units, which are not nanoseconds on Apple silicon.
    mach_timebase_info_data_t base{};
    mach_timebase_info(&base);
    QList<ProcessCounter> counters;
    int denied = 0;
    for (int i = 0; i < filled / int(sizeof(pid_t)); ++i) {
        const pid_t pid = pids[size_t(i)];
        if (pid <= 0)
            continue;
        rusage_info_v4 usage{};
        // Fails for other users' processes unless the agent runs as root.
        if (proc_pid_rusage(pid, RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t *>(&usage)) != 0) {
            ++denied;
            continue;
        }
        char name[256] = {};
        proc_name(pid, name, sizeof name); // the program name, not its arguments
        ProcessCounter c;
        c.pid = pid;
        c.startKey = usage.ri_proc_start_abstime;
        c.name = QString::fromUtf8(name);
        c.readBytes = usage.ri_diskio_bytesread;
        c.writeBytes = usage.ri_diskio_byteswritten;
        const quint64 cpuUnits = usage.ri_user_time + usage.ri_system_time;
        c.cpuMicros = base.denom ? cpuUnits * base.numer / base.denom / 1000 : cpuUnits / 1000;
        c.memoryBytes = usage.ri_phys_footprint; // what Activity Monitor shows as Memory
        counters.append(c);
    }
    const qint64 now = m_timer.nsecsElapsed() / 1000;
    const QString note = "only this user's processes are visible; others need root";
    if (m_processIo) {
        s.processIo = m_ioTracker.update(counters, now);
        if (denied > 0)
            s.processIoNotes << note;
    }
    if (m_processUsage) {
        s.processUsage = m_usageTracker.update(counters, now);
        if (denied > 0)
            s.processUsageNotes << note;
    }
}

QJsonObject MacCollector::hardware()
{
    QJsonObject o;
    char model[256] = {};
    size_t size = sizeof model;
    if (sysctlbyname("machdep.cpu.brand_string", model, &size, nullptr, 0) == 0)
        o.insert("cpu_model", QString::fromUtf8(model));
    int cores = 0;
    if (sysctlValue("hw.logicalcpu", cores))
        o.insert("cpu_cores", cores);
    quint64 ram = 0;
    if (sysctlValue("hw.memsize", ram))
        o.insert("ram_bytes", double(ram));
    return o;
}

} // namespace chronicle

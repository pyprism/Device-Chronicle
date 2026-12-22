#include "windows_collector.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <dxgi.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <powerbase.h>
#include <psapi.h>

#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QSettings>
#include <QStorageInfo>

#include <algorithm>
#include <vector>

namespace chronicle {
namespace {

// Instance name and value of every instance of a wildcard counter.
QList<QPair<QString, double>> counterArray(PDH_HCOUNTER counter)
{
    QList<QPair<QString, double>> out;
    if (!counter)
        return out;
    DWORD size = 0, count = 0;
    if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, nullptr) != PDH_MORE_DATA)
        return out;
    std::vector<BYTE> buffer(size);
    auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(buffer.data());
    if (PdhGetFormattedCounterArrayW(counter, PDH_FMT_DOUBLE, &size, &count, items) != ERROR_SUCCESS)
        return out;
    for (DWORD i = 0; i < count; ++i) {
        if (items[i].FmtValue.CStatus == PDH_CSTATUS_VALID_DATA || items[i].FmtValue.CStatus == PDH_CSTATUS_NEW_DATA)
            out.append({QString::fromWCharArray(items[i].szName), items[i].FmtValue.doubleValue});
    }
    return out;
}

Value counterValue(PDH_HCOUNTER counter)
{
    PDH_FMT_COUNTERVALUE v{};
    if (counter && PdhGetFormattedCounterValue(counter, PDH_FMT_DOUBLE, nullptr, &v) == ERROR_SUCCESS)
        return v.doubleValue;
    return {};
}

// Base clock of the first CPU, in MHz.
double baseClock()
{
    return QSettings("HKEY_LOCAL_MACHINE\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                     QSettings::NativeFormat)
        .value("~MHz")
        .toDouble();
}

struct Adapter { Gpu gpu; QString luid; double dedicated; };

QList<Adapter> adapters()
{
    QList<Adapter> out;
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))))
        return out;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        if (SUCCEEDED(adapter->GetDesc1(&d)) && !(d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) {
            Adapter a;
            a.luid = QString::asprintf("luid_0x%08X_0x%08X", unsigned(d.AdapterLuid.HighPart),
                                       unsigned(d.AdapterLuid.LowPart));
            a.gpu.id = a.luid;
            a.gpu.name = QString::fromWCharArray(d.Description);
            a.gpu.vendor = d.VendorId == 0x8086 ? "intel" : d.VendorId == 0x10de ? "nvidia"
                         : d.VendorId == 0x1002 ? "amd" : "other";
            a.dedicated = double(d.DedicatedVideoMemory);
            out.append(a);
        }
        adapter->Release();
    }
    factory->Release();
    return out;
}

} // namespace

struct WindowsCollector::Pdh {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER cores = nullptr, total = nullptr, performance = nullptr, swap = nullptr;
    PDH_HCOUNTER gpuEngine = nullptr, gpuDedicated = nullptr, gpuShared = nullptr;
    double baseMhz = 0;

    PDH_HCOUNTER add(const wchar_t *path)
    {
        PDH_HCOUNTER counter = nullptr;
        // English names work on every display language.
        return PdhAddEnglishCounterW(query, path, 0, &counter) == ERROR_SUCCESS ? counter : nullptr;
    }
};

WindowsCollector::WindowsCollector() : m_pdh(std::make_unique<Pdh>())
{
    m_timer.start();
    if (PdhOpenQueryW(nullptr, 0, &m_pdh->query) != ERROR_SUCCESS)
        return;
    m_pdh->cores = m_pdh->add(L"\\Processor Information(*)\\% Processor Time");
    m_pdh->total = m_pdh->add(L"\\Processor Information(_Total)\\% Processor Time");
    m_pdh->performance = m_pdh->add(L"\\Processor Information(_Total)\\% Processor Performance");
    m_pdh->swap = m_pdh->add(L"\\Paging File(_Total)\\% Usage");
    m_pdh->gpuEngine = m_pdh->add(L"\\GPU Engine(*)\\Utilization Percentage");
    m_pdh->gpuDedicated = m_pdh->add(L"\\GPU Adapter Memory(*)\\Dedicated Usage");
    m_pdh->gpuShared = m_pdh->add(L"\\GPU Adapter Memory(*)\\Shared Usage");
    m_pdh->baseMhz = baseClock();
    PdhCollectQueryData(m_pdh->query);
}

WindowsCollector::~WindowsCollector()
{
    if (m_pdh->query)
        PdhCloseQuery(m_pdh->query);
}

Sample WindowsCollector::collect()
{
    Sample s;
    if (m_pdh->query)
        PdhCollectQueryData(m_pdh->query);

    // Instances are "group,number"; "_Total" entries are skipped.
    QMap<int, double> cores;
    for (const auto &item : counterArray(m_pdh->cores)) {
        const QStringList parts = item.first.split(',');
        bool ok = false;
        const int number = parts.value(1).toInt(&ok);
        if (ok)
            cores.insert(parts[0].toInt() * 64 + number, qBound(0.0, item.second, 100.0));
    }
    s.coreUsage = cores.values();
    s.cpuUsage = counterValue(m_pdh->total);
    if (const Value percent = counterValue(m_pdh->performance); percent && m_pdh->baseMhz > 0)
        s.cpuFreqMhz = m_pdh->baseMhz * *percent / 100.0;
    s.unavailable.append(Unavailable{"cpu.temp_c", "Windows needs a kernel driver to read CPU temperature"});

    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof memory;
    if (GlobalMemoryStatusEx(&memory)) {
        s.memTotal = double(memory.ullTotalPhys);
        s.memAvailable = double(memory.ullAvailPhys);
        s.memUsed = double(memory.ullTotalPhys - memory.ullAvailPhys);
    }
    PERFORMANCE_INFORMATION performance{};
    performance.cb = sizeof performance;
    if (GetPerformanceInfo(&performance, sizeof performance)) {
        s.processes = double(performance.ProcessCount);
        // Commit limit minus physical memory is the size of the page files.
        const double pageFile = performance.CommitLimit > performance.PhysicalTotal
            ? double(performance.CommitLimit - performance.PhysicalTotal) * performance.PageSize : 0;
        s.swapTotal = pageFile;
        if (const Value percent = counterValue(m_pdh->swap))
            s.swapUsed = pageFile * *percent / 100.0;
    }
    s.uptimeSeconds = double(GetTickCount64()) / 1000.0;

    for (const QStorageInfo &volume : QStorageInfo::mountedVolumes()) {
        const QString root = volume.rootPath();
        if (!volume.isValid() || !volume.isReady() || volume.bytesTotal() <= 0
            || GetDriveTypeW(reinterpret_cast<const wchar_t *>(root.utf16())) != DRIVE_FIXED)
            continue;
        s.disks.append(Disk{volume.displayName(), root, double(volume.bytesTotal()),
                        double(volume.bytesTotal() - volume.bytesFree())});
    }

    QList<NetCounter> counters;
    MIB_IF_TABLE2 *table = nullptr;
    if (GetIfTable2(&table) == NO_ERROR) {
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const MIB_IF_ROW2 &row = table->Table[i];
            // Real adapters only: filter drivers and tunnels repeat their traffic.
            if (!row.InterfaceAndOperStatusFlags.HardwareInterface || row.OperStatus != IfOperStatusUp)
                continue;
            counters.append(NetCounter{QString::fromWCharArray(row.Alias), row.InOctets, row.OutOctets});
        }
        FreeMibTable(table);
    }
    s.network = m_net.update(counters, m_timer.elapsed());

    const auto engines = counterArray(m_pdh->gpuEngine);
    const auto dedicated = counterArray(m_pdh->gpuDedicated);
    const auto shared = counterArray(m_pdh->gpuShared);
    static const QRegularExpression engineType("engtype_(.+)$");
    static const QRegularExpression physical("_phys_\\d+_eng_(\\d+)_");
    for (Adapter &a : adapters()) {
        // One instance per process and engine: sum per engine, then report the
        // busiest engine of each type.
        QMap<QString, double> perEngine;
        QMap<QString, QString> types;
        for (const auto &item : engines) {
            if (!item.first.contains(a.luid, Qt::CaseInsensitive))
                continue;
            const QString id = physical.match(item.first).captured(1);
            perEngine[id] += item.second;
            types[id] = engineType.match(item.first).captured(1);
        }
        QMap<QString, double> perType;
        for (auto it = perEngine.constBegin(); it != perEngine.constEnd(); ++it) {
            const QString type = types.value(it.key());
            perType[type] = qMax(perType.value(type), qMin(100.0, it.value()));
        }
        for (auto it = perType.constBegin(); it != perType.constEnd(); ++it) {
            a.gpu.engines.append(Engine{it.key(), it.value()});
            a.gpu.utilization = qMax(a.gpu.utilization.value_or(0), it.value());
        }
        const bool discrete = a.dedicated > 512.0 * 1024 * 1024;
        a.gpu.memoryShared = !discrete;
        for (const auto &item : discrete ? dedicated : shared) {
            if (item.first.contains(a.luid, Qt::CaseInsensitive))
                a.gpu.memoryUsed = a.gpu.memoryUsed.value_or(0) + item.second;
        }
        if (discrete)
            a.gpu.memoryTotal = a.dedicated;
        s.gpus.append(a.gpu);
    }
    readProcesses(s);
    return s;
}

void WindowsCollector::readProcesses(Sample &s)
{
    if (!m_processIo && !m_processUsage)
        return;
    std::vector<DWORD> pids(2048);
    DWORD bytes = 0;
    while (EnumProcesses(pids.data(), DWORD(pids.size() * sizeof(DWORD)), &bytes) && bytes == pids.size() * sizeof(DWORD))
        pids.resize(pids.size() * 2);
    QList<ProcessCounter> counters;
    int denied = 0;
    for (DWORD i = 0; i < bytes / sizeof(DWORD); ++i) {
        const DWORD pid = pids[i];
        if (pid == 0)
            continue;
        // The limited right is enough, and is granted for most of this user's processes.
        HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (!process) {
            ++denied;
            continue;
        }
        IO_COUNTERS io{};
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessIoCounters(process, &io) && GetProcessTimes(process, &created, &exited, &kernel, &user)) {
            wchar_t path[MAX_PATH * 2] = {};
            DWORD size = DWORD(std::size(path));
            QString name = QStringLiteral("pid %1").arg(pid);
            if (QueryFullProcessImageNameW(process, 0, path, &size)) // the program, not its arguments
                name = QFileInfo(QString::fromWCharArray(path, int(size))).fileName();
            ProcessCounter c;
            c.pid = pid;
            c.startKey = (quint64(created.dwHighDateTime) << 32) | created.dwLowDateTime;
            c.name = name;
            c.readBytes = io.ReadTransferCount;
            c.writeBytes = io.WriteTransferCount;
            // FILETIME is in 100 ns units.
            c.cpuMicros = ((quint64(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime)
                           + (quint64(user.dwHighDateTime) << 32 | user.dwLowDateTime)) / 10;
            PROCESS_MEMORY_COUNTERS memory{};
            if (GetProcessMemoryInfo(process, &memory, sizeof memory))
                c.memoryBytes = memory.WorkingSetSize;
            counters.append(c);
        } else {
            ++denied;
        }
        CloseHandle(process);
    }
    const qint64 now = m_timer.nsecsElapsed() / 1000;
    const QString note = "protected and other users' processes are not listed";
    if (m_processIo) {
        s.processIo = m_ioTracker.update(counters, now);
        s.processIoNotes << "Windows counts all I/O of a process, including network and devices, not only disk";
        if (denied > 0)
            s.processIoNotes << note;
    }
    if (m_processUsage) {
        s.processUsage = m_usageTracker.update(counters, now);
        if (denied > 0)
            s.processUsageNotes << note;
    }
}

QJsonObject WindowsCollector::hardware()
{
    QJsonObject o;
    const QSettings cpu("HKEY_LOCAL_MACHINE\\HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                        QSettings::NativeFormat);
    const QString model = cpu.value("ProcessorNameString").toString().trimmed();
    if (!model.isEmpty())
        o.insert("cpu_model", model);
    o.insert("cpu_cores", int(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)));
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof memory;
    if (GlobalMemoryStatusEx(&memory))
        o.insert("ram_bytes", double(memory.ullTotalPhys));
    return o;
}

} // namespace chronicle

#pragma once

#include "collector.h"
#include "trackers.h"

#include <functional>

namespace chronicle {

// Reads only files, so it also builds and is tested on other systems against a
// copy of /proc and /sys under root.
class LinuxCollector : public Collector {
public:
    struct Capacity { double total; double used; };
    using CapacityReader = std::function<std::optional<Capacity>(const QString &mount)>;
    using Clock = std::function<qint64()>; // microseconds, monotonic

    explicit LinuxCollector(QString root = {}, CapacityReader capacity = {}, Clock clock = {});

    // Unit of the resident size in /proc/<pid>/stat.
    static quint64 pageSize();

    Sample collect() override;
    QJsonObject hardware() override;
    void setProcessScan(bool io, bool usage) override { m_processIo = io; m_processUsage = usage; }

private:
    QByteArray read(const QString &path) const;
    Value number(const QString &path, double scale = 1.0) const;

    void readCpu(Sample &s);
    void readMemory(Sample &s);
    void readDisks(Sample &s);
    void readNetwork(Sample &s);
    void readSensors(Sample &s);
    void readSystem(Sample &s);
    void readGpus(Sample &s);
    void readProcesses(Sample &s);
    void readHwmonGpu(const QString &device, Gpu &g);
    void readIntelClients(QList<Gpu> &gpus);

    QString m_root;
    CapacityReader m_capacity;
    Clock m_clock;
    CpuTracker m_cpu;
    NetTracker m_net;
    bool m_processIo = false, m_processUsage = false;
    ProcessIoTracker m_ioTracker;
    ProcessUsageTracker m_usageTracker;
    RateTracker m_energy;
    RateTracker m_engineTime;                 // i915: nanoseconds of engine time
    QHash<QString, QPair<quint64, quint64>> m_cycles; // xe: busy and total cycles
};

} // namespace chronicle

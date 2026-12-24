#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>
#include <optional>

namespace chronicle {

using Value = std::optional<double>;

struct Temperature { QString name; double celsius = 0; };
struct Disk { QString name; QString mount; double totalBytes = 0; double usedBytes = 0; };
struct Interface { QString name; Value rxPerSecond; Value txPerSecond; };
struct Engine { QString name; double utilization = 0; };

struct Gpu {
    QString id;       // PCI address, UUID or platform identifier
    QString vendor;   // intel, nvidia, amd, apple, other
    QString name;
    QString driver;
    Value utilization;
    QList<Engine> engines;
    Value memoryUsed;
    Value memoryTotal;
    std::optional<bool> memoryShared;
    QList<Temperature> temperatures;
    Value powerW;
    Value freqMhz;
    Value fanRpm;
    Value fanPercent;
    QStringList notes;
};

struct Unavailable { QString metric; QString reason; };

// One process's CPU and memory. 100 percent is one full core, as in top.
struct ProcessUsage {
    qint64 pid = 0;
    QString name;
    Value cpuPercent;
    double memoryBytes = 0; // resident memory
};

// One process's disk activity. Totals are since the process started.
struct ProcessIo {
    qint64 pid = 0;
    QString name; // the program name only, never its arguments
    Value readPerSecond, writePerSecond;
    double readBytes = 0, writeBytes = 0;
};

// Raw, cumulative readings. Trackers turn them into rates and percentages.
struct CpuTicks { quint64 busy = 0; quint64 total = 0; };
struct NetCounter { QString name; quint64 rx = 0; quint64 tx = 0; };

struct Sample {
    Value cpuUsage;
    QList<double> coreUsage;
    Value cpuFreqMhz;
    Value cpuTempC;
    QList<double> load;
    Value memTotal, memUsed, memAvailable, swapTotal, swapUsed;
    QList<Disk> disks;
    QList<Interface> network;
    QList<Gpu> gpus;
    QList<Temperature> sensors;
    Value uptimeSeconds;
    Value processes;
    QList<ProcessIo> processIo;
    QStringList processIoNotes;
    QList<ProcessUsage> processUsage;
    QStringList processUsageNotes;
    QList<Unavailable> unavailable;
};

QJsonObject toJson(const Gpu &gpu);
QJsonObject toJson(const Sample &sample, qint64 timestampMs);

inline const QString kPartialPowerNote = QStringLiteral(
    "the driver reports no whole-card power, so power may cover the GPU chip only");

// Adds what extra knows to base, matching devices by id or name, else
// by being the only possible pair of one vendor. Load, engines and
// memory from extra replace base's; other fields only fill gaps.
// Entries of extra without a match are appended.
void mergeGpus(QList<Gpu> &base, const QList<Gpu> &extra);

} // namespace chronicle

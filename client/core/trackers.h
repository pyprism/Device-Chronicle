#pragma once

#include "model.h"

#include <QHash>

namespace chronicle {

// Turns cumulative CPU ticks into usage since the previous call.
class CpuTracker {
public:
    // cores: one entry per logical CPU. Fills cpuUsage and coreUsage, except on the first call.
    void update(const QList<CpuTicks> &cores, Sample &sample);

private:
    QList<CpuTicks> m_previous;
};

// Turns cumulative byte counters into bytes per second.
class NetTracker {
public:
    // A rate is omitted for a new interface and after a counter reset.
    QList<Interface> update(const QList<NetCounter> &counters, qint64 nowMs);

private:
    QHash<QString, NetCounter> m_previous;
    qint64 m_previousMs = 0;
};

// Turns a cumulative counter into a per-second rate, keyed by name.
class RateTracker {
public:
    Value update(const QString &key, quint64 value, qint64 nowUs);
    // Drops keys that were not updated at nowUs.
    void prune(qint64 nowUs);
    qsizetype size() const { return m_previous.size(); }

private:
    struct Point { quint64 value; qint64 atUs; };
    QHash<QString, Point> m_previous;
};

// One process's cumulative I/O counters. startKey is the start time (any unit), so a
// reused PID is not mistaken for the old process.
struct ProcessCounter {
    qint64 pid = 0;
    quint64 startKey = 0;
    QString name;
    quint64 readBytes = 0;
    quint64 writeBytes = 0;
    quint64 cpuMicros = 0;    // user plus system time, cumulative
    quint64 memoryBytes = 0;
    bool hasIo = true;        // false when the I/O counters were not readable
    bool hasUsage = true;
};

// Rates per process, and which processes are worth sending.
class ProcessIoTracker {
public:
    // Returns at most 2 * limit processes: the busiest right now, then the ones that
    // moved the most data in total. A process seen for the first time has no rate.
    QList<ProcessIo> update(const QList<ProcessCounter> &counters, qint64 nowUs, int limit = 8);

private:
    RateTracker m_rates;
};

// CPU percent per process from cumulative CPU time, and which processes are worth sending.
class ProcessUsageTracker {
public:
    // Returns at most 2 * limit processes: the busiest on the CPU, then the largest in
    // memory. A process seen for the first time has no CPU value.
    QList<ProcessUsage> update(const QList<ProcessCounter> &counters, qint64 nowUs, int limit = 8);

private:
    RateTracker m_rates;
};

} // namespace chronicle

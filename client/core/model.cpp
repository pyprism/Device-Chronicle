#include "model.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <cmath>

namespace chronicle {
namespace {

void put(QJsonObject &o, const char *key, const Value &v)
{
    if (v && std::isfinite(*v))
        o.insert(QLatin1String(key), *v);
}

template <typename T>
QJsonArray numbers(const QList<T> &list)
{
    QJsonArray a;
    for (const T &v : list)
        a.append(v);
    return a;
}

void putObject(QJsonObject &o, const char *key, const QJsonObject &child)
{
    if (!child.isEmpty())
        o.insert(QLatin1String(key), child);
}

void putArray(QJsonObject &o, const char *key, const QJsonArray &child)
{
    if (!child.isEmpty())
        o.insert(QLatin1String(key), child);
}

QJsonArray temperatureArray(const QList<Temperature> &temps)
{
    QJsonArray a;
    for (const Temperature &t : temps)
        a.append(QJsonObject{{"name", t.name}, {"temp_c", t.celsius}});
    return a;
}

} // namespace

QJsonObject toJson(const Gpu &g)
{
    QJsonObject o{{"id", g.id}, {"vendor", g.vendor}, {"name", g.name}};
    if (!g.driver.isEmpty())
        o.insert("driver", g.driver);
    put(o, "utilization_percent", g.utilization);
    QJsonArray engines;
    for (const Engine &e : g.engines)
        engines.append(QJsonObject{{"name", e.name}, {"utilization_percent", e.utilization}});
    putArray(o, "engines", engines);
    put(o, "memory_used_bytes", g.memoryUsed);
    put(o, "memory_total_bytes", g.memoryTotal);
    if (g.memoryShared)
        o.insert("memory_shared", *g.memoryShared);
    putArray(o, "temperatures", temperatureArray(g.temperatures));
    put(o, "power_w", g.powerW);
    put(o, "freq_mhz", g.freqMhz);
    put(o, "fan_rpm", g.fanRpm);
    put(o, "fan_percent", g.fanPercent);
    putArray(o, "notes", QJsonArray::fromStringList(g.notes));
    return o;
}

QJsonObject toJson(const Sample &s, qint64 timestampMs)
{
    QJsonObject o{{"type", "sample"}, {"ts", timestampMs}};

    QJsonObject cpu;
    put(cpu, "usage_percent", s.cpuUsage);
    putArray(cpu, "cores_percent", numbers(s.coreUsage));
    put(cpu, "freq_mhz", s.cpuFreqMhz);
    put(cpu, "temp_c", s.cpuTempC);
    putArray(cpu, "load", numbers(s.load));
    putObject(o, "cpu", cpu);

    QJsonObject memory;
    put(memory, "total_bytes", s.memTotal);
    put(memory, "used_bytes", s.memUsed);
    put(memory, "available_bytes", s.memAvailable);
    put(memory, "swap_total_bytes", s.swapTotal);
    put(memory, "swap_used_bytes", s.swapUsed);
    putObject(o, "memory", memory);

    QJsonArray disks;
    for (const Disk &d : s.disks)
        disks.append(QJsonObject{{"name", d.name}, {"mount", d.mount},
                                 {"total_bytes", d.totalBytes}, {"used_bytes", d.usedBytes}});
    putArray(o, "disks", disks);

    QJsonArray network;
    for (const Interface &i : s.network) {
        QJsonObject n{{"name", i.name}};
        put(n, "rx_bytes_per_s", i.rxPerSecond);
        put(n, "tx_bytes_per_s", i.txPerSecond);
        network.append(n);
    }
    putArray(o, "network", network);

    QJsonArray gpus;
    for (const Gpu &g : s.gpus)
        gpus.append(toJson(g));
    putArray(o, "gpus", gpus);
    putArray(o, "sensors", temperatureArray(s.sensors));

    QJsonObject system;
    put(system, "uptime_s", s.uptimeSeconds);
    put(system, "processes", s.processes);
    putObject(o, "system", system);

    if (!s.processIo.isEmpty() || !s.processIoNotes.isEmpty()) {
        QJsonArray processes;
        for (const ProcessIo &p : s.processIo) {
            QJsonObject item{{"pid", p.pid}, {"name", p.name}, {"read_bytes", p.readBytes}, {"write_bytes", p.writeBytes}};
            put(item, "read_bytes_per_s", p.readPerSecond);
            put(item, "write_bytes_per_s", p.writePerSecond);
            processes.append(item);
        }
        QJsonObject io;
        putArray(io, "processes", processes);
        putArray(io, "notes", QJsonArray::fromStringList(s.processIoNotes));
        o.insert("process_io", io);
    }

    if (!s.processUsage.isEmpty() || !s.processUsageNotes.isEmpty()) {
        QJsonArray processes;
        for (const ProcessUsage &p : s.processUsage) {
            QJsonObject item{{"pid", p.pid}, {"name", p.name}, {"memory_bytes", p.memoryBytes}};
            put(item, "cpu_percent", p.cpuPercent);
            processes.append(item);
        }
        QJsonObject usage;
        putArray(usage, "processes", processes);
        putArray(usage, "notes", QJsonArray::fromStringList(s.processUsageNotes));
        o.insert("process_usage", usage);
    }

    QJsonArray unavailable;
    for (const Unavailable &u : s.unavailable)
        unavailable.append(QJsonObject{{"metric", u.metric}, {"reason", u.reason}});
    putArray(o, "unavailable", unavailable);
    return o;
}

namespace {

bool isPciAddress(const QString &id)
{
    static const QRegularExpression address("^[0-9a-f]{4,8}:[0-9a-f]{2}:[0-9a-f]{2}\\.[0-7]$",
                                            QRegularExpression::CaseInsensitiveOption);
    return address.match(id).hasMatch();
}

// Whether two entries with different ids and names can still be one card.
bool couldBeSameGpu(const Gpu &a, const Gpu &b)
{
    if (a.vendor != b.vendor || (isPciAddress(a.id) && isPciAddress(b.id)))
        return false;
    if (a.memoryShared && b.memoryShared && *a.memoryShared != *b.memoryShared)
        return false;
    return !a.memoryTotal || !b.memoryTotal
        || qAbs(*a.memoryTotal - *b.memoryTotal) <= 0.1 * qMax(*a.memoryTotal, *b.memoryTotal);
}

} // namespace

void mergeGpus(QList<Gpu> &base, const QList<Gpu> &extra)
{
    const qsizetype originalCount = base.size();
    QList<qsizetype> matches(extra.size(), -1); // index into base for each extra
    QSet<qsizetype> used;
    auto pair = [&](qsizetype e, qsizetype b) { matches[e] = b; used.insert(b); };

    // By id, then by name.
    for (int pass = 0; pass < 2; ++pass) {
        for (qsizetype e = 0; e < extra.size(); ++e) {
            for (qsizetype i = 0; matches[e] < 0 && i < originalCount; ++i) {
                if (used.contains(i) || base[i].vendor != extra[e].vendor)
                    continue;
                const QString &a = pass == 0 ? base[i].id : base[i].name;
                const QString &b = pass == 0 ? extra[e].id : extra[e].name;
                if (a.compare(b, Qt::CaseInsensitive) == 0)
                    pair(e, i);
            }
        }
    }
    // Windows reports an adapter LUID and marketing name, Level Zero a PCI
    // address and device number. Pair what is left only if there is no choice.
    for (qsizetype e = 0; e < extra.size(); ++e) {
        if (matches[e] >= 0)
            continue;
        QList<qsizetype> candidates;
        for (qsizetype i = 0; i < originalCount; ++i) {
            if (!used.contains(i) && couldBeSameGpu(base[i], extra[e]))
                candidates.append(i);
        }
        if (candidates.size() != 1)
            continue;
        int rivals = 0;
        for (qsizetype other = 0; other < extra.size(); ++other)
            rivals += matches[other] < 0 && couldBeSameGpu(base[candidates.first()], extra[other]);
        if (rivals == 1)
            pair(e, candidates.first());
    }

    for (qsizetype index = 0; index < extra.size(); ++index) {
        const Gpu &e = extra[index];
        const qsizetype match = matches[index];
        if (match < 0) {
            base.append(e);
            continue;
        }
        Gpu &b = base[match];
        auto fill = [](Value &into, const Value &from) { if (!into) into = from; };
        // Level Zero may know a card only as "Intel(R) Graphics [0x56a1]".
        if (!e.name.isEmpty() && (b.name.isEmpty() || !e.name.contains("[0x")))
            b.name = e.name;
        // A PCI address survives reboots; a Windows LUID does not.
        if (isPciAddress(e.id))
            b.id = e.id;
        // A vendor library sees every process, while the OS collector's load and
        // memory figures may not (Intel fdinfo): prefer the library's.
        auto prefer = [](Value &into, const Value &from) { if (from) into = from; };
        prefer(b.utilization, e.utilization);
        prefer(b.memoryUsed, e.memoryUsed);
        prefer(b.memoryTotal, e.memoryTotal);
        const bool keptOwnPower = b.powerW.has_value();
        fill(b.powerW, e.powerW);
        fill(b.freqMhz, e.freqMhz);
        fill(b.fanRpm, e.fanRpm);
        fill(b.fanPercent, e.fanPercent);
        if (!b.memoryShared)
            b.memoryShared = e.memoryShared;
        if (!e.engines.isEmpty())
            b.engines = e.engines;
        if (b.temperatures.isEmpty())
            b.temperatures = e.temperatures;
        // The richer source replaced whatever the note was warning about.
        if (e.utilization && e.memoryUsed)
            b.notes = e.notes;
        else
            b.notes += e.notes;
        if (keptOwnPower)
            b.notes.removeAll(kPartialPowerNote);
    }
}

} // namespace chronicle

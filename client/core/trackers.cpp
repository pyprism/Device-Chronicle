#include "trackers.h"

#include <QSet>

#include <algorithm>

namespace chronicle {

void CpuTracker::update(const QList<CpuTicks> &cores, Sample &sample)
{
    if (cores.size() == m_previous.size()) {
        quint64 busy = 0, total = 0;
        QList<double> usage;
        for (qsizetype i = 0; i < cores.size(); ++i) {
            const CpuTicks &now = cores[i], &before = m_previous[i];
            const quint64 t = now.total > before.total ? now.total - before.total : 0;
            const quint64 b = now.busy > before.busy ? qMin(now.busy - before.busy, t) : 0;
            busy += b;
            total += t;
            usage.append(t ? 100.0 * b / t : 0.0);
        }
        if (total) {
            sample.cpuUsage = 100.0 * busy / total;
            sample.coreUsage = usage;
        }
    }
    m_previous = cores;
}

QList<Interface> NetTracker::update(const QList<NetCounter> &counters, qint64 nowMs)
{
    QList<Interface> out;
    const double seconds = (nowMs - m_previousMs) / 1000.0;
    QHash<QString, NetCounter> current;
    for (const NetCounter &c : counters) {
        Interface i{c.name, {}, {}};
        const auto before = m_previous.constFind(c.name);
        if (before != m_previous.constEnd() && seconds > 0) {
            if (c.rx >= before->rx)
                i.rxPerSecond = (c.rx - before->rx) / seconds;
            if (c.tx >= before->tx)
                i.txPerSecond = (c.tx - before->tx) / seconds;
        }
        out.append(i);
        current.insert(c.name, c);
    }
    m_previous = current;
    m_previousMs = nowMs;
    return out;
}

Value RateTracker::update(const QString &key, quint64 value, qint64 nowUs)
{
    Value rate;
    const auto before = m_previous.constFind(key);
    if (before != m_previous.constEnd() && value >= before->value && nowUs > before->atUs)
        rate = (value - before->value) * 1e6 / (nowUs - before->atUs);
    m_previous.insert(key, {value, nowUs});
    return rate;
}

void RateTracker::prune(qint64 nowUs)
{
    m_previous.removeIf([nowUs](const auto &it) { return it.value().atUs != nowUs; });
}

QList<ProcessIo> ProcessIoTracker::update(const QList<ProcessCounter> &counters, qint64 nowUs, int limit)
{
    QList<ProcessIo> all;
    all.reserve(counters.size());
    for (const ProcessCounter &c : counters) {
        if (!c.hasIo)
            continue;
        const QString key = QString::number(c.pid) + ':' + QString::number(c.startKey);
        ProcessIo p;
        p.pid = c.pid;
        p.name = c.name;
        p.readBytes = double(c.readBytes);
        p.writeBytes = double(c.writeBytes);
        p.readPerSecond = m_rates.update(key + 'r', c.readBytes, nowUs);
        p.writePerSecond = m_rates.update(key + 'w', c.writeBytes, nowUs);
        all.append(p);
    }
    m_rates.prune(nowUs);

    auto rate = [](const ProcessIo &p) { return p.readPerSecond.value_or(0) + p.writePerSecond.value_or(0); };
    auto total = [](const ProcessIo &p) { return p.readBytes + p.writeBytes; };
    QList<ProcessIo> out;
    QSet<qint64> chosen;
    auto take = [&](auto score) {
        QList<ProcessIo> sorted = all;
        std::stable_sort(sorted.begin(), sorted.end(), [&](const auto &a, const auto &b) { return score(a) > score(b); });
        int taken = 0;
        for (const ProcessIo &p : sorted) {
            if (taken == limit || score(p) <= 0)
                break;
            ++taken;
            if (!chosen.contains(p.pid)) {
                chosen.insert(p.pid);
                out.append(p);
            }
        }
    };
    take(rate);
    take(total);
    return out;
}

QList<ProcessUsage> ProcessUsageTracker::update(const QList<ProcessCounter> &counters, qint64 nowUs, int limit)
{
    QList<ProcessUsage> all;
    all.reserve(counters.size());
    for (const ProcessCounter &c : counters) {
        if (!c.hasUsage)
            continue;
        ProcessUsage p;
        p.pid = c.pid;
        p.name = c.name;
        p.memoryBytes = double(c.memoryBytes);
        // CPU microseconds per second of wall time; 1e6 per second is one full core.
        if (const Value rate = m_rates.update(QString::number(c.pid) + ':' + QString::number(c.startKey), c.cpuMicros, nowUs))
            p.cpuPercent = *rate / 1e4;
        all.append(p);
    }
    m_rates.prune(nowUs);

    QList<ProcessUsage> out;
    QSet<qint64> chosen;
    auto take = [&](auto score) {
        QList<ProcessUsage> sorted = all;
        std::stable_sort(sorted.begin(), sorted.end(), [&](const auto &a, const auto &b) { return score(a) > score(b); });
        int taken = 0;
        for (const ProcessUsage &p : sorted) {
            if (taken == limit || score(p) <= 0)
                break;
            ++taken;
            if (!chosen.contains(p.pid)) {
                chosen.insert(p.pid);
                out.append(p);
            }
        }
    };
    take([](const ProcessUsage &p) { return p.cpuPercent.value_or(0); });
    take([](const ProcessUsage &p) { return p.memoryBytes; });
    return out;
}

} // namespace chronicle

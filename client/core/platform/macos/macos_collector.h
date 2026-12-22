#pragma once

#include "collector.h"
#include "trackers.h"

#include <QElapsedTimer>

namespace chronicle {

class MacCollector : public Collector {
public:
    MacCollector();
    Sample collect() override;
    QJsonObject hardware() override;
    void setProcessScan(bool io, bool usage) override { m_processIo = io; m_processUsage = usage; }

private:
    void readProcesses(Sample &s);

    bool m_processIo = false, m_processUsage = false;
    ProcessIoTracker m_ioTracker;
    ProcessUsageTracker m_usageTracker;
    CpuTracker m_cpu;
    NetTracker m_net;
    QElapsedTimer m_timer;
};

} // namespace chronicle

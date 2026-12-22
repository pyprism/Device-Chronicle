#pragma once

#include "collector.h"
#include "trackers.h"

#include <QElapsedTimer>

namespace chronicle {

class WindowsCollector : public Collector {
public:
    WindowsCollector();
    ~WindowsCollector() override;
    Sample collect() override;
    QJsonObject hardware() override;
    void setProcessScan(bool io, bool usage) override { m_processIo = io; m_processUsage = usage; }

private:
    void readProcesses(Sample &s);

    bool m_processIo = false, m_processUsage = false;
    ProcessIoTracker m_ioTracker;
    ProcessUsageTracker m_usageTracker;
    struct Pdh; // performance counter handles
    std::unique_ptr<Pdh> m_pdh;
    NetTracker m_net;
    QElapsedTimer m_timer;
};

} // namespace chronicle

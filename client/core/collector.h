#pragma once

#include "model.h"

#include <QJsonObject>
#include <memory>

namespace chronicle {

class Collector {
public:
    virtual ~Collector() = default;
    // Never throws and never blocks for long. Unreadable metrics are left unset.
    virtual Sample collect() = 0;
    // Static facts sent in the hello message.
    virtual QJsonObject hardware() = 0;
    // Turns the per-process scan on or off. It reads every process, so it runs only for
    // what is enabled. Off by default; a collector without a scan ignores it.
    virtual void setProcessScan(bool io, bool usage) { Q_UNUSED(io); Q_UNUSED(usage); }
};

// Collector for the OS this binary was built for, including vendor GPU libraries.
std::unique_ptr<Collector> createCollector();

} // namespace chronicle

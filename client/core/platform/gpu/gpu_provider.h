#pragma once

#include "model.h"

#include <memory>

namespace chronicle {

// A vendor library loaded at runtime. Returns nothing if it is not installed.
class GpuProvider {
public:
    virtual ~GpuProvider() = default;
    virtual QList<Gpu> collect() = 0;
};

std::unique_ptr<GpuProvider> createNvmlProvider();
std::unique_ptr<GpuProvider> createLevelZeroProvider();

} // namespace chronicle

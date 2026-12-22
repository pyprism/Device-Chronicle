#include "collector.h"
#include "platform/gpu/gpu_provider.h"

#include <QSysInfo>

#if defined(Q_OS_LINUX)
#include "platform/linux/linux_collector.h"
#elif defined(Q_OS_WIN)
#include "platform/windows/windows_collector.h"
#elif defined(Q_OS_MACOS)
#include "platform/macos/macos_collector.h"
#else
#error "unsupported platform"
#endif

namespace chronicle {
namespace {

// Adds what NVIDIA's and Intel's own libraries know to the OS collector's GPUs.
class VendorGpuCollector : public Collector {
public:
    explicit VendorGpuCollector(std::unique_ptr<Collector> base) : m_base(std::move(base))
    {
        m_providers.push_back(createNvmlProvider());
        m_providers.push_back(createLevelZeroProvider());
    }

    Sample collect() override
    {
        Sample sample = m_base->collect();
        for (const auto &provider : m_providers) {
            const QList<Gpu> found = provider->collect();
            if (found.isEmpty())
                continue;
            // NVML identifies cards by UUID, so its list replaces NVIDIA placeholders.
            if (found.first().vendor == "nvidia") {
                sample.gpus.removeIf([&](const Gpu &g) {
                    return g.vendor == "nvidia" && !g.utilization
                        && std::none_of(found.begin(), found.end(),
                                        [&](const Gpu &n) { return n.name == g.name; });
                });
            }
            mergeGpus(sample.gpus, found);
        }
        return sample;
    }

    QJsonObject hardware() override { return m_base->hardware(); }
    void setProcessScan(bool io, bool usage) override { m_base->setProcessScan(io, usage); }

private:
    std::unique_ptr<Collector> m_base;
    std::vector<std::unique_ptr<GpuProvider>> m_providers;
};

} // namespace

std::unique_ptr<Collector> createCollector()
{
#if defined(Q_OS_LINUX)
    auto base = std::make_unique<LinuxCollector>();
#elif defined(Q_OS_WIN)
    auto base = std::make_unique<WindowsCollector>();
#else
    auto base = std::make_unique<MacCollector>();
#endif
    return std::make_unique<VendorGpuCollector>(std::move(base));
}

} // namespace chronicle

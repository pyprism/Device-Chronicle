// NVIDIA GPUs through NVML, which ships with the driver. The few declarations
// used here follow NVML's stable C ABI, so no NVIDIA SDK is needed to build.
#include "gpu_provider.h"

#include <QDir>
#include <QLibrary>

namespace chronicle {
namespace {

using Device = struct nvmlDevice_st *;
struct Utilization { unsigned int gpu; unsigned int memory; };
struct Memory { unsigned long long total; unsigned long long free; unsigned long long used; };

class Nvml : public GpuProvider {
public:
    Nvml()
    {
#if defined(Q_OS_MACOS)
        return; // NVIDIA has no macOS driver.
#endif
        m_library.setFileNameAndVersion("nvidia-ml", 1);
#if defined(Q_OS_WIN)
        m_library.setFileName("nvml");
#endif
        if (!m_library.load())
            return;
        if (!resolve(init, "nvmlInit_v2") || !resolve(shutdown, "nvmlShutdown")
            || !resolve(count, "nvmlDeviceGetCount_v2")
            || !resolve(handle, "nvmlDeviceGetHandleByIndex_v2")
            || !resolve(name, "nvmlDeviceGetName"))
            return;
        resolve(uuid, "nvmlDeviceGetUUID");
        resolve(utilization, "nvmlDeviceGetUtilizationRates");
        resolve(memory, "nvmlDeviceGetMemoryInfo");
        resolve(temperature, "nvmlDeviceGetTemperature");
        resolve(power, "nvmlDeviceGetPowerUsage");
        resolve(clock, "nvmlDeviceGetClockInfo");
        resolve(fan, "nvmlDeviceGetFanSpeed");
        m_ready = init() == 0;
    }

    ~Nvml() override
    {
        if (m_ready)
            shutdown();
    }

    QList<Gpu> collect() override
    {
        QList<Gpu> out;
        unsigned int n = 0;
        if (!m_ready || count(&n) != 0)
            return out;
        for (unsigned int i = 0; i < n; ++i) {
            Device device = nullptr;
            if (handle(i, &device) != 0)
                continue;
            Gpu g;
            g.vendor = "nvidia";
            g.driver = "nvidia";
            char text[96] = {};
            if (name(device, text, sizeof text) == 0)
                g.name = QString::fromUtf8(text);
            char id[96] = {};
            g.id = uuid && uuid(device, id, sizeof id) == 0 ? QString::fromLatin1(id)
                                                             : QStringLiteral("nvidia%1").arg(i);
            Utilization u{};
            if (utilization && utilization(device, &u) == 0)
                g.utilization = u.gpu;
            Memory m{};
            if (memory && memory(device, &m) == 0) {
                g.memoryUsed = double(m.used);
                g.memoryTotal = double(m.total);
                g.memoryShared = false;
            }
            unsigned int v = 0;
            if (temperature && temperature(device, 0, &v) == 0)
                g.temperatures.append(Temperature{"gpu", double(v)});
            if (power && power(device, &v) == 0)
                g.powerW = v / 1000.0;
            if (clock && clock(device, 0, &v) == 0)
                g.freqMhz = v;
            if (fan && fan(device, &v) == 0)
                g.fanPercent = v;
            out.append(g);
        }
        return out;
    }

private:
    template <typename F>
    bool resolve(F &function, const char *symbol)
    {
        function = reinterpret_cast<F>(m_library.resolve(symbol));
        return function != nullptr;
    }

    QLibrary m_library;
    bool m_ready = false;
    int (*init)() = nullptr;
    int (*shutdown)() = nullptr;
    int (*count)(unsigned int *) = nullptr;
    int (*handle)(unsigned int, Device *) = nullptr;
    int (*name)(Device, char *, unsigned int) = nullptr;
    int (*uuid)(Device, char *, unsigned int) = nullptr;
    int (*utilization)(Device, Utilization *) = nullptr;
    int (*memory)(Device, Memory *) = nullptr;
    int (*temperature)(Device, int, unsigned int *) = nullptr;
    int (*power)(Device, unsigned int *) = nullptr;
    int (*clock)(Device, int, unsigned int *) = nullptr;
    int (*fan)(Device, unsigned int *) = nullptr;
};

} // namespace

std::unique_ptr<GpuProvider> createNvmlProvider()
{
    return std::make_unique<Nvml>();
}

} // namespace chronicle

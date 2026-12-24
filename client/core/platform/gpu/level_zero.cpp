// Intel GPUs through the Level Zero Sysman API. Only the headers are used at
// build time; the loader is opened at runtime if the system has it.
#include "gpu_provider.h"
#include "trackers.h"

#include <QHash>
#include <QLibrary>
#include <zes_api.h>

#include <vector>

namespace chronicle {
namespace {

#define ZES_FUNCTIONS(X) \
    X(zesInit) X(zesDriverGet) X(zesDeviceGet) X(zesDeviceGetProperties) X(zesDevicePciGetProperties) \
    X(zesDeviceEnumMemoryModules) X(zesMemoryGetProperties) X(zesMemoryGetState) \
    X(zesDeviceEnumEngineGroups) X(zesEngineGetProperties) X(zesEngineGetActivity) \
    X(zesDeviceEnumTemperatureSensors) X(zesTemperatureGetProperties) X(zesTemperatureGetState) \
    X(zesDeviceEnumPowerDomains) X(zesPowerGetProperties) X(zesPowerGetEnergyCounter) \
    X(zesDeviceEnumFrequencyDomains) X(zesFrequencyGetProperties) X(zesFrequencyGetState) \
    X(zesDeviceEnumFans) X(zesFanGetState)

// Calls a Level Zero enumeration twice: once for the count, once for the handles.
template <typename Handle, typename Function, typename Parent>
std::vector<Handle> enumerate(Function function, Parent parent)
{
    uint32_t n = 0;
    if (function(parent, &n, nullptr) != ZE_RESULT_SUCCESS || n == 0)
        return {};
    std::vector<Handle> out(n);
    if (function(parent, &n, out.data()) != ZE_RESULT_SUCCESS)
        return {};
    out.resize(n);
    return out;
}

QString engineName(zes_engine_group_t type)
{
    switch (type) {
    case ZES_ENGINE_GROUP_COMPUTE_ALL: return "compute";
    case ZES_ENGINE_GROUP_MEDIA_ALL: return "media";
    case ZES_ENGINE_GROUP_COPY_ALL: return "copy";
    case ZES_ENGINE_GROUP_RENDER_ALL: return "render";
    default: return {};
    }
}

class LevelZero : public GpuProvider {
public:
    LevelZero()
    {
#if defined(Q_OS_MACOS)
        return; // Level Zero does not exist on macOS.
#endif
        m_library.setFileNameAndVersion("ze_loader", 1);
#if defined(Q_OS_WIN)
        m_library.setFileName("ze_loader");
#endif
        if (!m_library.load())
            return;
        bool complete = true;
#define RESOLVE(f) \
        f##_ = reinterpret_cast<decltype(&::f)>(m_library.resolve(#f)); \
        complete = complete && f##_;
        ZES_FUNCTIONS(RESOLVE)
#undef RESOLVE
        if (!complete || zesInit_(0) != ZE_RESULT_SUCCESS)
            return;
        uint32_t n = 0;
        if (zesDriverGet_(&n, nullptr) != ZE_RESULT_SUCCESS || n == 0)
            return;
        std::vector<zes_driver_handle_t> drivers(n);
        if (zesDriverGet_(&n, drivers.data()) != ZE_RESULT_SUCCESS)
            return;
        for (uint32_t i = 0; i < n; ++i)
            for (auto device : enumerate<zes_device_handle_t>(zesDeviceGet_, drivers[i]))
                m_devices.push_back(device);
    }

    QList<Gpu> collect() override
    {
        QList<Gpu> out;
        for (zes_device_handle_t device : m_devices) {
            zes_device_properties_t props{};
            props.stype = ZES_STRUCTURE_TYPE_DEVICE_PROPERTIES;
            props.core.stype = ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES;
            if (zesDeviceGetProperties_(device, &props) != ZE_RESULT_SUCCESS || props.core.vendorId != 0x8086)
                continue;
            Gpu g;
            g.vendor = "intel";
            g.name = QString::fromUtf8(props.core.name);
            zes_pci_properties_t pci{};
            pci.stype = ZES_STRUCTURE_TYPE_PCI_PROPERTIES;
            if (zesDevicePciGetProperties_(device, &pci) == ZE_RESULT_SUCCESS) {
                g.id = QString::asprintf("%04x:%02x:%02x.%x", pci.address.domain, pci.address.bus,
                                         pci.address.device, pci.address.function);
            } else {
                g.id = QStringLiteral("intel%1").arg(out.size());
            }
            const bool integrated = props.core.flags & ZE_DEVICE_PROPERTY_FLAG_INTEGRATED;
            g.memoryShared = integrated;
            readMemory(device, g);
            readEngines(device, g);
            readTemperatures(device, g);
            readPower(device, g);
            readFrequency(device, g);
            readFan(device, g);
            out.append(g);
        }
        return out;
    }

private:
    void readMemory(zes_device_handle_t device, Gpu &g)
    {
        double total = 0, free = 0;
        for (auto memory : enumerate<zes_mem_handle_t>(zesDeviceEnumMemoryModules_, device)) {
            zes_mem_properties_t props{};
            props.stype = ZES_STRUCTURE_TYPE_MEM_PROPERTIES;
            zes_mem_state_t state{};
            state.stype = ZES_STRUCTURE_TYPE_MEM_STATE;
            if (zesMemoryGetProperties_(memory, &props) != ZE_RESULT_SUCCESS
                || props.location != ZES_MEM_LOC_DEVICE
                || zesMemoryGetState_(memory, &state) != ZE_RESULT_SUCCESS)
                continue;
            total += double(state.size);
            free += double(state.free);
        }
        if (total > 0) {
            g.memoryTotal = total;
            g.memoryUsed = total - free;
        }
    }

    void readEngines(zes_device_handle_t device, Gpu &g)
    {
        int index = 0;
        for (auto engine : enumerate<zes_engine_handle_t>(zesDeviceEnumEngineGroups_, device)) {
            zes_engine_properties_t props{};
            props.stype = ZES_STRUCTURE_TYPE_ENGINE_PROPERTIES;
            zes_engine_stats_t stats{};
            ++index;
            if (zesEngineGetProperties_(engine, &props) != ZE_RESULT_SUCCESS)
                continue;
            const QString name = engineName(props.type);
            if (name.isEmpty() || zesEngineGetActivity_(engine, &stats) != ZE_RESULT_SUCCESS)
                continue;
            // activeTime and timestamp are both in microseconds.
            const QString key = g.id + name + QString::number(index);
            const auto before = m_engines.constFind(key);
            if (before != m_engines.constEnd() && stats.timestamp > before->timestamp
                && stats.activeTime >= before->activeTime) {
                const double percent = qMin(100.0, 100.0 * (stats.activeTime - before->activeTime)
                                                       / (stats.timestamp - before->timestamp));
                g.engines.append(Engine{name, percent});
                g.utilization = qMax(g.utilization.value_or(0), percent);
            }
            m_engines.insert(key, stats);
        }
    }

    void readTemperatures(zes_device_handle_t device, Gpu &g)
    {
        for (auto sensor : enumerate<zes_temp_handle_t>(zesDeviceEnumTemperatureSensors_, device)) {
            zes_temp_properties_t props{};
            props.stype = ZES_STRUCTURE_TYPE_TEMP_PROPERTIES;
            double celsius = 0;
            if (zesTemperatureGetProperties_(sensor, &props) != ZE_RESULT_SUCCESS
                || (props.type != ZES_TEMP_SENSORS_GPU && props.type != ZES_TEMP_SENSORS_MEMORY)
                || zesTemperatureGetState_(sensor, &celsius) != ZE_RESULT_SUCCESS)
                continue;
            g.temperatures.append(Temperature{props.type == ZES_TEMP_SENSORS_GPU ? "gpu" : "memory", celsius});
        }
    }

    // The order of the domains is up to the driver, so ask each what it covers.
    zes_power_domain_t powerDomain(zes_pwr_handle_t handle, bool &onSubdevice)
    {
        zes_power_ext_properties_t ext{};
        ext.stype = ZES_STRUCTURE_TYPE_POWER_EXT_PROPERTIES;
        zes_power_properties_t props{};
        props.stype = ZES_STRUCTURE_TYPE_POWER_PROPERTIES;
        props.pNext = &ext;
        if (zesPowerGetProperties_(handle, &props) != ZE_RESULT_SUCCESS)
            return ZES_POWER_DOMAIN_UNKNOWN;
        onSubdevice = props.onSubdevice;
        return ext.domain;
    }

    void readPower(zes_device_handle_t device, Gpu &g)
    {
        int best = -1, bestRank = -1, index = 0;
        zes_power_energy_counter_t counter{};
        for (auto handle : enumerate<zes_pwr_handle_t>(zesDeviceEnumPowerDomains_, device)) {
            bool onSubdevice = false;
            const zes_power_domain_t domain = powerDomain(handle, onSubdevice);
            const int rank = onSubdevice ? 0
                : domain == ZES_POWER_DOMAIN_CARD ? 3
                : domain == ZES_POWER_DOMAIN_PACKAGE ? 2 : 1;
            zes_power_energy_counter_t read{};
            // A domain that cannot be read must not hide one that can.
            if (rank > bestRank && zesPowerGetEnergyCounter_(handle, &read) == ZE_RESULT_SUCCESS) {
                best = index;
                bestRank = rank;
                counter = read;
            }
            ++index;
        }
        if (best < 0)
            return;
        // Energy is in microjoules, so the rate is in microwatts. The key names
        // the domain so that two counters are never subtracted from each other.
        const QString key = g.id + '/' + QString::number(best);
        if (const Value rate = m_energy.update(key, counter.energy, qint64(counter.timestamp))) {
            g.powerW = *rate / 1e6;
            if (bestRank < 3 && !g.memoryShared.value_or(false))
                g.notes.append(kPartialPowerNote);
        }
    }

    void readFrequency(zes_device_handle_t device, Gpu &g)
    {
        for (auto domain : enumerate<zes_freq_handle_t>(zesDeviceEnumFrequencyDomains_, device)) {
            zes_freq_properties_t props{};
            props.stype = ZES_STRUCTURE_TYPE_FREQ_PROPERTIES;
            zes_freq_state_t state{};
            state.stype = ZES_STRUCTURE_TYPE_FREQ_STATE;
            if (zesFrequencyGetProperties_(domain, &props) == ZE_RESULT_SUCCESS
                && props.type == ZES_FREQ_DOMAIN_GPU
                && zesFrequencyGetState_(domain, &state) == ZE_RESULT_SUCCESS && state.actual >= 0) {
                g.freqMhz = state.actual;
                return;
            }
        }
    }

    void readFan(zes_device_handle_t device, Gpu &g)
    {
        const auto fans = enumerate<zes_fan_handle_t>(zesDeviceEnumFans_, device);
        int32_t rpm = -1;
        if (!fans.empty() && zesFanGetState_(fans.front(), ZES_FAN_SPEED_UNITS_RPM, &rpm) == ZE_RESULT_SUCCESS
            && rpm >= 0)
            g.fanRpm = rpm;
    }

#define DECLARE(f) decltype(&::f) f##_ = nullptr;
    ZES_FUNCTIONS(DECLARE)
#undef DECLARE

    QLibrary m_library;
    std::vector<zes_device_handle_t> m_devices;
    QHash<QString, zes_engine_stats_t> m_engines;
    RateTracker m_energy;
};

} // namespace

std::unique_ptr<GpuProvider> createLevelZeroProvider()
{
    return std::make_unique<LevelZero>();
}

} // namespace chronicle

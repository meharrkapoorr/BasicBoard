#include "system.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <vector>

#if defined(_WIN32)
#include <winsock2.h>
#include <windows.h>
#include <iphlpapi.h>
#include <psapi.h>
#else
#include <ifaddrs.h>
#include <net/if.h>
#include <sys/socket.h>
#ifdef __APPLE__
#include <IOKit/ps/IOPowerSources.h>
#include <IOKit/ps/IOPSKeys.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif
#endif

namespace board {
namespace {
using Counter = std::uint64_t;
int ratio(Counter used, Counter total) {
    return total ? static_cast<int>(100.0 * (static_cast<double>(std::min(used, total)) /
                                           static_cast<double>(total))) : 0;
}
std::optional<bool> link_up() {
#ifdef _WIN32
    ULONG bytes = 15000;
    auto storage = std::vector<std::byte>(bytes);
    auto* addresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
    auto rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
        GAA_FLAG_SKIP_DNS_SERVER, nullptr, addresses, &bytes);
    if (rc == ERROR_BUFFER_OVERFLOW && bytes < 1024 * 1024) {
        storage.resize(bytes);
        addresses = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(storage.data());
        rc = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
            GAA_FLAG_SKIP_DNS_SERVER, nullptr, addresses, &bytes);
    }
    if (rc == ERROR_NO_DATA) return false;
    if (rc != NO_ERROR) return std::nullopt;
    for (auto* a = addresses; a; a = a->Next)
        if (a->OperStatus == IfOperStatusUp && a->IfType != IF_TYPE_SOFTWARE_LOOPBACK && a->FirstUnicastAddress)
            return true;
#else
    ifaddrs* list = nullptr;
    if (getifaddrs(&list)) return std::nullopt;
    bool up = false;
    for (const auto* a = list; a; a = a->ifa_next) {
        if (a->ifa_addr && (a->ifa_addr->sa_family == AF_INET || a->ifa_addr->sa_family == AF_INET6) &&
            (a->ifa_flags & IFF_UP) && (a->ifa_flags & IFF_RUNNING) && !(a->ifa_flags & IFF_LOOPBACK)) {
            up = true;
            break;
        }
    }
    freeifaddrs(list);
    return up;
#endif
    return false;
}
}

Metrics SystemMonitor::sample() {
    Metrics m;
    Counter total = 0, idle = 0;
#if defined(__linux__)
    std::ifstream stat("/proc/stat");
    std::string label;
    std::array<Counter, 8> ticks{};
    if (stat >> label && label == "cpu") {
        for (auto& tick : ticks) stat >> tick;
        if (stat) {
            for (const auto tick : ticks) total += tick;
            idle = ticks[3] + ticks[4];
        }
    }
    std::ifstream mem("/proc/meminfo");
    Counter capacity = 0, available = 0;
    bool has_available = false;
    for (std::string line; std::getline(mem, line);) {
        std::istringstream field(line);
        Counter value{};
        if (!(field >> label >> value)) continue;
        if (label == "MemTotal:") capacity = value;
        else if (label == "MemAvailable:") { available = value; has_available = true; break; }
    }
    if (capacity && has_available) m.memory = ratio(capacity - std::min(capacity, available), capacity);
    std::ifstream self("/proc/self/status");
    for (std::string line; std::getline(self, line);) {
        if (line.starts_with("VmRSS:")) {
            std::istringstream fields(line.substr(6));
            Counter kb{};
            if (fields >> kb) m.rss = kb * 1024;
            break;
        }
    }
    namespace fs = std::filesystem;
    std::error_code ec;
    for (auto it = fs::directory_iterator("/sys/class/power_supply", ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        std::ifstream type(it->path() / "type");
        if (type >> label && label == "Battery") {
            int level = 0;
            std::ifstream level_file(it->path() / "capacity");
            if (level_file >> level && level >= 0 && level <= 100) { m.battery = level; break; }
        }
    }
#elif defined(__APPLE__)
    const auto host = mach_host_self();
    host_cpu_load_info_data_t cpu{};
    mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
    if (host_statistics(host, HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&cpu), &count) == KERN_SUCCESS) {
        for (auto tick : cpu.cpu_ticks) total += tick;
        idle = cpu.cpu_ticks[CPU_STATE_IDLE];
    }
    Counter capacity = 0;
    std::size_t length = sizeof capacity;
    vm_statistics64_data_t vm{};
    count = HOST_VM_INFO64_COUNT;
    vm_size_t page = 0;
    if (sysctlbyname("hw.memsize", &capacity, &length, nullptr, 0) == 0 && capacity &&
        host_page_size(host, &page) == KERN_SUCCESS &&
        host_statistics64(host, HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&vm), &count) == KERN_SUCCESS) {
        const Counter available = (static_cast<Counter>(vm.free_count) + vm.inactive_count) * page;
        m.memory = ratio(capacity - std::min(capacity, available), capacity);
    }
    mach_port_deallocate(mach_task_self(), host);
    mach_task_basic_info_data_t task{};
    count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&task), &count) == KERN_SUCCESS)
        m.rss = task.resident_size;
    if (const auto info = IOPSCopyPowerSourcesInfo()) {
        if (const auto sources = IOPSCopyPowerSourcesList(info)) {
            for (CFIndex i = 0; i < CFArrayGetCount(sources); ++i) {
                const auto desc = IOPSGetPowerSourceDescription(info, CFArrayGetValueAtIndex(sources, i));
                if (!desc) continue;
                const auto type = CFDictionaryGetValue(desc, CFSTR(kIOPSTypeKey));
                if (!type || !CFEqual(type, CFSTR(kIOPSInternalBatteryType))) continue;
                const auto current = static_cast<CFNumberRef>(CFDictionaryGetValue(desc, CFSTR(kIOPSCurrentCapacityKey)));
                const auto max = static_cast<CFNumberRef>(CFDictionaryGetValue(desc, CFSTR(kIOPSMaxCapacityKey)));
                int level{}, capacity_value{};
                if (current && max && CFNumberGetValue(current, kCFNumberIntType, &level) &&
                    CFNumberGetValue(max, kCFNumberIntType, &capacity_value) && level >= 0 && capacity_value > 0)
                    m.battery = ratio(static_cast<Counter>(level), static_cast<Counter>(capacity_value));
                break;
            }
            CFRelease(sources);
        }
        CFRelease(info);
    }
#elif defined(_WIN32)
    const auto ticks = [](FILETIME time) {
        return (static_cast<Counter>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    FILETIME idle_time{}, kernel{}, user{};
    if (GetSystemTimes(&idle_time, &kernel, &user)) {
        total = ticks(kernel) + ticks(user);
        idle = ticks(idle_time);
    }
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof memory;
    if (GlobalMemoryStatusEx(&memory)) m.memory = static_cast<int>(memory.dwMemoryLoad);
    PROCESS_MEMORY_COUNTERS process{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &process, sizeof process)) m.rss = process.WorkingSetSize;
    SYSTEM_POWER_STATUS power{};
    if (GetSystemPowerStatus(&power) && power.BatteryLifePercent <= 100 && !(power.BatteryFlag & 128))
        m.battery = power.BatteryLifePercent;
#endif
    if (previous_total_ && total > previous_total_ && idle >= previous_idle_) {
        const auto change = total - previous_total_;
        m.cpu = ratio(change - std::min(change, idle - previous_idle_), change);
    }
    previous_total_ = total;
    previous_idle_ = idle;
    m.network = link_up();
    return m;
}

std::string percent(std::optional<int> value) { return value ? std::to_string(*value) + "%" : "—"; }
std::string memory_size(std::optional<std::uint64_t> bytes) {
    if (!bytes) return "—";
    std::ostringstream out;
    out << std::fixed << std::setprecision(1) << static_cast<double>(*bytes) / (1024 * 1024) << " MiB";
    return out.str();
}
}

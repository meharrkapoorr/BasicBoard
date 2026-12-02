#pragma once
#include <cstdint>
#include <optional>
#include <string>

namespace board {
struct Metrics {
    std::optional<int> cpu, memory, battery;
    std::optional<std::uint64_t> rss;
    std::optional<bool> network;
};
class SystemMonitor {
public:
    Metrics sample();
private:
    std::uint64_t previous_total_ = 0, previous_idle_ = 0;
};
std::string percent(std::optional<int> value);
std::string memory_size(std::optional<std::uint64_t> bytes);
}

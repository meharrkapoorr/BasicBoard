#pragma once
#include <chrono>
#include <cstdint>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace board {
using Day = std::chrono::sys_days;
using Stamp = std::int64_t;
constexpr int day_minutes = 24 * 60;
constexpr int slot_minutes = 15;

struct Event {
    int id = 0;
    Stamp start = 0, end = 0;
    std::string title, category;
    bool all_day = false;
    std::string source = "local", uid;
};
struct Block {
    std::size_t event;
    int first, last, lane, lanes;
};
struct LocalNow { Day day; int minute; };

Day parse_day(std::string_view value);
int parse_time(std::string_view value, bool allow_midnight = false);
std::string date_text(Day day);
std::string time_text(int minute, bool twelve_hour = false);
std::string weekday_text(Day day);
LocalNow local_now();
LocalNow local_at(std::time_t time);
Day week_start(Day day);
Stamp at(Day day, int minute = 0);
Day day_of(Stamp stamp);
int minute_of(Stamp stamp);
Stamp parse_rfc3339(std::string_view value);
std::string utc_boundary(Day day);
void validate_event(const Event& event);
std::vector<Block> layout_day(const std::vector<Event>& events, Day day, int first_minute, int last_minute);
}

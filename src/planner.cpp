#include "planner.h"

#include "config.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <ctime>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace board {
using namespace std::chrono;
namespace {
int digits(std::string_view value) {
    int result{};
    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), result);
    if (ec != std::errc{} || end != value.data() + value.size() ||
        value.empty() || value.front() < '0' || value.front() > '9')
        throw std::runtime_error("invalid number in date or time");
    return result;
}
std::string two(int n) { return (n < 10 ? "0" : "") + std::to_string(n); }
std::tm local_tm(std::time_t time) {
    std::tm output{};
#ifdef _WIN32
    if (localtime_s(&output, &time) != 0)
#else
    if (!localtime_r(&time, &output))
#endif
        throw std::runtime_error("date outside the system's local time range");
    return output;
}
}

Day parse_day(std::string_view value) {
    if (value.size() != 10 || value[4] != '-' || value[7] != '-')
        throw std::runtime_error("expected a date in YYYY-MM-DD format");
    const auto date = year(digits(value.substr(0, 4))) /
        month(static_cast<unsigned>(digits(value.substr(5, 2)))) /
        day(static_cast<unsigned>(digits(value.substr(8, 2))));
    if (!date.ok() || int(date.year()) < 1) throw std::runtime_error("invalid calendar date");
    return Day(date);
}

int parse_time(std::string_view value, bool allow_midnight) {
    if (value.size() != 5 || value[2] != ':') throw std::runtime_error("expected HH:MM");
    const int hour = digits(value.substr(0, 2)), minute = digits(value.substr(3, 2));
    if (allow_midnight && hour == 24 && minute == 0) return day_minutes;
    if (hour > 23 || minute > 59 || minute % slot_minutes)
        throw std::runtime_error("use a time on a 15-minute boundary");
    return hour * 60 + minute;
}

std::string date_text(Day value) {
    const year_month_day date(value);
    std::string year_text = std::to_string(int(date.year()));
    if (year_text.size() < 4) year_text.insert(0, 4 - year_text.size(), '0');
    return year_text + "-" + two(static_cast<int>(unsigned(date.month()))) +
        "-" + two(static_cast<int>(unsigned(date.day())));
}

std::string time_text(int minute, bool twelve_hour) {
    const int hour = minute / 60, rest = minute % 60;
    if (!twelve_hour) return two(hour) + ":" + two(rest);
    return std::to_string((hour + 11) % 12 + 1) + ":" + two(rest) + (hour % 24 >= 12 ? "pm" : "am");
}

std::string weekday_text(Day day) {
    constexpr std::array labels{"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    return labels[weekday(day).c_encoding()];
}
LocalNow local_now() { return local_at(std::time(nullptr)); }
LocalNow local_at(std::time_t time) {
    const auto tm = local_tm(time);
    return {Day(year(tm.tm_year + 1900) / month(static_cast<unsigned>(tm.tm_mon + 1)) /
        day(static_cast<unsigned>(tm.tm_mday))), tm.tm_hour * 60 + tm.tm_min};
}
Day week_start(Day day) { return day - days(weekday(day).iso_encoding() - 1); }
Stamp at(Day day, int minute) {
    return static_cast<Stamp>(day.time_since_epoch().count()) * day_minutes + minute;
}
Day day_of(Stamp stamp) {
    return Day(floor<days>(duration<Stamp, std::ratio<60>>(stamp)));
}
int minute_of(Stamp stamp) { return static_cast<int>(stamp - at(day_of(stamp))); }

Stamp parse_rfc3339(std::string_view value) {
    if (value.size() < 20 || value[10] != 'T' || value[13] != ':' || value[16] != ':')
        throw std::runtime_error("invalid timestamp");
    const auto date = parse_day(value.substr(0, 10));
    const int hour = digits(value.substr(11, 2)), minute = digits(value.substr(14, 2));
    const int second = digits(value.substr(17, 2));
    if (hour > 23 || minute > 59 || second > 60) throw std::runtime_error("invalid timestamp");
    auto zone = value.substr(19);
    if (zone.starts_with('.')) {
        zone.remove_prefix(1);
        const auto end = zone.find_first_not_of("0123456789");
        if (end == 0 || end == zone.npos) throw std::runtime_error("invalid timestamp fraction");
        zone.remove_prefix(end);
    }
    int offset = 0;
    if (zone != "Z") {
        if (zone.size() != 6 || (zone[0] != '+' && zone[0] != '-') || zone[3] != ':')
            throw std::runtime_error("timestamp needs a UTC offset");
        const int hours = digits(zone.substr(1, 2)), mins = digits(zone.substr(4, 2));
        if (hours > 23 || mins > 59) throw std::runtime_error("invalid UTC offset");
        offset = (hours * 60 + mins) * (zone[0] == '-' ? -1 : 1);
    }
    const auto seconds_since_epoch = (at(date, hour * 60 + minute) - offset) * 60 + std::min(second, 59);
    if (!std::in_range<std::time_t>(seconds_since_epoch)) throw std::runtime_error("timestamp is out of range");
    const auto local = local_at(static_cast<std::time_t>(seconds_since_epoch));
    return at(local.day, local.minute);
}

std::string utc_boundary(Day date) {
    const year_month_day day(date);
    std::tm tm{};
    tm.tm_year = int(day.year()) - 1900;
    tm.tm_mon = static_cast<int>(unsigned(day.month())) - 1;
    tm.tm_mday = static_cast<int>(unsigned(day.day()));
    tm.tm_isdst = -1;
    const std::time_t time = std::mktime(&tm);
    if (time == static_cast<std::time_t>(-1)) throw std::runtime_error("could not convert local midnight");
#ifdef _WIN32
    if (gmtime_s(&tm, &time) != 0)
#else
    if (!gmtime_r(&time, &tm))
#endif
        throw std::runtime_error("could not convert local midnight");
    char buffer[32]{};
    if (!std::strftime(buffer, sizeof buffer, "%Y-%m-%dT%H:%M:%SZ", &tm))
        throw std::runtime_error("could not format UTC time");
    return buffer;
}

void validate_event(const Event& event) {
    if (trim(event.title).empty()) throw std::runtime_error("event title is empty");
    if (event.title.size() > 4096 || event.category.size() > 256 || event.uid.size() > 4096)
        throw std::runtime_error("event text is too long");
    if (event.end <= event.start) throw std::runtime_error("end must be after start");
    const auto min = at(Day(year(1) / January / 1));
    const auto max = at(Day(year(9999) / December / 31), day_minutes - 1);
    if (event.start < min || event.end > max) throw std::runtime_error("event outside supported date range");
    if (event.all_day && (minute_of(event.start) || minute_of(event.end)))
        throw std::runtime_error("all-day events need whole dates");
}

std::vector<Block> layout_day(const std::vector<Event>& events, Day day, int first_minute, int last_minute) {
    std::vector<Block> result;
    const Stamp from = at(day, first_minute), to = at(day, last_minute);
    for (std::size_t i = 0; i < events.size(); ++i) {
        const auto& event = events[i];
        if (event.all_day || event.start >= to || event.end <= from) continue;
        const auto start = static_cast<int>(std::max(event.start, from) - from);
        const auto end = static_cast<int>(std::min(event.end, to) - from);
        result.push_back({i, start / slot_minutes, (end + slot_minutes - 1) / slot_minutes, 0, 1});
    }
    std::sort(result.begin(), result.end(), [](const Block& a, const Block& b) {
        return std::tie(a.first, a.last, a.event) < std::tie(b.first, b.last, b.event);
    });
    std::vector<int> lane_ends;
    std::size_t first = 0;
    int group_end = 0;
    for (std::size_t i = 0; i < result.size(); ++i) {
        auto& block = result[i];
        if (block.first >= group_end) {
            for (; first < i; ++first) result[first].lanes = static_cast<int>(lane_ends.size());
            lane_ends.clear();
        }
        const auto lane = std::find_if(lane_ends.begin(), lane_ends.end(), [&](int end) { return end <= block.first; });
        block.lane = static_cast<int>(lane - lane_ends.begin());
        if (lane == lane_ends.end()) lane_ends.push_back(block.last);
        else *lane = block.last;
        group_end = std::max(group_end, block.last);
    }
    for (; first < result.size(); ++first) result[first].lanes = static_cast<int>(lane_ends.size());
    return result;
}
}

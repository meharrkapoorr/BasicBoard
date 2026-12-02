#include "ical.h"
#include "config.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace board {
namespace {
constexpr std::size_t file_limit = 16 * 1024 * 1024;
using Fields = std::map<std::string, std::pair<std::string, std::string>>;
std::string upper(std::string text) {
    for (char& ch : text) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    return text;
}
std::string compact(std::string text) {
    std::erase(text, '-'); std::erase(text, ':');
    return text;
}
std::string decode(std::string_view value, bool category = false) {
    std::string result;
    bool escape = false;
    for (char ch : value) {
        if (escape) { result += ch == 'n' || ch == 'N' ? '\n' : ch; escape = false; }
        else if (ch == '\\') escape = true;
        else if (ch == ',' && category) break;
        else result += ch;
    }
    if (escape) result += '\\';
    return result;
}
std::string encode(std::string_view value) {
    std::string result;
    for (char ch : value) {
        if (ch == '\r') continue;
        if (ch == '\n') result += "\\n";
        else {
            if (ch == '\\' || ch == ',' || ch == ';') result += '\\';
            result += ch;
        }
    }
    return result;
}
void line(std::ostream& out, std::string value) {
    std::size_t limit = 75;
    while (value.size() > limit) {
        std::size_t bytes = limit;
        // An unfolded UTF-8 character should also stay intact on the wire.
        while (bytes && (static_cast<unsigned char>(value[bytes]) & 0xC0) == 0x80) --bytes;
        if (!bytes) bytes = limit;
        out.write(value.data(), static_cast<std::streamsize>(bytes));
        out << "\r\n ";
        value.erase(0, bytes);
        limit = 74;
    }
    out << value << "\r\n";
}

std::string timezone(std::string_view params) {
    const auto pos = upper(std::string(params)).find(";TZID=");
    if (pos == std::string::npos) return {};
    auto value = params.substr(pos + 6);
    if (value.starts_with('"')) {
        value.remove_prefix(1);
        return std::string(value.substr(0, value.find('"')));
    }
    return std::string(value.substr(0, value.find(';')));
}
std::pair<Stamp, bool> calendar_date(const Fields::mapped_type& field) {
    const auto& [params, value] = field;
    if (value.size() != 8 && value.size() != 15 && value.size() != 16)
        throw std::runtime_error("invalid calendar timestamp");
    const auto date = parse_day(value.substr(0, 4) + "-" + value.substr(4, 2) + "-" + value.substr(6, 2));
    if (value.size() == 8) return {at(date), true};
    if (value[8] != 'T' || (value.size() == 16 && value.back() != 'Z') ||
        value.find_first_not_of("0123456789", 9) < 15)
        throw std::runtime_error("invalid calendar timestamp");
    const int hours = std::stoi(value.substr(9, 2)), minutes = std::stoi(value.substr(11, 2));
    if (hours > 23 || minutes > 59 || std::stoi(value.substr(13, 2)) > 60)
        throw std::runtime_error("invalid calendar timestamp");
    if (value.size() == 16) {
        const auto converted = parse_rfc3339(date_text(date) + "T" + value.substr(9, 2) + ":" +
            value.substr(11, 2) + ":" + value.substr(13, 2) + "Z");
        return {converted, false};
    }
    const auto zone = timezone(params);
    if (zone.empty()) return {at(date, hours * 60 + minutes), false};
#if defined(__cpp_lib_chrono) && __cpp_lib_chrono >= 201907L
    using namespace std::chrono;
    const auto local = local_time<std::chrono::minutes>(date.time_since_epoch()) + std::chrono::minutes(hours * 60 + minutes);
    const auto utc = locate_zone(zone)->to_sys(local, choose::earliest);
    const auto converted = local_at(static_cast<std::time_t>(duration_cast<seconds>(utc.time_since_epoch()).count()));
    return {at(converted.day, converted.minute), false};
#else
    throw std::runtime_error("named time zones need a C++ time-zone database; export in UTC");
#endif
}

Stamp duration_minutes(std::string_view text, bool all_day) {
    if (!text.starts_with("P")) throw std::runtime_error("unsupported calendar duration");
    text.remove_prefix(1);
    bool time = false;
    const std::string units = "WDHMS";
    int last_unit = -1;
    Stamp total = 0;
    while (!text.empty()) {
        if (text.front() == 'T' && !time && last_unit != 0 && !all_day) {
            time = true;
            text.remove_prefix(1);
            if (text.empty()) throw std::runtime_error("invalid duration");
            continue;
        }
        const auto count = text.find_first_not_of("0123456789");
        if (count == 0 || count > 7) throw std::runtime_error("invalid duration");
        const auto unit = units.find(text[count]);
        if (unit == units.npos || static_cast<int>(unit) <= last_unit ||
            (unit > 1) != time || (unit == 0 && count + 1 != text.size()))
            throw std::runtime_error("invalid duration");
        const std::array<Stamp, 5> scale{7 * day_minutes, day_minutes, 60, 1, 0};
        const int amount = std::stoi(std::string(text.substr(0, count)));
        total += amount * scale[unit];
        if (unit == 4 && amount % 60) ++total;
        if (unit == 4) total += amount / 60;
        last_unit = static_cast<int>(unit);
        text.remove_prefix(count + 1);
    }
    if (!total) throw std::runtime_error("calendar duration must be positive");
    return total;
}

Event event_from(const Fields& fields) {
    for (const auto* recurrence : {"RRULE", "RDATE", "RECURRENCE-ID", "EXDATE"}) {
        if (fields.contains(recurrence)) throw std::runtime_error("recurring event");
    }
    if (!fields.contains("DTSTART") || !fields.contains("UID") || fields.at("UID").second.empty())
        throw std::runtime_error("missing DTSTART or UID");
    Event e;
    const auto [start, all_day] = calendar_date(fields.at("DTSTART"));
    e.start = start;
    e.all_day = all_day;
    e.uid = decode(fields.at("UID").second);
    e.title = fields.contains("SUMMARY") ? decode(fields.at("SUMMARY").second) : "(untitled)";
    if (fields.contains("CATEGORIES")) e.category = decode(fields.at("CATEGORIES").second, true);
    if (const auto end = fields.find("DTEND"); end != fields.end()) {
        const auto [stamp, end_all_day] = calendar_date(end->second);
        if (all_day != end_all_day) throw std::runtime_error("start and end have different date formats");
        e.end = stamp;
    } else if (fields.contains("DURATION")) {
        e.end = e.start + duration_minutes(fields.at("DURATION").second, all_day);
    } else {
        e.end = e.start + (all_day ? day_minutes : slot_minutes);
    }
    validate_event(e);
    return e;
}
}

CalendarFile read_calendar(std::istream& input) {
    CalendarFile result;
    Fields fields;
    std::vector<std::string> stack;
    std::string physical, logical;
    bool calendar = false;
    auto consume = [&](std::string_view record) {
        std::size_t separator = std::string_view::npos;
        bool quoted = false;
        for (std::size_t i = 0; i < record.size(); ++i) {
            if (record[i] == '"') quoted = !quoted;
            if (!quoted && record[i] == ':') { separator = i; break; }
        }
        if (separator == record.npos) return;
        const auto key_split = std::min(record.find(';'), separator);
        const auto key = upper(std::string(record.substr(0, key_split)));
        std::string value(record.substr(separator + 1));
        if (key == "BEGIN") {
            value = upper(std::move(value));
            if (stack.size() >= 16) throw std::runtime_error("calendar components are nested too deeply");
            if (stack.empty() && value != "VCALENDAR") throw std::runtime_error("expected VCALENDAR");
            if (value == "VEVENT" && stack.size() == 1) fields.clear();
            stack.push_back(value);
        } else if (key == "END") {
            if (stack.empty() || upper(value) != stack.back()) throw std::runtime_error("unbalanced calendar component");
            if (stack.size() == 2 && stack.back() == "VEVENT") {
                try {
                    if (!fields.contains("STATUS") || upper(fields.at("STATUS").second) != "CANCELLED")
                        result.events.push_back(event_from(fields));
                } catch (const std::runtime_error& e) {
                    result.skipped.emplace_back(e.what());
                }
            }
            if (stack.size() == 1) calendar = true;
            stack.pop_back();
        } else if (stack.size() == 2 && stack.back() == "VEVENT") {
            fields.try_emplace(key, std::string(record.substr(key_split, separator - key_split)), std::move(value));
        }
    };
    std::size_t bytes = 0;
    while (std::getline(input, physical)) {
        if (bytes == 0 && physical.starts_with("\xEF\xBB\xBF")) physical.erase(0, 3);
        bytes += physical.size() + 1;
        if (bytes > file_limit) throw std::runtime_error("calendar exceeds the 16 MiB import limit");
        if (physical.ends_with('\r')) physical.pop_back();
        if (!logical.empty() && (physical.starts_with(' ') || physical.starts_with('\t'))) {
            logical.append(physical.substr(1));
        } else {
            consume(logical);
            logical = std::move(physical);
        }
    }
    consume(logical);
    if (input.bad() || !calendar || !stack.empty()) throw std::runtime_error("incomplete or unreadable calendar");
    return result;
}

void write_calendar(std::ostream& out, const std::vector<Event>& events) {
    out << "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//Basic Board//Planner//EN\r\nCALSCALE:GREGORIAN\r\n";
    const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    const auto date = std::chrono::floor<std::chrono::days>(now);
    const auto time = std::chrono::hh_mm_ss(now - date);
    auto seconds = std::to_string(time.seconds().count());
    if (seconds.size() < 2) seconds.insert(0, 1, '0');
    const auto stamp = compact(date_text(date) + "T" +
        time_text(static_cast<int>(std::chrono::duration_cast<std::chrono::minutes>(now - date).count())) + seconds + "Z");
    for (const auto& e : events) {
        validate_event(e);
        if (e.uid.empty()) throw std::runtime_error("cannot export an event without a UID");
        line(out, "BEGIN:VEVENT");
        line(out, "UID:" + encode(e.uid));
        line(out, "DTSTAMP:" + stamp);
        for (const auto& [field, when] : {std::pair{"DTSTART", e.start}, std::pair{"DTEND", e.end}}) {
            auto formatted = date_text(day_of(when));
            if (!e.all_day) formatted += "T" + time_text(minute_of(when)) + "00";
            line(out, std::string(field) + (e.all_day ? ";VALUE=DATE:" : ":") + compact(formatted));
        }
        line(out, "SUMMARY:" + encode(e.title));
        if (!e.category.empty()) line(out, "CATEGORIES:" + encode(e.category));
        line(out, "END:VEVENT");
    }
    out << "END:VCALENDAR\r\n";
    if (!out) throw std::runtime_error("could not write calendar");
}

CalendarFile import_calendar(const std::filesystem::path& path) {
    if (std::filesystem::file_size(path) > file_limit) throw std::runtime_error("calendar exceeds the 16 MiB import limit");
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("could not open calendar");
    return read_calendar(input);
}
void export_calendar(const std::filesystem::path& path, const std::vector<Event>& events) {
    if (std::filesystem::exists(std::filesystem::symlink_status(path)))
        throw std::runtime_error("calendar output already exists");
    std::ofstream output(path, std::ios::binary);
    if (!output) throw std::runtime_error("could not create calendar");
    try {
        write_calendar(output, events);
        output.close();
        if (!output) throw std::runtime_error("could not finish writing calendar");
    } catch (...) {
        output.close();
        std::error_code error;
        std::filesystem::remove(path, error);
        throw;
    }
}
}

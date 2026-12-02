#pragma once
#include "planner.h"
#include <filesystem>
#include <iosfwd>

namespace board {
struct CalendarFile {
    std::vector<Event> events;
    std::vector<std::string> skipped;
};
CalendarFile read_calendar(std::istream& input);
void write_calendar(std::ostream& output, const std::vector<Event>& events);
CalendarFile import_calendar(const std::filesystem::path& path);
void export_calendar(const std::filesystem::path& path, const std::vector<Event>& events);
}

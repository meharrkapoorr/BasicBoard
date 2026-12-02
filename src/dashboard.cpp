#include "dashboard.h"

#include <algorithm>
#include <array>
#include <ranges>

namespace board {
namespace {
using namespace ftxui;
using namespace std::chrono;

Color theme_color(const std::string& name) {
    if (name == "green") return Color::GreenLight;
    if (name == "dark-green") return Color::Green;
    if (name == "white") return Color::White;
    if (name == "gray") return Color::GrayLight;
    if (name == "cyan") return Color::CyanLight;
    if (name == "blue") return Color::BlueLight;
    if (name == "yellow") return Color::YellowLight;
    if (name == "red") return Color::RedLight;
    if (name == "magenta") return Color::MagentaLight;
    if (name == "default") return Color::Default;
    return Color::Black;
}
Element quiet(std::string contents) { return text(display_text(contents)) | dim; }
Element cell(std::string contents, int width, bool faded = false) {
    auto element = text(display_text(contents));
    if (faded) element |= dim;
    return element | size(WIDTH, EQUAL, std::max(0, width));
}
Element title(std::string name) { return text(std::move(name)) | bold; }
Element frame(std::string heading, Element content, int width, int height, Color accent) {
    return vbox({title(std::move(heading)), std::move(content) | flex}) |
        borderLight | color(accent) | size(WIDTH, EQUAL, std::max(1, width)) |
        size(HEIGHT, EQUAL, std::max(1, height));
}
Element selected_line(std::string line, bool selected) {
    auto row = text((selected ? "› " : "  ") + display_text(line));
    return selected ? row | bold | inverted : row;
}

std::string event_name(const Event& event, bool category = true) {
    std::string out = "#" + std::to_string(event.id) + " " + event.title;
    if (category && !event.category.empty()) out += " [" + event.category + "]";
    if (event.source == "google") out += " · Google";
    return out;
}
std::string event_times(const Event& event, Day day, bool twelve) {
    if (event.all_day) return "all day";
    const auto start = event.start < at(day) ? "…" : time_text(minute_of(event.start), twelve);
    std::string end;
    if (event.end > at(day, day_minutes)) end = "…";
    else if (event.end == at(day, day_minutes)) end = time_text(day_minutes, twelve);
    else end = time_text(minute_of(event.end), twelve);
    return start + "–" + end;
}

struct TimelineDay {
    Day day;
    std::vector<Block> blocks;
    std::vector<const Event*> all_day;
};
Element day_slot(const TimelineDay& day, const View& view, int row, int offset, int width, bool twelve, bool compact) {
    const std::size_t count = day.blocks.size();
    int lanes = 1;
    std::vector<const Block*> visible;
    for (std::size_t i = 0; i < count; ++i) {
        const auto& block = day.blocks[i];
        if (block.first <= row && row < block.last) {
            visible.push_back(&block);
            lanes = block.lanes;
        }
    }
    if (visible.empty()) return cell("", width);
    const int shown = std::max(1, std::min(lanes, width / (compact ? 5 : 9)));
    Elements parts;
    const bool overflow = lanes > shown;
    const int regular = width / shown;
    for (int lane = 0; lane < shown; ++lane) {
        const int span = lane + 1 == shown ? width - regular * lane : regular;
        const auto it = std::ranges::find_if(visible, [lane](const Block* block) { return block->lane == lane; });
        if (it == visible.end() || (overflow && lane == shown - 1 && shown > 1)) {
            const auto hidden = std::ranges::count_if(visible, [lane](const Block* block) { return block->lane >= lane; });
            if (overflow && lane == shown - 1 && hidden > 0) parts.push_back(cell(" +" + std::to_string(hidden), span, true));
            else parts.push_back(cell("", span));
            continue;
        }
        const auto& block = **it;
        const auto& event = view.events[block.event];
        std::string label;
        if (row == block.first || row == offset) label = "▌" + event_name(event, !compact);
        else if (row == block.first + 1 && !compact) label = "│ " + event_times(event, day.day, twelve);
        else label = "│";
        if (overflow && shown == 1 && visible.size() > 1 && span > 5) {
            const auto other = " +" + std::to_string(visible.size() - 1);
            auto first = cell(label, span - static_cast<int>(other.size()));
            auto suffix = text(other) | dim;
            auto part = hbox({std::move(first), std::move(suffix)}) | size(WIDTH, EQUAL, span);
            parts.push_back(event.id == view.selected_event ? part | inverted : part);
        } else {
            auto part = cell(label, span, row != block.first && row != offset);
            parts.push_back(event.id == view.selected_event ? part | inverted : part);
        }
    }
    return hbox(std::move(parts));
}

Element planner(const Config& c, const View& v, int width, int height, int terminal_rows, Color accent) {
    const int available = std::max(1, width - 2);
    const int time_width = available < 15 ? 0 : (c.twelve_hour ? 9 : 7);
    const int grid_width = std::max(1, available - time_width);
    const bool seven = v.weekly && grid_width >= 63;
    const int columns = seven ? 7 : 1;
    const int between = seven ? 1 : 0;
    const auto first = seven ? week_start(v.day) : v.day;
    const int first_minute = (v.full_hours ? 0 : c.first_hour) * 60;
    const int last_minute = (v.full_hours ? 24 : c.last_hour) * 60;
    const int slots = (last_minute - first_minute) / slot_minutes;
    std::array<TimelineDay, 7> days_data;
    for (int column = 0; column < columns; ++column) {
        auto& entry = days_data[static_cast<std::size_t>(column)];
        entry.day = first + days(column);
        entry.blocks = layout_day(v.events, entry.day, first_minute, last_minute);
        for (const auto& event : v.events)
            if (event.all_day && event.start < at(entry.day + days(1)) && event.end > at(entry.day))
                entry.all_day.push_back(&event);
    }
    const int normal_width = (grid_width - between * (columns - 1)) / columns;
    const auto width_of = [=](int column) {
        return column + 1 == columns ? grid_width - (normal_width + between) * column : normal_width;
    };
    auto column_row = [&](std::string label, const auto& column_element) {
        Elements content;
        if (time_width) content.push_back(cell(std::move(label), time_width, true));
        for (int i = 0; i < columns; ++i) {
            if (i) content.push_back(text("│") | dim);
            content.push_back(column_element(days_data[static_cast<std::size_t>(i)], width_of(i)));
        }
        return hbox(std::move(content));
    };

    const int rows = visible_timeline_rows(terminal_rows);
    const int offset = std::clamp(v.offset, 0, std::max(0, slots - rows));
    Elements contents;
    if (height > 6) {
        contents.push_back(column_row("", [&](const TimelineDay& entry, int w) {
            auto label = weekday_text(entry.day) + " " +
                (seven ? date_text(entry.day).substr(5) : date_text(entry.day));
            if (entry.day == v.now.day && !seven) label += "  today";
            return entry.day == v.day ? cell(label, w) | bold : cell(label, w, true);
        }));
        contents.push_back(column_row("all", [&](const TimelineDay& day, int w) {
            if (day.all_day.empty()) return cell("—", w, true);
            const auto it = std::ranges::find_if(day.all_day, [&](const Event* e) { return e->id == v.selected_event; });
            const auto* e = it == day.all_day.end() ? day.all_day.front() : *it;
            std::string line;
            if (day.all_day.size() > 1) line = "+" + std::to_string(day.all_day.size() - 1) + " ";
            line += event_name(*e, !seven);
            auto label = cell(line, w);
            return it == day.all_day.end() ? label : label | inverted;
        }));
    }
    for (int row = offset; row < std::min(slots, offset + rows); ++row) {
        const int minute = first_minute + row * slot_minutes;
        const bool current = v.now.minute >= minute && v.now.minute < minute + slot_minutes;
        const bool show_time = minute % 60 == 0 || row == offset || (current && !seven && v.day == v.now.day);
        const auto clock = show_time ? time_text(current && !seven && v.day == v.now.day ? v.now.minute : minute, c.twelve_hour)
                                     : (minute % 30 == 0 ? "  ·" : "");
        contents.push_back(column_row(clock, [&](const TimelineDay& entry, int w) {
            const bool now = current && entry.day == v.now.day && w > 1;
            auto slot = day_slot(entry, v, row, offset, w - static_cast<int>(now), c.twelve_hour, seven);
            return now ? hbox({text("▸") | bold, std::move(slot)}) : slot;
        }));
    }
    if (height >= 8) {
        std::string footer = time_text(first_minute + offset * slot_minutes, c.twelve_hour) + "–" +
            time_text(first_minute + std::min(slots, offset + rows) * slot_minutes, c.twelve_hour);
        const auto selected = std::ranges::find(v.events, v.selected_event, &Event::id);
        if (selected != v.events.end()) {
            const auto event_day = day_of(selected->start);
            const auto range = selected->all_day ? "all day " + date_text(event_day) :
                weekday_text(event_day) + " " + event_times(*selected, event_day, c.twelve_hour);
            footer = event_name(*selected) + " · " + range;
        }
        contents.push_back(filler());
        contents.push_back(quiet(std::move(footer)));
    }
    std::string heading = " Planner · ";
    if (v.weekly) {
        heading += "week of " + date_text(week_start(v.day));
        if (!seven) heading += " · " + weekday_text(v.day);
    } else {
        heading += date_text(v.day);
    }
    return frame(std::move(heading), vbox(std::move(contents)), width, height, accent);
}

std::string task_text(const Task& t) {
    auto line = std::string(t.done ? "[x] " : "[ ] ") + "#" + std::to_string(t.id) + " " + t.title;
    if (t.due) line += " · due " + date_text(*t.due);
    return line;
}
std::string gmail_status(const View& v) {
    if (!v.inbox || !v.inbox->unread) return v.inbox_status;
    return "Gmail · " + std::to_string(*v.inbox->unread) + " unread";
}
std::string instagram_status(const View& v) {
    if (!v.instagram) return v.instagram_status;
    return instagram_summary(v.instagram->messages.size());
}
std::string message_text(const Message& m, const Config& c, const View& v) {
    std::string label;
    if (m.timestamp != 0) {
        const auto when = local_at(m.timestamp);
        label = (when.day == v.now.day ? time_text(when.minute, c.twelve_hour) : date_text(when.day)) + "  ";
    }
    return label + m.sender + ((c.previews && !m.preview.empty()) ? " · " + m.preview : "");
}
Elements metric_lines(const Config& c, const View& v, bool compact) {
    if (!c.system) return {quiet("System monitoring disabled")};
    const auto& m = v.metrics;
    const std::string link = m.network ? (*m.network ? "up" : "down") : "—";
    if (compact) return {quiet("CPU " + percent(m.cpu) + "   MEM " + percent(m.memory) +
        "   BAT " + percent(m.battery)), quiet("LINK " + link + "   BOARD " + memory_size(m.rss))};
    return {quiet("CPU       " + percent(m.cpu)), quiet("Memory    " + percent(m.memory)),
        quiet("Battery   " + percent(m.battery)), quiet("Network   " + link + " (local link)"),
        quiet("Board RSS " + memory_size(m.rss))};
}
Element side_panel(const Config& c, const View& v, int width, int height, Color accent) {
    Elements children;
    const int system_height = c.system ? 5 : 0;
    int available = height - system_height;
    if (c.notifications) {
        const int h = c.tasks ? std::max(4, available * 5 / 9) : available;
        Elements lines{quiet(gmail_status(v)), quiet(instagram_status(v))};
        const auto capacity = static_cast<std::size_t>(std::max(0, h - 3));
        const auto ig = v.instagram ? v.instagram->messages.size() : 0;
        for (std::size_t i = 0; i < std::max(ig, v.gmail_size()) && lines.size() < capacity; ++i) {
            if (i < ig) lines.push_back(quiet("IG · " + message_text(v.instagram->messages[i], c, v)));
            if (i < v.gmail_size() && lines.size() < capacity)
                lines.push_back(quiet(message_text(v.inbox->messages[i], c, v)));
        }
        children.push_back(frame(" Notifications", vbox(std::move(lines)), width, h, accent));
        available -= h;
    }
    if (c.tasks) {
        Elements lines;
        if (v.tasks.empty()) lines.push_back(quiet("No tasks for " + date_text(v.day)));
        else {
            const auto capacity = static_cast<std::size_t>(std::max(1, available - 3));
            for (std::size_t i = 0; i < std::min(v.tasks.size(), capacity); ++i)
                lines.push_back(quiet(task_text(v.tasks[i])));
        }
        children.push_back(frame(" Tasks · " + date_text(v.day), vbox(std::move(lines)), width, available, accent));
    }
    if (system_height) children.push_back(frame(" System", vbox(metric_lines(c, v, true)), width, system_height, accent));
    return vbox(std::move(children));
}

int list_start(int chosen, int height, std::size_t count) {
    return std::clamp(chosen - height + 1, 0, std::max(0, static_cast<int>(count) - height));
}
template<class Label>
void add_list(Elements& lines, const View& view, int visible, std::size_t count, Label label) {
    const int first = list_start(view.selection, visible, count);
    for (int i = first; i < static_cast<int>(count) && i < first + visible; ++i)
        lines.push_back(selected_line(label(static_cast<std::size_t>(i)), view.selection == i));
}
const std::vector<std::string>& help_lines() {
    static const std::vector<std::string> lines{
        "PLANNER",
        "←/→ dates  ↑/↓ time  PgUp/PgDn scroll  Home/End day edges  w toggles week",
        "j/k pick a block  n new  e/Enter edit  m move  r resize  d delete",
        "today · plan tomorrow · plan YYYY-MM-DD · plan week [date] · plan full · plan hours",
        "add 14:00 16:00 Physics · all-day Title · all-day YYYY-MM-DD Title",
        "edit ID START END Title · rename ID Title · category ID [name]",
        "move ID 15:00 · resize ID 18:00 · delete ID",
        "Use YYYY-MM-DD@HH:MM for overnight blocks. Use a date for all-day moves and exclusive ends.",
        "import \"calendar.ics\" · export \"calendar.ics\"",
        "",
        "SEARCH & MESSAGES",
        "search black holes · web latest C++ standards · open 3 · copy 3",
        "↑/↓ select  Enter open  c copy  history · history clear",
        "inbox · instagram · instagram refresh · sync · auth calendar · auth gmail",
        "",
        "TASKS & NOTES",
        "tasks [date] · task add Read chapter 5 · task add due YYYY-MM-DD Title",
        "task done ID · task delete ID",
        "notes · note new NAME · note append NAME Text · note show NAME · note edit NAME",
        "",
        "COMMANDS",
        "Tab completes a prefix. ↑/↓ recalls commands. Esc closes the command bar or returns to planner.",
        "settings · sys · clear · quit"};
    return lines;
}

Element page_content(const Config& c, const Paths& paths, const View& v, int cols, int height, int rows, Color accent) {
    Elements lines;
    const int simple = std::max(1, height - 3);
    std::string heading;
    switch (v.page) {
        case Page::search: {
            heading = " Search · " + v.query;
            if (v.browser_offer) {
                lines.push_back(selected_line("Open Google Search in the browser", true));
            } else if (v.results.empty()) {
                lines.push_back(quiet(v.busy ? "Searching…" : "No terminal results"));
            } else {
                const int card = search_card_rows(rows);
                const int count = std::max(1, simple / card);
                const int first = list_start(v.selection, count, v.results.size());
                for (int i = first; i < static_cast<int>(v.results.size()) && i < first + count; ++i) {
                    const auto& item = v.results[static_cast<std::size_t>(i)];
                    lines.push_back(selected_line(std::to_string(i + 1) + ". " + item.title + "  ·  " + item.domain,
                                                  v.selection == i));
                    if (card > 2) lines.push_back(quiet("    " + item.description));
                    if (card > 1) lines.push_back(quiet("    " + item.url));
                }
            }
            break;
        }
        case Page::inbox: {
            heading = " Notifications";
            if (simple >= 4) {
                lines.push_back(quiet(gmail_status(v)));
                lines.push_back(quiet(instagram_status(v)));
            }
            const int visible = simple - static_cast<int>(lines.size());
            add_list(lines, v, visible, v.inbox_size(), [&](std::size_t i) {
                if (const auto* message = v.inbox_message(i)) {
                    const std::string service = i < v.gmail_size() ? "Gmail · " : "Instagram · ";
                    return service + message_text(*message, c, v);
                }
                return std::string("Open Instagram Direct in browser");
            });
            break;
        }
        case Page::tasks:
            heading = " Tasks · " + date_text(v.day);
            if (v.tasks.empty()) lines.push_back(quiet("No tasks · task add Title"));
            else add_list(lines, v, simple, v.tasks.size(), [&](std::size_t i) { return task_text(v.tasks[i]); });
            break;
        case Page::notes:
            heading = " Notes";
            if (v.notes.empty()) lines.push_back(quiet("No notes · note new NAME"));
            else add_list(lines, v, simple, v.notes.size(), [&](std::size_t i) { return v.notes[i] + ".md"; });
            break;
        case Page::note:
        case Page::help: {
            heading = v.page == Page::help ? " Help" : " " + v.note_name + ".md";
            const auto& text_lines = v.page == Page::help ? help_lines() : v.note_lines;
            const int first = std::clamp(v.selection, 0, std::max(0, static_cast<int>(text_lines.size()) - simple));
            for (int i = first; i < static_cast<int>(text_lines.size()) && i < first + simple; ++i)
                lines.push_back(text(display_text(text_lines[static_cast<std::size_t>(i)])));
            if (lines.empty()) lines.push_back(quiet("Empty note · e to edit"));
            break;
        }
        case Page::system:
            heading = " System";
            lines = metric_lines(c, v, false);
            break;
        case Page::settings:
            heading = " Settings";
            lines = {quiet("Config  " + paths.config.string()), quiet("Data    " + paths.data.string()),
                     quiet("Search  " + c.search), quiet("Planner " + std::to_string(c.first_hour) + ":00–" +
                         std::to_string(c.last_hour) + ":00"), quiet("Scheduled sync " +
                         (c.sync_minutes ? std::to_string(c.sync_minutes) + " min" : "off")),
                     quiet("Edit config.toml and restart to apply changes.")};
            if (simple < static_cast<int>(lines.size())) {
                const int first = std::clamp(v.selection, 0, static_cast<int>(lines.size()) - simple);
                lines.erase(lines.begin(), lines.begin() + first);
            }
            break;
        case Page::history:
            heading = " Search history";
            if (v.history.empty()) lines.push_back(quiet(c.search_history ? "No saved queries" : "Search history disabled"));
            else add_list(lines, v, simple, v.history.size(), [&](std::size_t i) { return v.history[i]; });
            break;
        case Page::planner:
            break;
    }
    return frame(std::move(heading), vbox(std::move(lines)), cols, height, accent);
}

std::string controls(const Config& c, Page page) {
    auto key = [&](const char* name) -> const auto& { return c.keys.at(name); };
    switch (page) {
        case Page::planner:
            return key("help") + " help  " + key("search") + " search  " + key("inbox") + " inbox  " +
                key("tasks") + " tasks  " + key("notes") + " notes  " + key("system") + " sys  |  ←/→ date  ↑/↓ time  n new";
        case Page::search: return "↑/↓ select  Enter open  c copy  Esc planner";
        case Page::inbox: return "↑/↓ select  Enter open  Esc planner";
        case Page::tasks: return "↑/↓ select  Enter done  d delete  n new  Esc planner";
        case Page::notes: return "↑/↓ select  Enter view  e edit  n new  Esc planner";
        case Page::note: return "↑/↓ scroll  e edit  Esc planner";
        case Page::history: return "↑/↓ select  Enter search again  Esc planner";
        default: return "↑/↓ scroll  Esc planner";
    }
}
}

std::size_t View::gmail_size() const { return inbox ? inbox->messages.size() : 0; }
std::size_t View::inbox_size() const { return gmail_size() + (instagram ? instagram->messages.size() : 0) + 1; }
const Message* View::inbox_message(std::size_t index) const {
    const auto gmail = gmail_size();
    if (index < gmail) return &inbox->messages[index];
    index -= gmail;
    if (instagram && index < instagram->messages.size()) return &instagram->messages[index];
    return nullptr;
}

int visible_timeline_rows(int rows) {
    const int body = rows - (rows >= 13 ? 5 : 4);
    return std::max(1, body - 3 - (body > 6 ? 2 : 0) - (body >= 8 ? 1 : 0));
}
int search_card_rows(int rows) { return rows >= 13 ? 3 : rows >= 9 ? 2 : 1; }

ftxui::Element render_dashboard(const Config& c, const Paths& paths, const View& v,
                                ftxui::Element command, int cols, int rows) {
    using namespace ftxui;
    const auto fg = theme_color(c.foreground);
    const auto secondary = theme_color(c.secondary);
    const auto bg = theme_color(c.background);
    auto bottom = hbox({text(" " + c.keys.at("command") + " ") | bold, std::move(command) | flex});
    if (rows < 5 || cols < 14)
        return vbox({title(" BASIC BOARD"), filler(), bottom}) | color(fg) | bgcolor(bg);
    const bool show_controls = rows >= 13;
    const int body_height = rows - (show_controls ? 5 : 4);
    const std::string clock = date_text(v.now.day) + "  " + time_text(v.now.minute, c.twelve_hour) + " ";
    auto header = hbox({title(" BASIC BOARD"), filler(), cols >= 33 ? text(clock) : text(time_text(v.now.minute, c.twelve_hour))});
    Element body;
    if (v.page == Page::planner) {
        const bool side = !v.weekly && cols >= 78 && body_height >= 13 && (c.notifications || c.tasks || c.system);
        const int left = side ? cols * 3 / 5 : cols;
        body = planner(c, v, left, body_height, rows, fg);
        if (side) body = hbox({std::move(body), side_panel(c, v, cols - left, body_height, secondary)});
    } else {
        body = page_content(c, paths, v, cols, body_height, rows, fg);
    }
    Elements root{std::move(header), std::move(body)};
    if (show_controls) root.push_back(text(" " + controls(c, v.page)) | color(secondary));
    auto status = text(" " + display_text(v.status));
    if (v.error) status |= bold;
    root.push_back(status | color(v.error ? fg : secondary));
    root.push_back(separator() | color(secondary));
    root.push_back(std::move(bottom));
    return vbox(std::move(root)) | color(fg) | bgcolor(bg);
}
}

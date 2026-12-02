#pragma once
#include "config.h"
#include "google.h"
#include "storage.h"
#include "system.h"
#include <ftxui/dom/elements.hpp>

namespace board {
enum class Page { planner, search, inbox, tasks, notes, note, system, help, settings, history };
struct View {
    Page page = Page::planner;
    LocalNow now = local_now();
    Day day = now.day;
    bool weekly = false, full_hours = false;
    int offset = 0, selection = 0, selected_event = 0;
    std::vector<Event> events;
    std::vector<Task> tasks;
    std::vector<SearchResult> results;
    bool browser_offer = false;
    std::string query;
    std::optional<Inbox> inbox;
    std::string inbox_status;
    std::optional<Inbox> instagram;
    std::string instagram_status;
    std::vector<std::string> notes, note_lines, history;
    std::string note_name;
    Metrics metrics;
    std::string status;
    bool error = false, busy = false;

    std::size_t inbox_size() const;
    const Message* inbox_message(std::size_t index) const;
    std::size_t gmail_size() const;
};

int visible_timeline_rows(int terminal_rows);
int search_card_rows(int terminal_rows);
ftxui::Element render_dashboard(const Config& config, const Paths& paths, const View& view,
                                 ftxui::Element command, int cols, int rows);
}

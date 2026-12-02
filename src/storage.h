#pragma once
#include "config.h"
#include "planner.h"

struct sqlite3;

namespace board {
struct Task {
    int id;
    std::string title;
    Day day;
    std::optional<Day> due;
    bool done;
};

class Store {
public:
    explicit Store(const fs::path& path);
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    std::vector<Event> events(Day first, Day end) const;
    std::vector<Event> all_events() const;
    Event event(int id) const;
    int add_event(const Event& event);
    void edit_event(const Event& event);
    void remove_event(int id);
    void import_events(const std::vector<Event>& events);
    void replace_google_events(const std::vector<Event>& events);
    void clear_google_events();

    int add_task(std::string_view title, Day day, std::optional<Day> deadline);
    std::vector<Task> tasks(Day day) const;
    void finish_task(int id);
    void remove_task(int id);
    void remember_search(std::string_view query);
    std::vector<std::string> search_history() const;
    void clear_history();

private:
    sqlite3* db_ = nullptr;
    void exec(const char* sql);
    int save_event(const Event& event);
};

void create_private_dir(const fs::path& dir);
fs::path note_path(const fs::path& data, std::string_view name);
std::vector<std::string> list_notes(const fs::path& data);
void append_note(const fs::path& path, std::string_view line);
std::vector<std::string> read_note(const fs::path& path);
}

#pragma once
#include "commands.h"
#include "dashboard.h"

#include <atomic>
#include <ftxui/component/app.hpp>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace board {
class Board {
public:
    Board(Paths paths, Config config);
    ~Board();
    void run();

private:
    struct Reply {
        std::string status;
        bool error = false, browser_offer = false, clear_calendar = false, clear_inbox = false;
        std::optional<std::vector<SearchResult>> results;
        std::optional<std::vector<Event>> events;
        std::optional<Inbox> inbox;
        std::optional<std::string> inbox_status;
        std::optional<Inbox> instagram;
        std::optional<std::string> instagram_error;
    };
    using Job = std::function<Reply(const std::atomic_bool&)>;

    Paths paths_;
    Config config_;
    Store store_;
    Google google_;
    SystemMonitor monitor_;
    View view_;
    ftxui::App terminal_ = ftxui::App::Fullscreen();
    ftxui::Component input_;
    std::string command_, draft_;
    int cursor_ = 0, history_index_ = 0;
    bool typing_ = false;
    std::vector<std::string> commands_;
    std::mutex replies_mutex_;
    std::optional<Reply> reply_;
    std::atomic_bool stopping_ = false;
    std::mutex timer_mutex_;
    std::condition_variable timer_wake_;
    std::thread timer_, worker_;
    std::chrono::steady_clock::time_point next_system_, next_sync_, next_instagram_;
#ifndef _WIN32
    int wake_pipe_[2]{-1, -1};
#endif

    void start_timer();
    void stop_threads();
    void post_update();
    void run_terminal(const ftxui::Component& root);
    void tick();
    void launch(Job job);
    void collect();
    void sync(bool manual);
    Reply pull_google(const std::atomic_bool& stop, bool manual, std::optional<GoogleService> only = std::nullopt);
    bool instagram_configured() const;
    bool instagram_scheduled() const;
    void refresh_instagram(bool manual);
    void pull_instagram(Reply& reply, const std::atomic_bool& stop, bool manual) const;
    void set_status(std::string message, bool error = false);
    void set_page(Page page);
    void refresh();
    void center_timeline();
    void pick_date(Day day);
    int first_minute() const;
    int last_minute() const;
    void scroll_timeline(int change);
    void pick_event(int direction);
    void event_shortcut(char key);
    void show_command(std::string preset = {});
    void assign_command(std::string value);
    void submit();
    void execute(const Words& words);
    void planner_command(const Words& words);
    void task_command(const Words& words);
    void note_command(const Words& words);
    void edit_note(std::string_view name);
    void show_note(std::string_view name);
    void start_search(std::string query);
    void result_action(bool copy, std::optional<int> number = std::nullopt);
    bool on_event(ftxui::Event event);
    bool command_event(ftxui::Event event);
    bool page_event(ftxui::Event event);
};
}

#include "app.h"
#include "ical.h"
#include "platform.h"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <ftxui/component/component.hpp>
#include <ftxui/component/event.hpp>
#include <ftxui/component/loop.hpp>
#include <ftxui/screen/terminal.hpp>
#include <stdexcept>
#include <utility>
#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#endif

namespace board {
namespace {
using namespace std::chrono;
using Key = ftxui::Event;
void arity(const Words& words, std::size_t min, std::size_t max, const char* usage) {
    if (words.size() < min || words.size() > max) throw std::runtime_error(usage);
}
Day named_date(std::string_view word, Day today) {
    if (word == "today") return today;
    if (word == "tomorrow") return today + days(1);
    if (word == "yesterday") return today - days(1);
    return parse_day(word);
}
Stamp scheduled_time(std::string_view word, Day base, bool end = false) {
    const auto delim = word.find('@');
    if (delim != word.npos) {
        base = parse_day(word.substr(0, delim));
        word.remove_prefix(delim + 1);
    }
    return at(base, parse_time(word, end));
}
std::string command_time(Stamp stamp, Day base, bool allow_midnight) {
    if (allow_midnight && stamp == at(base + days(1))) return "24:00";
    const auto day = day_of(stamp);
    return (day == base ? "" : date_text(day) + "@") + time_text(minute_of(stamp));
}
bool date_word(std::string_view word) {
    return word == "today" || word == "tomorrow" || word == "yesterday" ||
        (word.size() == 10 && word[4] == '-' && word[7] == '-');
}
GoogleService service_for(std::string_view word) {
    if (word == "calendar") return GoogleService::calendar;
    if (word == "gmail") return GoogleService::gmail;
    throw std::runtime_error("choose calendar or gmail");
}
bool is_key(const Key& event, const std::string& key) {
    if (key.size() == 1) return event.is_character() && event.character() == key;
    static const std::array keys{Key::F1, Key::F2, Key::F3, Key::F4, Key::F5, Key::F6,
        Key::F7, Key::F8, Key::F9, Key::F10, Key::F11, Key::F12};
    return event == keys[static_cast<std::size_t>(std::stoi(key.substr(1)) - 1)];
}
bool letter(const Key& event, char key) {
    return event.is_character() && event.character().size() == 1 && event.character().front() == key;
}
}

Board::Board(Paths paths, Config config)
    : paths_(std::move(paths)), config_(std::move(config)), store_(paths_.data / "board.sqlite3"),
      google_(config_, paths_) {
    view_.inbox_status = google_.configured() ? "Gmail · sync or auth gmail" : "Gmail is unconfigured";
    view_.instagram_status = instagram_configured() ? "Instagram · waiting for phone alerts" : "Instagram · browser";
    view_.status = config_.keys.at("command") + " command  ·  " + config_.keys.at("help") + " help";
    ftxui::InputOption options;
    options.multiline = false;
    options.cursor_position = &cursor_;
    options.transform = [](ftxui::InputState state) { return state.element; };
    input_ = ftxui::Input(&command_, "enter command", options);
    terminal_.TrackMouse(false);
    terminal_.ForceHandleCtrlC(false);
    if (config_.system) view_.metrics = monitor_.sample();
    next_system_ = steady_clock::now() + seconds(2);
    next_sync_ = next_system_;
    next_instagram_ = next_system_;
    refresh();
    center_timeline();
}
Board::~Board() {
    stop_threads();
#ifndef _WIN32
    for (const int fd : wake_pipe_) if (fd >= 0) close(fd);
#endif
}

void Board::run() {
    using namespace ftxui;
    auto renderer = Renderer(input_, [this] {
        const auto size = Terminal::Size();
        auto prompt = typing_ ? input_->Render() : text("command or search  ·  " + config_.keys.at("command")) | dim;
        return render_dashboard(config_, paths_, view_, std::move(prompt), size.dimx, size.dimy);
    });
    auto root = CatchEvent(renderer, [this](Key event) {
        try {
            return on_event(event);
        } catch (const std::exception& error) {
            set_status(error.what(), true);
            return true;
        }
    });
    run_terminal(root);
    stop_threads();
}

void Board::run_terminal(const ftxui::Component& root) {
#ifdef _WIN32
    start_timer();
    terminal_.Loop(root);
#else
    if (pipe(wake_pipe_) != 0) throw std::runtime_error("could not create the terminal wake pipe");
    for (const int fd : wake_pipe_) {
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) == -1 || fcntl(fd, F_SETFL, O_NONBLOCK) == -1)
            throw std::runtime_error("could not configure the terminal wake pipe");
    }
    start_timer();
    ftxui::Loop loop(&terminal_, root);
    loop.RunOnce();
    int timeout = 1000;
    while (!loop.HasQuitted()) {
        pollfd wait[]{{STDIN_FILENO, POLLIN, 0}, {wake_pipe_[0], POLLIN, 0}};
        if (poll(wait, 2, timeout) < 0 && errno != EINTR)
            throw std::runtime_error("could not wait for terminal input");
        if (wait[0].revents & (POLLHUP | POLLERR | POLLNVAL)) terminal_.Exit();
        if (wait[1].revents & POLLIN) {
            std::array<char, 128> bytes{};
            while (read(wake_pipe_[0], bytes.data(), bytes.size()) > 0) {}
        }
        loop.RunOnce();
        // FTXUI uses a short timeout to distinguish Escape from an escape sequence.
        timeout = (wait[0].revents & POLLIN) ? 60 : 1000;
    }
#endif
}

void Board::post_update() {
    terminal_.PostEvent(Key::Custom);
#ifndef _WIN32
    const char byte = '\0';
    const auto written = write(wake_pipe_[1], &byte, sizeof byte);
    (void)written;
#endif
}

void Board::stop_threads() {
    {
        const std::lock_guard lock(timer_mutex_);
        stopping_.store(true);
    }
    timer_wake_.notify_one();
    if (timer_.joinable()) timer_.join();
    if (worker_.joinable()) worker_.join();
}

void Board::start_timer() {
    const auto initial_system = next_system_;
    const auto initial_sync = next_sync_;
    const auto initial_instagram = next_instagram_;
    timer_ = std::thread([this, initial_system, initial_sync, initial_instagram] {
        std::unique_lock lock(timer_mutex_);
        auto tick_system = config_.system ? initial_system : steady_clock::time_point::max();
        const bool sync_enabled = config_.sync_minutes && !config_.google_client.empty();
        auto tick_sync = sync_enabled ? initial_sync : steady_clock::time_point::max();
        auto tick_instagram = instagram_scheduled() ? initial_instagram : steady_clock::time_point::max();
        auto minute = floor<minutes>(system_clock::now()) + minutes(1);
        while (!stopping_.load()) {
            const auto clock_delay = std::max(system_clock::duration::zero(), minute - system_clock::now());
            const auto tick_clock = steady_clock::now() + duration_cast<steady_clock::duration>(clock_delay);
            const auto next = std::min({tick_clock, tick_system, tick_sync, tick_instagram});
            if (timer_wake_.wait_until(lock, next, [this] { return stopping_.load(); })) break;
            const auto now = steady_clock::now();
            while (now >= tick_system) tick_system += seconds(config_.system_seconds);
            while (now >= tick_sync) tick_sync += minutes(config_.sync_minutes);
            while (now >= tick_instagram) tick_instagram += seconds(config_.instagram_refresh_seconds);
            minute = floor<minutes>(system_clock::now()) + minutes(1);
            post_update();
        }
    });
}
void Board::tick() {
    collect();
    const auto now = steady_clock::now();
    view_.now = local_now();
    if (config_.system && now >= next_system_) {
        view_.metrics = monitor_.sample();
        do { next_system_ += seconds(config_.system_seconds); } while (next_system_ <= now);
    }
    if (config_.sync_minutes && google_.configured() && now >= next_sync_) {
        do { next_sync_ += minutes(config_.sync_minutes); } while (next_sync_ <= now);
        if (!view_.busy) sync(false);
    }
    if (instagram_scheduled() && now >= next_instagram_) {
        do { next_instagram_ += seconds(config_.instagram_refresh_seconds); } while (next_instagram_ <= now);
        if (!view_.busy) refresh_instagram(false);
    }
    reap_processes();
}
void Board::launch(Job job) {
    if (view_.busy) throw std::runtime_error("another operation is running");
    if (worker_.joinable()) worker_.join();
    worker_ = std::thread([this, job = std::move(job)] {
        Reply reply;
        try { reply = job(stopping_); }
        catch (const std::exception& e) { reply.status = e.what(); reply.error = true; }
        if (stopping_.load()) return;
        {
            std::lock_guard lock(replies_mutex_);
            reply_ = std::move(reply);
        }
        post_update();
    });
    view_.busy = true;
}
void Board::collect() {
    std::optional<Reply> reply;
    {
        std::lock_guard lock(replies_mutex_);
        reply.swap(reply_);
    }
    if (!reply) return;
    view_.busy = false;
    if (reply->results) view_.results = std::move(*reply->results);
    if (reply->browser_offer) view_.browser_offer = true;
    if (reply->inbox) view_.inbox = std::move(reply->inbox);
    if (reply->clear_inbox) view_.inbox.reset();
    if (reply->inbox_status) view_.inbox_status = std::move(*reply->inbox_status);
    if (reply->instagram) view_.instagram = std::move(reply->instagram);
    if (reply->instagram_error) {
        view_.instagram.reset();
        view_.instagram_status = std::move(*reply->instagram_error);
    }
    if (view_.page == Page::inbox)
        view_.selection = std::min(view_.selection, static_cast<int>(view_.inbox_size()) - 1);
    if (reply->status.size()) set_status(std::move(reply->status), reply->error);
    if (reply->clear_calendar || reply->events) {
        if (reply->clear_calendar) store_.clear_google_events();
        else store_.replace_google_events(*reply->events);
        refresh();
    }
}
Board::Reply Board::pull_google(const std::atomic_bool& stop, bool manual, std::optional<GoogleService> only) {
    Reply out;
    auto report = [&](std::string message, bool error = false) {
        if (!out.status.empty()) out.status += " · ";
        out.status += std::move(message);
        out.error = out.error || error;
    };
    const auto can_use = [&](GoogleService service) { return !only || *only == service; };
    const bool use_calendar = can_use(GoogleService::calendar) && google_.connected(GoogleService::calendar);
    const bool use_gmail = can_use(GoogleService::gmail) && (manual || config_.notifications) && google_.connected(GoogleService::gmail);
    if (use_calendar) {
        try {
            const auto day = local_now().day;
            out.events = google_.calendar(day - days(7), day + days(46), stop);
            report("Calendar · " + std::to_string(out.events->size()) + " events");
        } catch (const std::exception& e) { report(e.what(), true); }
    }
    if (use_gmail && !stop.load()) {
        try {
            auto provider = Gmail(google_, config_.previews);
            out.inbox = provider.fetch(stop);
            report("Gmail · " + std::to_string(*out.inbox->unread) + " unread");
        } catch (const std::exception& e) {
            out.inbox_status = "Gmail sync failed";
            out.clear_inbox = true;
            report(e.what(), true);
        }
    }
    if (!use_calendar && !use_gmail && manual) report("No Google account connected · auth calendar or auth gmail", true);
    return out;
}
void Board::sync(bool manual) {
    const bool mirror = manual && instagram_configured();
    if (!mirror && !google_.configured()) throw std::runtime_error("configure Google or Instagram phone mirroring first");
    launch([this, manual, mirror](const std::atomic_bool& stop) {
        auto reply = google_.configured() ? pull_google(stop, manual) : Reply{};
        if (mirror && !stop.load()) pull_instagram(reply, stop, manual);
        return reply;
    });
    if (manual) set_status("Syncing connected services…");
}

bool Board::instagram_configured() const {
    return Instagram::supported() && !config_.instagram_device.empty();
}
bool Board::instagram_scheduled() const {
    return instagram_configured() && config_.notifications && config_.instagram_refresh_seconds > 0;
}
void Board::pull_instagram(Reply& reply, const std::atomic_bool& stop, bool manual) const {
    std::string status;
    try {
        Instagram provider(config_.instagram_device, config_.previews);
        reply.instagram = provider.fetch(stop);
        status = instagram_summary(reply.instagram->messages.size());
    } catch (const std::exception& e) {
        status = e.what();
        reply.instagram_error = "Instagram · " + status;
        if (manual) reply.error = true;
    }
    if (manual) reply.status += (reply.status.empty() ? "" : " · ") + status;
}
void Board::refresh_instagram(bool manual) {
    if (!Instagram::supported()) throw std::runtime_error("phone mirroring is available in the Linux build");
    if (!instagram_configured()) throw std::runtime_error("set instagram.device for KDE Connect mirroring");
    launch([this, manual](const std::atomic_bool& stop) {
        Reply reply;
        pull_instagram(reply, stop, manual);
        return reply;
    });
    if (manual) set_status("Reading paired phone notifications…");
}

void Board::set_status(std::string message, bool error) {
    view_.status = std::move(message);
    view_.error = error;
}
void Board::set_page(Page page) {
    view_.page = page;
    view_.selection = 0;
    if (page == Page::inbox && instagram_configured() && !view_.busy) refresh_instagram(false);
    if (page == Page::notes) view_.notes = list_notes(paths_.data);
    if (page == Page::history) view_.history = config_.search_history ? store_.search_history() : std::vector<std::string>{};
}
void Board::refresh() {
    const auto view_first = view_.weekly ? week_start(view_.day) : view_.day;
    view_.events = store_.events(view_first, view_first + days(view_.weekly ? 7 : 1));
    view_.tasks = store_.tasks(view_.day);
    if (std::ranges::find(view_.events, view_.selected_event, &board::Event::id) == view_.events.end())
        view_.selected_event = 0;
}
int Board::first_minute() const { return view_.full_hours ? 0 : config_.first_hour * 60; }
int Board::last_minute() const { return view_.full_hours ? day_minutes : config_.last_hour * 60; }
void Board::center_timeline() {
    view_.offset = 0;
    if (view_.day == view_.now.day || (view_.weekly && week_start(view_.day) == week_start(view_.now.day)))
        scroll_timeline((view_.now.minute - first_minute()) / slot_minutes -
            visible_timeline_rows(ftxui::Terminal::Size().dimy) / 3);
}
void Board::pick_date(Day day) {
    const auto min = Day(year(1) / January / 1), max = Day(year(9999) / December / 31);
    if (day < min || day > max) throw std::runtime_error("date outside supported range");
    if (day != view_.day) {
        view_.day = day;
        view_.selected_event = 0;
        view_.selection = 0;
        refresh();
    }
}
void Board::scroll_timeline(int change) {
    const int page_rows = visible_timeline_rows(ftxui::Terminal::Size().dimy);
    const int max_offset = std::max(0, (last_minute() - first_minute()) / slot_minutes - page_rows);
    view_.offset = std::clamp(std::min(view_.offset, max_offset) + change, 0, max_offset);
}
void Board::pick_event(int direction) {
    if (view_.events.empty()) { set_status("No blocks on this " + std::string(view_.weekly ? "week" : "day")); return; }
    const auto found = std::ranges::find(view_.events, view_.selected_event, &board::Event::id);
    int index = found == view_.events.end() ? (direction > 0 ? 0 : static_cast<int>(view_.events.size()) - 1)
                                           : static_cast<int>(found - view_.events.begin()) + direction;
    index = std::clamp(index, 0, static_cast<int>(view_.events.size()) - 1);
    const auto e = view_.events[static_cast<std::size_t>(index)];
    if (view_.weekly && (e.start >= at(view_.day + days(1)) || e.end <= at(view_.day)))
        pick_date(std::max(day_of(e.start), week_start(view_.day)));
    view_.selected_event = e.id;
    if (e.all_day) return;
    const int slot = (minute_of(std::max(e.start, at(view_.day))) - first_minute()) / slot_minutes;
    const int visible = visible_timeline_rows(ftxui::Terminal::Size().dimy);
    if (slot < view_.offset || slot >= view_.offset + visible) {
        view_.offset = 0;
        scroll_timeline(std::max(0, slot - 1));
    }
}
void Board::event_shortcut(char key) {
    if (!view_.selected_event) throw std::runtime_error("use j or k to select a block");
    const auto e = store_.event(view_.selected_event);
    if (e.source == "google") throw std::runtime_error("edit connected events in Google Calendar");
    const auto id = std::to_string(e.id);
    if (key == 'e') {
        if (e.all_day) show_command("rename " + id + " " + quote_word(e.title));
        else {
            const auto base = day_of(e.start);
            // Imported times can be off-grid. Renaming does not round them.
            if (minute_of(e.start) % slot_minutes || minute_of(e.end) % slot_minutes) {
                show_command("rename " + id + " " + quote_word(e.title));
                return;
            }
            show_command("edit " + id + " " + command_time(e.start, base, false) + " " +
                command_time(e.end, base, true) + " " + quote_word(e.title));
        }
    } else if (key == 'm') show_command("move " + id + " ");
    else if (key == 'r') show_command("resize " + id + " ");
    else if (key == 'd') show_command("delete " + id);
}
void Board::assign_command(std::string value) {
    command_ = std::move(value);
    cursor_ = static_cast<int>(command_.size());
}
void Board::show_command(std::string preset) {
    assign_command(std::move(preset));
    history_index_ = static_cast<int>(commands_.size());
    typing_ = true;
    input_->TakeFocus();
}
void Board::submit() {
    auto command = trim(command_);
    typing_ = false;
    assign_command({});
    if (command.empty()) return;
    if (commands_.empty() || commands_.back() != command) commands_.push_back(command);
    if (commands_.size() > 100) commands_.erase(commands_.begin());
    set_status({});
    execute(split_command(command));
}

void Board::planner_command(const Words& words) {
    const auto& verb = words[0];
    if (verb == "today" || verb == "plan") {
        arity(words, 1, verb == "today" ? 1 : 3, "plan [date|week [date]|full|hours]");
        auto target = view_.day;
        auto weekly = view_.weekly;
        if (verb == "today") {
            weekly = false;
            target = view_.now.day;
        } else if (words.size() > 1) {
            const auto& mode = words[1];
            if (mode == "week") {
                weekly = true;
                if (words.size() == 3) target = named_date(words[2], view_.now.day);
            } else {
                arity(words, 2, 2, "plan [date|week [date]|full|hours]");
                if (mode == "full" || mode == "hours") {
                    view_.full_hours = mode == "full";
                } else if (mode == "next" || mode == "prev") {
                    const int step = (view_.weekly ? 7 : 1) * (mode == "next" ? 1 : -1);
                    target = view_.day + days(step);
                } else {
                    weekly = false;
                    if (mode != "day") target = named_date(mode, view_.now.day);
                }
            }
        }
        const auto was_weekly = view_.weekly;
        view_.weekly = weekly;
        try {
            if (target != view_.day) pick_date(target);
            else if (was_weekly != weekly) refresh();
        } catch (...) {
            view_.weekly = was_weekly;
            throw;
        }
        center_timeline();
        set_page(Page::planner);
        return;
    }
    if (verb == "import" || verb == "export") {
        arity(words, 2, 2, "import|export FILE.ics (quote paths with spaces)");
        const auto path = fs::path(std::u8string(words[1].begin(), words[1].end()));
        if (verb == "import") {
            const auto file = import_calendar(path);
            store_.import_events(file.events);
            refresh();
            auto summary = "Imported " + std::to_string(file.events.size()) + " calendar blocks";
            if (!file.skipped.empty())
                summary += " · skipped " + std::to_string(file.skipped.size()) + " (" + file.skipped.front() + ")";
            set_status(std::move(summary));
        } else {
            const auto events = store_.all_events();
            export_calendar(path, events);
            set_status("Exported " + std::to_string(events.size()) + " calendar blocks");
        }
        return;
    }
    if (verb == "add" || verb == "all-day") {
        const bool all_day = verb == "all-day";
        arity(words, all_day ? 2 : 4, 8192, "add START END Title | all-day [DATE] Title");
        board::Event e;
        if (all_day) {
            const bool dated = words.size() > 2 && date_word(words[1]);
            const auto day = dated ? named_date(words[1], view_.now.day) : view_.day;
            e.start = at(day); e.end = at(day + days(1)); e.all_day = true;
            e.title = join_words(words, dated ? 2 : 1);
        } else {
            e.start = scheduled_time(words[1], view_.day);
            e.end = scheduled_time(words[2], day_of(e.start), true);
            e.title = join_words(words, 3);
        }
        const int id = store_.add_event(e);
        pick_date(day_of(e.start));
        refresh();
        view_.selected_event = id;
        if (!all_day && e.start >= at(view_.day, first_minute()) && e.start < at(view_.day, last_minute())) {
            view_.offset = 0;
            scroll_timeline((minute_of(e.start) - first_minute()) / slot_minutes - 2);
        }
        set_page(Page::planner);
        set_status("Added block #" + std::to_string(id));
        return;
    }
    arity(words, 2, 8192, "event command needs a block number");
    const int id = positive_id(words[1]);
    auto e = store_.event(id);
    if (e.source == "google") throw std::runtime_error("edit connected events in Google Calendar");
    const auto day = day_of(e.start);
    if (verb == "delete") {
        arity(words, 2, 2, "delete ID");
        store_.remove_event(id);
        set_status("Deleted block #" + std::to_string(id));
    } else {
        if (verb == "move" || verb == "resize") {
            arity(words, 3, 3, "move|resize ID TIME (or DATE for all-day blocks)");
            const auto moment = e.all_day ? at(named_date(words[2], view_.now.day)) :
                scheduled_time(words[2], day, verb == "resize");
            if (verb == "move") { e.end += moment - e.start; e.start = moment; }
            else e.end = moment;
        } else if (verb == "edit") {
            arity(words, 5, 8192, "edit ID START END Title");
            if (e.all_day) throw std::runtime_error("use rename, move and resize for all-day blocks");
            e.start = scheduled_time(words[2], day);
            e.end = scheduled_time(words[3], day_of(e.start), true);
            e.title = join_words(words, 4);
        } else if (verb == "rename") {
            arity(words, 3, 8192, "rename ID Title");
            e.title = join_words(words, 2);
        } else if (verb == "category") {
            e.category = join_words(words, 2);
        }
        store_.edit_event(e);
        pick_date(day_of(e.start));
        if (!e.all_day) {
            const auto row = (minute_of(e.start) - first_minute()) / slot_minutes;
            if (row < view_.offset || row >= view_.offset + visible_timeline_rows(ftxui::Terminal::Size().dimy)) {
                view_.offset = 0;
                scroll_timeline(row - 1);
            }
        }
        view_.selected_event = id;
        set_status("Updated block #" + std::to_string(id));
    }
    refresh();
    set_page(Page::planner);
}

void Board::task_command(const Words& words) {
    if (words[0] == "tasks") {
        arity(words, 1, 2, "tasks [date]");
        if (words.size() == 2) pick_date(named_date(words[1], view_.now.day));
        set_page(Page::tasks);
        return;
    }
    arity(words, 3, 8192, "task add Title | task done ID | task delete ID");
    if (words[1] == "add") {
        auto day = view_.day;
        std::optional<Day> due;
        std::size_t first = 2;
        while (first + 2 < words.size() && (words[first] == "due" || words[first] == "on")) {
            if (!date_word(words[first + 1])) break;
            const auto date = named_date(words[first + 1], view_.now.day);
            if (words[first] == "due") due = date;
            else day = date;
            first += 2;
        }
        const int id = store_.add_task(join_words(words, first), day, due);
        pick_date(day);
        set_status("Added task #" + std::to_string(id));
    } else {
        arity(words, 3, 3, "task done|delete ID");
        const int id = positive_id(words[2]);
        if (words[1] == "done") { store_.finish_task(id); set_status("Completed task #" + std::to_string(id)); }
        else if (words[1] == "delete") { store_.remove_task(id); set_status("Deleted task #" + std::to_string(id)); }
        else throw std::runtime_error("task add, done or delete");
    }
    refresh();
    set_page(Page::tasks);
}
void Board::show_note(std::string_view name) {
    const auto path = note_path(paths_.data, name);
    auto lines = read_note(path);
    view_.note_name = path.stem().string();
    view_.note_lines = std::move(lines);
    set_page(Page::note);
}
void Board::edit_note(std::string_view name) {
    const auto path = note_path(paths_.data, name);
    if (!fs::is_regular_file(path)) throw std::runtime_error("create the note with note new first");
    int result = -1;
    std::string error;
    terminal_.WithRestoredIO([&] {
        try { result = run_editor(config_, path); }
        catch (const std::exception& e) { error = e.what(); }
    })();
    show_note(name);
    if (result) throw std::runtime_error(error.empty() ? "editor did not exit successfully · use note append or set general.editor" : error);
}
void Board::note_command(const Words& words) {
    if (words[0] == "notes" || (words.size() == 2 && words[1] == "list")) {
        arity(words, words[0] == "notes" ? 1 : 2, words[0] == "notes" ? 1 : 2, "notes | note list");
        set_page(Page::notes);
        return;
    }
    if (words.size() == 2 && words[1] == "new") { show_command("note new "); return; }
    arity(words, 3, 8192, "note new|show|edit|append NAME [Text]");
    const auto& name = words[2];
    if (words[1] == "append") {
        arity(words, 4, 8192, "note append NAME Text");
        append_note(note_path(paths_.data, name), join_words(words, 3));
        show_note(name);
        return;
    }
    arity(words, 3, 3, "note new|show|edit NAME");
    if (words[1] == "new") {
        const auto path = note_path(paths_.data, name);
        if (fs::exists(path)) throw std::runtime_error("note already exists · use note edit");
        append_note(path, {});
        show_note(name);
        set_status("Created note · e to edit");
    } else if (words[1] == "show") show_note(name);
    else if (words[1] == "edit") edit_note(name);
    else throw std::runtime_error("note new, list, show, edit or append");
}

void Board::start_search(std::string query) {
    if (trim(query).empty() || query.size() > 400) throw std::runtime_error("provide a query up to 400 bytes");
    if (view_.busy && config_.search != "browser") throw std::runtime_error("another network operation is running");
    if (config_.search_history) store_.remember_search(query);
    view_.query = query;
    view_.results.clear();
    view_.browser_offer = config_.search == "browser";
    set_page(Page::search);
    if (view_.browser_offer) {
        set_status("Browser fallback · Enter opens Google Search");
        return;
    }
    launch([this, query = std::move(query)](const std::atomic_bool& stop) {
        Reply reply;
        try {
            reply.results = search_web(config_, query, stop);
            reply.status = std::to_string(reply.results->size()) + " results";
        } catch (const std::exception& e) {
            reply.status = std::string(e.what()) + " · Enter for browser fallback";
            reply.browser_offer = true;
            reply.error = true;
        }
        return reply;
    });
    set_status("Searching " + config_.search + "…");
}
void Board::result_action(bool copy, std::optional<int> number) {
    const int index = number ? *number - 1 : view_.selection;
    std::string url;
    if (view_.page == Page::inbox) {
        if (index < 0 || index >= static_cast<int>(view_.inbox_size()))
            throw std::runtime_error("no notification at this number");
        const auto* message = view_.inbox_message(static_cast<std::size_t>(index));
        url = message ? message->url : std::string(instagram_direct);
    } else if (view_.browser_offer && index == 0) {
        url = google_search_url(view_.query);
    } else if (index >= 0 && index < static_cast<int>(view_.results.size())) {
        url = view_.results[static_cast<std::size_t>(index)].url;
    } else {
        throw std::runtime_error("no search result at this number");
    }
    if (copy) {
        if (!copy_text(url)) throw std::runtime_error("clipboard unavailable · " + url);
        set_status("Copied URL");
    } else {
        if (!open_url(config_, paths_, url, url != instagram_direct)) throw std::runtime_error("could not open a browser · " + url);
        set_status("Opening in browser");
    }
}

void Board::execute(const Words& words) {
    if (words.empty()) return;
    const auto& verb = words[0];
    static const std::array<std::string_view, 13> planning{"plan", "today", "add", "all-day", "edit",
        "delete", "move", "resize", "rename", "category", "import", "export", "week"};
    if (verb == "week") { planner_command({"plan", "week"}); return; }
    if (std::ranges::find(planning, verb) != planning.end()) { planner_command(words); return; }
    if (verb == "tasks" || verb == "task") { task_command(words); return; }
    if (verb == "notes" || verb == "note") { note_command(words); return; }
    if (verb == "search" || verb == "web") { start_search(join_words(words, 1)); return; }
    if (verb == "open" || verb == "copy") {
        arity(words, 2, 2, "open|copy RESULT");
        result_action(verb == "copy", positive_id(words[1]));
        return;
    }
    if (verb == "instagram") {
        arity(words, 1, 2, "instagram [refresh]");
        if (words.size() == 1) {
            if (!open_url(config_, paths_, instagram_direct, false))
                throw std::runtime_error("could not open Instagram Direct · " + std::string(instagram_direct));
            set_status("Opening Instagram Direct");
        } else if (words[1] == "refresh") refresh_instagram(true);
        else throw std::runtime_error("instagram [refresh]");
        return;
    }
    if (verb == "auth") {
        arity(words, 2, 3, "auth calendar|gmail | auth forget calendar|gmail");
        const bool forget = words[1] == "forget";
        if (words.size() != (forget ? 3u : 2u)) throw std::runtime_error("auth [forget] calendar|gmail");
        const auto service = service_for(words[forget ? 2 : 1]);
        launch([this, service, forget](const std::atomic_bool& stop) {
            if (forget) {
                google_.forget(service);
                Reply reply;
                reply.status = "Removed the local Google credential";
                if (service == GoogleService::calendar) reply.clear_calendar = true;
                else { reply.clear_inbox = true; reply.inbox_status = "Gmail disconnected"; }
                return reply;
            }
            google_.authorize(service, stop);
            auto reply = pull_google(stop, true, service);
            reply.status = "Google authorized" + (reply.status.empty() ? "" : " · " + reply.status);
            return reply;
        });
        set_status(forget ? "Removing credential…" : "Continue Google authorization in the browser");
        return;
    }
    if (verb == "history") {
        arity(words, 1, 2, "history [clear]");
        if (words.size() == 2) {
            if (words[1] != "clear") throw std::runtime_error("history [clear]");
            store_.clear_history();
            set_status("Search history cleared");
        }
        set_page(Page::history);
        return;
    }
    arity(words, 1, 1, "unexpected arguments");
    if (verb == "help") set_page(Page::help);
    else if (verb == "inbox") set_page(Page::inbox);
    else if (verb == "sys") set_page(Page::system);
    else if (verb == "settings") set_page(Page::settings);
    else if (verb == "sync") sync(true);
    else if (verb == "clear") set_status({});
    else if (verb == "quit" || verb == "exit") terminal_.Exit();
    else throw std::runtime_error("unknown command '" + verb + "' · see help");
}

bool Board::command_event(Key event) {
    if (event == Key::Escape) { typing_ = false; return true; }
    if (event == Key::Return) { submit(); return true; }
    if (event == Key::Tab) { assign_command(complete_command(command_)); return true; }
    if (event == Key::ArrowUp || event == Key::ArrowDown) {
        const int end = static_cast<int>(commands_.size());
        if (history_index_ == end) draft_ = command_;
        history_index_ = std::clamp(history_index_ + (event == Key::ArrowUp ? -1 : 1), 0, end);
        assign_command(history_index_ == end ? draft_ : commands_[static_cast<std::size_t>(history_index_)]);
        return true;
    }
    if (event.is_character() && command_.size() + event.character().size() > 8192) return true;
    return false;
}
bool Board::on_event(Key event) {
    if (event == Key::Custom) { tick(); return true; }
    if (event == Key::CtrlC) { terminal_.Exit(); return true; }
    if (typing_) return command_event(event);
    if (is_key(event, config_.keys.at("command"))) { show_command(); return true; }
    if (is_key(event, config_.keys.at("search"))) { show_command("search "); return true; }
    static const std::array panels{
        std::pair{"help", Page::help}, std::pair{"planner", Page::planner}, std::pair{"inbox", Page::inbox},
        std::pair{"tasks", Page::tasks}, std::pair{"notes", Page::notes}, std::pair{"system", Page::system}};
    for (const auto& [key, page] : panels) {
        if (is_key(event, config_.keys.at(key))) { set_page(page); return true; }
    }
    if (event == Key::Escape) { set_page(Page::planner); return true; }
    if (letter(event, 'q')) { terminal_.Exit(); return true; }
    return page_event(event);
}

bool Board::page_event(Key event) {
    const int scroll_rows = visible_timeline_rows(ftxui::Terminal::Size().dimy);
    if (view_.page == Page::planner) {
        if (event == Key::ArrowLeft || event == Key::ArrowRight || letter(event, 'h') || letter(event, 'l')) {
            const int change = event == Key::ArrowLeft || letter(event, 'h') ? -1 : 1;
            pick_date(view_.day + days(change));
        } else if (event == Key::ArrowUp) scroll_timeline(-1);
        else if (event == Key::ArrowDown) scroll_timeline(1);
        else if (event == Key::PageUp) scroll_timeline(-scroll_rows);
        else if (event == Key::PageDown) scroll_timeline(scroll_rows);
        else if (event == Key::Home) view_.offset = 0;
        else if (event == Key::End) scroll_timeline(96);
        else if (letter(event, 'w')) { view_.weekly = !view_.weekly; refresh(); }
        else if (letter(event, 'j') || letter(event, 'k')) pick_event(letter(event, 'j') ? 1 : -1);
        else if (letter(event, 'n')) {
            scroll_timeline(0);
            const int start = std::max(first_minute(), std::min(last_minute() - slot_minutes,
                first_minute() + std::clamp(view_.offset, 0, (last_minute() - first_minute()) / slot_minutes - 1) * slot_minutes));
            show_command("add " + time_text(start) + " " + time_text(std::min(start + 60, last_minute())) + " ");
        } else if (event == Key::Return || letter(event, 'e')) event_shortcut('e');
        else if (letter(event, 'm') || letter(event, 'r') || letter(event, 'd')) event_shortcut(event.character().front());
        else return false;
        return true;
    }
    if (letter(event, 'n') && view_.page == Page::tasks) { show_command("task add "); return true; }
    if (letter(event, 'n') && view_.page == Page::notes) { show_command("note new "); return true; }

    int count = 0;
    switch (view_.page) {
        case Page::search: count = static_cast<int>(view_.results.size()) + static_cast<int>(view_.browser_offer); break;
        case Page::inbox: count = static_cast<int>(view_.inbox_size()); break;
        case Page::tasks: count = static_cast<int>(view_.tasks.size()); break;
        case Page::notes: count = static_cast<int>(view_.notes.size()); break;
        case Page::note: count = static_cast<int>(view_.note_lines.size()); break;
        case Page::history: count = static_cast<int>(view_.history.size()); break;
        case Page::help: count = 22; break;
        case Page::settings: count = 6; break;
        default: break;
    }
    if (event == Key::ArrowUp || event == Key::ArrowDown || event == Key::PageUp || event == Key::PageDown ||
        event == Key::Home || event == Key::End) {
        const int step = std::max(1, ftxui::Terminal::Size().dimy - 9);
        int change = event == Key::ArrowDown ? 1 : event == Key::ArrowUp ? -1 :
            event == Key::PageDown ? step : event == Key::PageUp ? -step : event == Key::End ? count : -count;
        view_.selection = std::clamp(view_.selection + change, 0, std::max(0, count - 1));
        return true;
    }
    if (letter(event, 'e') && view_.page == Page::note) { edit_note(view_.note_name); return true; }
    if (!count) return false;
    const auto selected = static_cast<std::size_t>(std::clamp(view_.selection, 0, count - 1));
    if ((view_.page == Page::search || view_.page == Page::inbox) && (event == Key::Return || letter(event, 'c'))) {
        result_action(letter(event, 'c'), static_cast<int>(selected + 1));
        return true;
    }
    if (view_.page == Page::tasks && (event == Key::Return || letter(event, 'd'))) {
        const auto id = std::to_string(view_.tasks[selected].id);
        if (letter(event, 'd')) show_command("task delete " + id);
        else {
            task_command({"task", "done", id});
            view_.selection = std::min(static_cast<int>(selected), std::max(0, static_cast<int>(view_.tasks.size()) - 1));
        }
        return true;
    }
    if (view_.page == Page::notes && (event == Key::Return || letter(event, 'e'))) {
        if (letter(event, 'e')) edit_note(view_.notes[selected]);
        else show_note(view_.notes[selected]);
        return true;
    }
    if (view_.page == Page::history && event == Key::Return) { start_search(view_.history[selected]); return true; }
    return false;
}
}

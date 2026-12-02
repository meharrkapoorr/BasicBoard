#include "commands.h"
#include "config.h"
#include "google.h"
#include "ical.h"
#include "platform.h"
#include "storage.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sstream>
#include <stdexcept>

using namespace board;
using namespace std::chrono;
using nlohmann::json;

#define CHECK(test) do { if (!(test)) throw std::runtime_error("line " + std::to_string(__LINE__) + ": " #test); } while (false)

namespace {
template<class Check>
void rejects(Check check) {
    try { check(); }
    catch (const std::exception&) { return; }
    throw std::runtime_error("an invalid operation succeeded");
}
struct Temp {
    fs::path path = fs::temp_directory_path() / ("basicboard-core-" +
        std::to_string(steady_clock::now().time_since_epoch().count()));
    Temp() { create_private_dir(path); }
    ~Temp() { std::error_code ec; fs::remove_all(path, ec); }
};
Event event(Day day, int start, int end, std::string title = "Physics") {
    return {0, at(day, start), at(day, end), std::move(title), {}, false, "local", {}};
}

void dates_and_layout() {
    const auto day = parse_day("2024-02-29");
    CHECK(date_text(day + days(1)) == "2024-03-01");
    CHECK(weekday_text(day) == "Thu");
    CHECK(date_text(week_start(day)) == "2024-02-26");
    const auto far_day = parse_day("9999-12-30");
    const auto far_time = at(far_day, 1425);
    CHECK(day_of(far_time) == far_day && minute_of(far_time) == 1425);
    validate_event(event(far_day, 60, 120));
    CHECK(minute_of(at(parse_day("1969-12-31"), 1425)) == 1425);
    CHECK(parse_time("10:15") == 615);
    CHECK(parse_time("24:00", true) == 1440);
    CHECK(time_text(0, true) == "12:00am");
    CHECK(time_text(12 * 60, true) == "12:00pm");
    rejects([] { parse_day("2025-02-29"); });
    rejects([] { parse_time("24:00"); });
    rejects([] { parse_time("10:12"); });
    CHECK(parse_rfc3339("2024-02-29T12:00:00Z") == parse_rfc3339("2024-02-29T07:00:00.000-05:00"));
    rejects([] { parse_rfc3339("2024-02-29T12:00:00"); });

    auto full_day = event(day, 0, 1440);
    full_day.all_day = true;
    const std::vector<Event> events{event(day, 8 * 60, 9 * 60), event(day, 8 * 60 + 15, 9 * 60 + 30),
        event(day, 9 * 60 + 30, 10 * 60), event(day, 6 * 60, 7 * 60 + 15), full_day,
        event(day + days(1), 0, 60), event(day, 8 * 60 + 1, 8 * 60 + 6)};
    const auto blocks = layout_day(events, day, 7 * 60, 11 * 60);
    CHECK(blocks.size() == 5);
    CHECK(blocks[0].event == 3 && blocks[0].first == 0 && blocks[0].last == 1);
    CHECK(blocks[1].event == 6 && blocks[1].first == 4 && blocks[1].last == 5);
    CHECK(blocks[2].event == 0 && blocks[2].first == 4 && blocks[2].last == 8);
    CHECK(blocks[1].lane != blocks[2].lane && blocks[2].lanes == 2);
    CHECK(blocks[3].event == 1 && blocks[3].first == 5 && blocks[3].last == 10);
    CHECK(blocks[3].lane != blocks[2].lane && blocks[3].lanes == 2);
    CHECK(blocks[4].event == 2 && blocks[4].first == 10 && blocks[4].lanes == 1);
    const auto overnight = event(day, 1425, 1470);
    CHECK(layout_day({overnight}, day, 0, 1440).at(0).first == 95);
    CHECK(layout_day({overnight}, day + days(1), 0, 1440).at(0).last == 2);
}
void command_and_config(const fs::path& dir) {
    CHECK(split_command(R"(add 14:00 16:00 "Today's work")") == (Words{"add", "14:00", "16:00", "Today's work"}));
    CHECK(split_command(R"(import 'C:\My Documents\calendar.ics')").at(1) == R"(C:\My Documents\calendar.ics)");
    CHECK(split_command("rename 3 today's work").at(2) == "today's");
    CHECK(split_command(quote_word(R"(a title with "quotes" \ )")).at(0) == R"(a title with "quotes" \ )");
    CHECK(split_command(" x\t''  ").size() == 2);
    CHECK(join_words({"search", "a", "b"}, 1) == "a b");
    CHECK(positive_id("42") == 42);
    CHECK(complete_command("sea") == "search ");
    CHECK(complete_command("hist") == "history");
    CHECK(complete_command("insta") == "instagram");
    rejects([] { split_command("open \"incomplete"); });
    rejects([] { positive_id("0"); });
    rejects([] { positive_id("4x"); });
    CHECK(display_text("a\x1b[31m\nb") == "a[31m b");
    CHECK(display_text("日本\xC2\x9D") == "日本");

    const auto file = dir / "config.toml";
    CHECK(load_config(file).search == "browser");
    std::ofstream(file) << "[planner]\nfirst_hour=0\nlast_hour=24\ntwelve_hour = true\n"
        "[web]\nprovider='brave'\nbrowser = '/a#b' # sample\nhistory=false\n"
        "[google]\nsync_minutes=15\n[keys]\ncommand='/'\n[panels]\nsystem = false\n"
        "[instagram]\ndevice='test_phone'\nrefresh_seconds=0\n";
    const auto config = load_config(file);
    CHECK(config.first_hour == 0 && config.last_hour == 24 && config.twelve_hour);
    CHECK(config.search == "brave" && config.browser == "/a#b" && !config.search_history);
    CHECK(config.instagram_device == "test_phone" && config.instagram_refresh_seconds == 0);
    std::ofstream(file) << "[instagram]\ndevice='../phone'\n";
    rejects([&] { load_config(file); });
    std::ofstream(file) << "[instagram]\nrefresh_seconds=1\n";
    rejects([&] { load_config(file); });
    CHECK(config.sync_minutes == 15 && config.keys.at("command") == "/" && !config.system);
    std::ofstream(file) << "[planner]\nfirst_hour=23\nlast_hour=2\n";
    rejects([&] { load_config(file); });
    std::ofstream(file) << "[keys]\ncommand='F1'\n";
    rejects([&] { load_config(file); });
    std::ofstream(file) << "[web]\nprovider='brave'\nsecret='never'\n";
    rejects([&] { load_config(file); });
}
void persistence(const fs::path& dir) {
    const auto file = dir / "board.sqlite3";
    const auto day = parse_day("2026-10-04");
    int id = 0, task_id = 0;
    {
        Store store(file);
        id = store.add_event(event(day, 60, 120, "it's local; SELECT"));
        task_id = store.add_task("Write chapter", day, day + days(1));
        store.remember_search("one");
        store.remember_search("two");
        store.remember_search("one");
        CHECK(store.search_history() == (std::vector<std::string>{"one", "two"}));
        {
            Store second(file);
            CHECK(second.event(id).title == "it's local; SELECT");
        }
        auto updated = store.event(id);
        updated.category = "work";
        updated.start = at(day, 90);
        store.edit_event(updated);
        rejects([&] { store.add_event(event(day, 90, 60)); });
        rejects([&] { store.remove_event(879); });
    }
    Store store(file);
    auto found = store.events(day, day + days(1));
    CHECK(found.size() == 1 && found[0].id == id && found[0].category == "work" && found[0].start == at(day, 90));
    CHECK(store.events(day + days(1), day + days(2)).empty());
    CHECK(store.tasks(day + days(1)).front().id == task_id);
    CHECK(store.tasks(day + days(2)).front().id == task_id);
    store.finish_task(task_id);
    CHECK(store.tasks(day).front().done);
    CHECK(store.tasks(day + days(2)).empty());
    store.remove_task(task_id);
    CHECK(store.tasks(day).empty());
    rejects([&] { store.finish_task(task_id); });

    auto imported = event(day, 0, 30, "duplicate");
    imported.uid = found[0].uid;
    auto invalid = event(day, 0, 0);
    rejects([&] { store.import_events({imported, invalid}); });
    CHECK(store.event(id).category == "work");
    store.import_events({imported});
    CHECK(store.events(day, day + days(1)).size() == 1 && store.event(id).title == "duplicate");
    auto remote = event(day, 90, 150);
    remote.uid = "google:123";
    store.replace_google_events({remote});
    auto all = store.all_events();
    const auto remote_id = all.back().id;
    rejects([&] { store.remove_event(remote_id); });
    auto update = store.event(remote_id);
    update.title = "New title";
    rejects([&] { store.edit_event(update); });
    store.replace_google_events({update});
    CHECK(store.event(remote_id).title == "New title");
    rejects([&] { store.replace_google_events({invalid}); });
    CHECK(store.event(remote_id).title == "New title");
    store.replace_google_events({});
    CHECK(store.all_events().size() == 1);
    store.remove_event(id);
    store.clear_history();
    CHECK(store.all_events().empty() && store.search_history().empty());

    auto path = note_path(dir, "chapter-five");
    append_note(path, "first line");
    append_note(path, "second line");
    CHECK(list_notes(dir) == (std::vector<std::string>{"chapter-five"}));
    CHECK(read_note(path) == (std::vector<std::string>{"first line", "second line"}));
    rejects([&] { note_path(dir, "../traversal"); });
}
void interchange(const fs::path& dir) {
    std::istringstream input(
        "BEGIN:VCALENDAR\r\nVERSION:2.0\r\n"
        "BEGIN:VEVENT\r\nUID:lab@example.test\r\nDTSTART:20261004T071500\r\n"
        "DTEND:20261004T080000\r\nSUMMARY:Physics\\, lab\r\n continued\r\nCATEGORIES:study\\,lab,other\r\n"
        "BEGIN:VALARM\r\nSUMMARY:ignore this\r\nEND:VALARM\r\nEND:VEVENT\r\n"
        "BEGIN:VEVENT\r\nUID:all-day@example.test\r\nDTSTART;VALUE=DATE:20261004\r\nDURATION:P2D\r\n"
        "SUMMARY:break\r\nEND:VEVENT\r\n"
        "BEGIN:VEVENT\r\nUID:recur@example.test\r\nDTSTART:20261004T071500\r\nRRULE:FREQ=DAILY\r\n"
        "SUMMARY:skip\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n");
    auto parsed = read_calendar(input);
    CHECK(parsed.events.size() == 2 && parsed.skipped.size() == 1);
    CHECK(parsed.events[0].title == "Physics, labcontinued" && parsed.events[0].category == "study,lab");
    CHECK(minute_of(parsed.events[0].start) == 435);
    CHECK(parsed.events[1].all_day && parsed.events[1].end - parsed.events[1].start == 2880);
    for (int i = 0; i < 30; ++i) parsed.events[0].title += "日本";
    const auto path = dir / "output.ics";
    export_calendar(path, parsed.events);
    const auto roundtrip = import_calendar(path);
    CHECK(roundtrip.events.size() == 2);
    CHECK(roundtrip.events[0].title == parsed.events[0].title);
    CHECK(roundtrip.events[0].start == parsed.events[0].start);
    CHECK(roundtrip.events[1].uid == parsed.events[1].uid);
    rejects([&] { export_calendar(path, parsed.events); });
    std::istringstream bad("BEGIN:VCALENDAR\r\nBEGIN:VEVENT");
    rejects([&] { read_calendar(bad); });
}
void web_parsing() {
    const auto data = json::parse(R"({"web":{"results":[
        {"title":"Page","url":"https://example.org/a?x=y","description":"Sample"},
        {"title":"Do not open","url":"file:///home/example"},
        {"title":32,"url":"http://www.example.org/"},
        {"title":"Credentials","url":"https://who@example.org/"}
    ]}})");
    const auto brave = parse_search("brave", data);
    CHECK(brave.size() == 2 && brave[0].domain == "example.org" && brave[0].description == "Sample");
    CHECK(brave[1].title == "www.example.org");
    const auto google = parse_search("google", json::parse(R"({"items":[{"title":"Title","link":"https://example.com","snippet":"Snippet"}]})"));
    CHECK(google.size() == 1 && google[0].title == "Title" && google[0].description == "Snippet");
    CHECK(parse_search("brave", json::object()).empty());
    CHECK(url_encode("x & y") == "x%20%26%20y");
    CHECK(url_decode("x+%26%20y") == "x & y");
    CHECK(google_search_url("black holes") == "https://www.google.com/search?q=black%20holes");
    CHECK(!valid_web_url("https://example.com/\n"));
    rejects([] { url_decode("%00%zz"); });
    rejects([] { parse_search("brave", json::parse(R"({"web":{"results":42}})")); });
    rejects([] { response_json({403, "not a secret"}, "Example"); });
    rejects([] { response_json({200, "invalid"}, "Example"); });
    const auto synced = parse_google_events(json::parse(R"({"items":[
      {"id":"example","start":{"date":"2026-10-04"},"end":{"date":"2026-10-05"},"summary":"Day off"},
      {"id":"removed","status":"cancelled"},
      {"id":"hour","start":{"dateTime":"2026-10-04T10:00:00+02:00"},"end":{"dateTime":"2026-10-04T11:00:00+02:00"}}
    ]})"));
    CHECK(synced.size() == 2 && synced[0].all_day && synced[1].end - synced[1].start == 60);
    CHECK(synced[1].source == "google" && synced[1].title == "(untitled)");
    rejects([] { parse_google_events(json::parse(R"({"items":[{"id":"bad"}]})")); });
}
}

int main() {
    try {
        const Temp dir;
        dates_and_layout();
        command_and_config(dir.path);
        persistence(dir.path);
        interchange(dir.path);
        web_parsing();
        std::cout << "Core checks passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

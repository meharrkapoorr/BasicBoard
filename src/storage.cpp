#include "storage.h"

#include <algorithm>
#include <fstream>
#include <sqlite3.h>
#include <stdexcept>
#include <unordered_set>

namespace board {
namespace {
std::runtime_error db_error(sqlite3* db) { return std::runtime_error(sqlite3_errmsg(db)); }

class Statement {
public:
    Statement(sqlite3* db, const char* sql) : db_(db) {
        if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK) throw db_error(db);
    }
    ~Statement() { sqlite3_finalize(stmt_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    void bind(int i, Stamp n) { checked(sqlite3_bind_int64(stmt_, i, n)); }
    void bind(int i, std::string_view text) {
        checked(sqlite3_bind_text64(stmt_, i, text.empty() ? "" : text.data(), text.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void null(int i) { checked(sqlite3_bind_null(stmt_, i)); }
    bool step() {
        const int rc = sqlite3_step(stmt_);
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) throw db_error(db_);
        return rc == SQLITE_ROW;
    }
    Stamp number(int i) const { return sqlite3_column_int64(stmt_, i); }
    bool is_null(int i) const { return sqlite3_column_type(stmt_, i) == SQLITE_NULL; }
    std::string text(int i) const {
        const auto* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, i));
        return p ? std::string(p, static_cast<std::size_t>(sqlite3_column_bytes(stmt_, i))) : std::string{};
    }
private:
    sqlite3* db_;
    sqlite3_stmt* stmt_ = nullptr;
    void checked(int rc) { if (rc != SQLITE_OK) throw db_error(db_); }
};

Event extract_event(const Statement& q) {
    return {static_cast<int>(q.number(0)), q.number(1), q.number(2), q.text(3), q.text(4),
        q.number(5) != 0, q.text(6), q.text(7)};
}
void event_values(Statement& q, const Event& e) {
    q.bind(1, e.start); q.bind(2, e.end); q.bind(3, e.title); q.bind(4, e.category); q.bind(5, e.all_day);
}
}

void create_private_dir(const fs::path& path) {
    if (!path.empty() && fs::create_directories(path)) {
#ifndef _WIN32
        fs::permissions(path, fs::perms::owner_all, fs::perm_options::replace);
#endif
    }
}

Store::Store(const fs::path& path) {
    create_private_dir(path.parent_path());
    const auto utf8 = path.u8string();
    if (sqlite3_open_v2(reinterpret_cast<const char*>(utf8.c_str()), &db_,
                       SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        const std::string message = db_ ? sqlite3_errmsg(db_) : "could not open database";
        sqlite3_close(db_);
        throw std::runtime_error(message);
    }
    try {
        sqlite3_busy_timeout(db_, 3000);
        exec("PRAGMA journal_mode=WAL;");
        exec("CREATE TABLE IF NOT EXISTS events ("
             "id INTEGER PRIMARY KEY AUTOINCREMENT, start INTEGER NOT NULL, end INTEGER NOT NULL CHECK(end>start),"
             "title TEXT NOT NULL, category TEXT NOT NULL, all_day INTEGER NOT NULL CHECK(all_day IN(0,1)),"
             "source TEXT NOT NULL, uid TEXT NOT NULL UNIQUE);"
             "CREATE INDEX IF NOT EXISTS event_dates ON events(start,end);"
             "CREATE TABLE IF NOT EXISTS tasks (id INTEGER PRIMARY KEY AUTOINCREMENT, title TEXT NOT NULL,"
             "day INTEGER NOT NULL, due INTEGER, done INTEGER NOT NULL DEFAULT 0);"
             "CREATE INDEX IF NOT EXISTS task_dates ON tasks(day,due);"
             "CREATE TABLE IF NOT EXISTS searches (id INTEGER PRIMARY KEY, query TEXT NOT NULL UNIQUE);");
    } catch (...) {
        sqlite3_close(db_);
        throw;
    }
}
Store::~Store() { sqlite3_close(db_); }
void Store::exec(const char* sql) { if (sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) != SQLITE_OK) throw db_error(db_); }

std::vector<Event> Store::events(Day first, Day end) const {
    Statement q(db_, "SELECT id,start,end,title,category,all_day,source,uid FROM events "
                     "WHERE start<?2 AND end>?1 ORDER BY all_day DESC,start,end,id");
    q.bind(1, at(first)); q.bind(2, at(end));
    std::vector<Event> rows;
    while (q.step()) rows.push_back(extract_event(q));
    return rows;
}
std::vector<Event> Store::all_events() const {
    Statement q(db_, "SELECT id,start,end,title,category,all_day,source,uid FROM events ORDER BY start,id");
    std::vector<Event> rows;
    while (q.step()) rows.push_back(extract_event(q));
    return rows;
}
Event Store::event(int id) const {
    Statement q(db_, "SELECT id,start,end,title,category,all_day,source,uid FROM events WHERE id=?1");
    q.bind(1, id);
    if (!q.step()) throw std::runtime_error("event #" + std::to_string(id) + " does not exist");
    return extract_event(q);
}
int Store::save_event(const Event& e) {
    validate_event(e);
    Statement q(db_, "INSERT INTO events(start,end,title,category,all_day,source,uid) "
                     "VALUES(?1,?2,?3,?4,?5,?6,coalesce(?7,lower(hex(randomblob(16)))||'@basicboard')) "
                     "ON CONFLICT(uid) DO UPDATE SET start=excluded.start,end=excluded.end,title=excluded.title,"
                     "category=excluded.category,all_day=excluded.all_day WHERE events.source=excluded.source "
                     "OR (events.source='local' AND excluded.source='ics') RETURNING id");
    event_values(q, e); q.bind(6, e.source);
    if (e.uid.empty()) q.null(7); else q.bind(7, e.uid);
    if (!q.step()) throw std::runtime_error("calendar UID conflicts with a connected event");
    const int id = static_cast<int>(q.number(0));
    q.step();
    return id;
}
int Store::add_event(const Event& e) { return save_event(e); }

void Store::edit_event(const Event& e) {
    validate_event(e);
    Statement q(db_, "UPDATE events SET start=?1,end=?2,title=?3,category=?4,all_day=?5 WHERE id=?6 AND source!='google'");
    event_values(q, e); q.bind(6, e.id); q.step();
    if (!sqlite3_changes(db_)) throw std::runtime_error("event is missing or managed by Google Calendar");
}
void Store::remove_event(int id) {
    Statement q(db_, "DELETE FROM events WHERE id=?1 AND source!='google'");
    q.bind(1, id); q.step();
    if (!sqlite3_changes(db_)) throw std::runtime_error("event is missing or managed by Google Calendar");
}
void Store::import_events(const std::vector<Event>& rows) {
    exec("BEGIN IMMEDIATE");
    try {
        for (auto e : rows) { e.source = "ics"; save_event(e); }
        exec("COMMIT");
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}
void Store::replace_google_events(const std::vector<Event>& rows) {
    exec("BEGIN IMMEDIATE");
    try {
        std::unordered_set<int> current;
        for (auto e : rows) { e.source = "google"; current.insert(save_event(e)); }
        std::vector<int> stale;
        {
            Statement q(db_, "SELECT id FROM events WHERE source='google'");
            while (q.step()) {
                const auto id = static_cast<int>(q.number(0));
                if (!current.contains(id)) stale.push_back(id);
            }
        }
        for (int id : stale) {
            Statement q(db_, "DELETE FROM events WHERE id=?1");
            q.bind(1, id); q.step();
        }
        exec("COMMIT");
    } catch (...) {
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        throw;
    }
}
void Store::clear_google_events() { exec("DELETE FROM events WHERE source='google'"); }

int Store::add_task(std::string_view title, Day day, std::optional<Day> due) {
    if (trim(title).empty() || title.size() > 4096) throw std::runtime_error("provide a task title up to 4096 bytes");
    Statement q(db_, "INSERT INTO tasks(title,day,due) VALUES(?1,?2,?3)");
    q.bind(1, title); q.bind(2, day.time_since_epoch().count());
    if (due) q.bind(3, due->time_since_epoch().count()); else q.null(3);
    q.step();
    return static_cast<int>(sqlite3_last_insert_rowid(db_));
}
std::vector<Task> Store::tasks(Day day) const {
    Statement q(db_, "SELECT id,title,day,due,done FROM tasks WHERE day=?1 OR due=?1 "
                     "OR (done=0 AND due<?1) ORDER BY done,coalesce(due,day),id");
    q.bind(1, day.time_since_epoch().count());
    std::vector<Task> rows;
    while (q.step()) {
        rows.push_back({static_cast<int>(q.number(0)), q.text(1), Day(std::chrono::days(q.number(2))),
            q.is_null(3) ? std::nullopt : std::optional(Day(std::chrono::days(q.number(3)))), q.number(4) != 0});
    }
    return rows;
}
void Store::finish_task(int id) {
    Statement q(db_, "UPDATE tasks SET done=1 WHERE id=?1");
    q.bind(1, id); q.step();
    if (!sqlite3_changes(db_)) throw std::runtime_error("task does not exist");
}
void Store::remove_task(int id) {
    Statement q(db_, "DELETE FROM tasks WHERE id=?1");
    q.bind(1, id); q.step();
    if (!sqlite3_changes(db_)) throw std::runtime_error("task does not exist");
}
void Store::remember_search(std::string_view query) {
    Statement q(db_, "INSERT OR REPLACE INTO searches(query) VALUES(?1)");
    q.bind(1, query); q.step();
    exec("DELETE FROM searches WHERE id NOT IN(SELECT id FROM searches ORDER BY id DESC LIMIT 100)");
}
std::vector<std::string> Store::search_history() const {
    Statement q(db_, "SELECT query FROM searches ORDER BY id DESC LIMIT 100");
    std::vector<std::string> out;
    while (q.step()) out.push_back(q.text(0));
    return out;
}
void Store::clear_history() { exec("DELETE FROM searches"); }

fs::path note_path(const fs::path& data, std::string_view name) {
    if (name.size() >= 3 && name.substr(name.size() - 3) == ".md") name.remove_suffix(3);
    if (name.empty() || name.size() > 80 || name == "." || name == ".." ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != name.npos)
        throw std::runtime_error("note names use letters, numbers, dashes and underscores");
    const auto path = data / "notes" / (std::string(name) + ".md");
    if (fs::is_symlink(fs::symlink_status(path))) throw std::runtime_error("note is a symbolic link");
    return path;
}
std::vector<std::string> list_notes(const fs::path& data) {
    const auto dir = data / "notes";
    std::vector<std::string> notes;
    if (!fs::exists(dir)) return notes;
    for (const auto& entry : fs::directory_iterator(dir)) {
        if (!entry.is_symlink() && entry.is_regular_file() && entry.path().extension() == ".md")
            notes.push_back(entry.path().stem().string());
    }
    std::sort(notes.begin(), notes.end());
    return notes;
}
void append_note(const fs::path& path, std::string_view line) {
    create_private_dir(path.parent_path());
    std::ofstream out(path, std::ios::app | std::ios::binary);
    if (!line.empty()) out << line << '\n';
    out.close();
    if (!out) throw std::runtime_error("could not write note");
}
std::vector<std::string> read_note(const fs::path& path) {
    if (fs::file_size(path) > 128 * 1024) return {"[note too large for a preview · e to edit]"};
    std::ifstream in(path);
    if (!in) throw std::runtime_error("could not read note");
    std::vector<std::string> lines;
    std::size_t bytes = 0;
    for (std::string line; std::getline(in, line);) {
        bytes += line.size() + 1;
        if (bytes > 128 * 1024 || lines.size() >= 2000) {
            lines.emplace_back("[preview limit reached]");
            break;
        }
        lines.push_back(std::move(line));
    }
    if (in.bad()) throw std::runtime_error("could not read note");
    return lines;
}
}

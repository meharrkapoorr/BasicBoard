#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <vector>

#ifdef __APPLE__
#include <util.h>
#else
#include <pty.h>
#endif
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace std::chrono;
namespace fs = std::filesystem;
struct Temp {
    fs::path path;
    Temp() {
        auto pattern = (fs::temp_directory_path() / "basicboard-terminal-XXXXXX").string();
        const char* result = mkdtemp(pattern.data());
        if (!result) throw std::runtime_error("mkdtemp failed");
        path = result;
    }
    ~Temp() { std::error_code ec; fs::remove_all(path, ec); }
};

std::string plain(std::string_view data) {
    std::string out;
    for (std::size_t i = 0; i < data.size(); ++i) {
        const auto ch = static_cast<unsigned char>(data[i]);
        if (ch == 27) {
            if (++i == data.size()) break;
            if (data[i] == '[') {
                while (++i < data.size() && !(data[i] >= '@' && data[i] <= '~')) {}
            } else if (data[i] == ']' || data[i] == 'P' || data[i] == '_') {
                while (++i < data.size() && data[i] != '\a' && data[i] != '\033') {}
                if (i < data.size() && data[i] == '\033') ++i;
            } else if ((data[i] == '(' || data[i] == ')') && i + 1 < data.size()) {
                ++i;
            }
        } else if (ch == '\n' || ch >= 32) {
            out += static_cast<char>(ch);
        }
    }
    return out;
}

class Terminal {
public:
    Terminal(const char* app, const fs::path& dir, unsigned short cols, unsigned short rows,
             bool answer_terminal_query = true, const fs::path& helper_dir = {})
        : answer_terminal_query_(answer_terminal_query) {
        const winsize window{rows, cols, 0, 0};
        const auto root = dir.string();
        child_ = forkpty(&fd_, nullptr, nullptr, &window);
        if (child_ < 0) throw std::runtime_error("forkpty failed");
        if (child_ == 0) {
            setenv("TERM", "xterm-256color", 1);
            setenv("COLORTERM", "truecolor", 1);
            setenv("TZ", "UTC", 1);
            setenv("BASICBOARD_HOME", root.c_str(), 1);
            if (!helper_dir.empty()) {
                const char* path = std::getenv("PATH");
                const auto helpers = helper_dir.string() + ":" + (path ? path : "");
                setenv("PATH", helpers.c_str(), 1);
            }
            execl(app, app, static_cast<char*>(nullptr));
            _exit(127);
        }
    }
    ~Terminal() {
        close(fd_);
        if (child_ > 0) {
            kill(child_, SIGKILL);
            int status{};
            while (waitpid(child_, &status, 0) < 0 && errno == EINTR) {}
        }
    }
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;

    void type(std::string_view input) {
        output_.clear();
        queries_answered_ = 0;
        write_input(input);
    }
    void command(std::string_view input) { type(":" + std::string(input) + "\r"); }
    void resize(unsigned short cols, unsigned short rows) {
        output_.clear();
        queries_answered_ = 0;
        const winsize window{rows, cols, 0, 0};
        if (ioctl(fd_, TIOCSWINSZ, &window)) throw std::runtime_error("terminal resize failed");
        kill(child_, SIGWINCH);
    }
    bool read_for(int milliseconds) {
        pollfd pfd{fd_, POLLIN, 0};
        if (poll(&pfd, 1, milliseconds) <= 0) return true;
        std::array<char, 16384> bytes{};
        const auto n = read(fd_, bytes.data(), bytes.size());
        if (n < 0 && errno == EINTR) return true;
        if (n <= 0) return false;
        output_.append(bytes.data(), static_cast<std::size_t>(n));
        if (output_.size() > 256 * 1024) {
            const auto removed = output_.size() - 128 * 1024;
            output_.erase(0, removed);
            queries_answered_ = queries_answered_ > removed ? queries_answered_ - removed : 0;
        }
        if (answer_terminal_query_) {
            // Answer the same DA1 probe a VT-compatible terminal emulator receives.
            const auto query = output_.find("\033[c", queries_answered_);
            if (query != output_.npos) {
                queries_answered_ = query + 3;
                write_input("\033[?62;4;9;15;22;52c");
            }
        }
        return true;
    }
    std::string snapshot() const {
        auto frame = plain(output_);
        const auto header = frame.rfind(" BASIC BOARD");
        if (header != frame.npos) frame.erase(0, header);
        return frame;
    }
    std::string expect(std::string_view marker) {
        const auto end = steady_clock::now() + seconds(5);
        do {
            if (!read_for(50)) break;
            auto screen = snapshot();
            if (screen.find(marker) != screen.npos) return screen;
        } while (steady_clock::now() < end);
        throw std::runtime_error("missing terminal text: " + std::string(marker) + "\n" + snapshot());
    }
    void drain(int milliseconds = 120) {
        const auto end = steady_clock::now() + std::chrono::milliseconds(milliseconds);
        while (steady_clock::now() < end && read_for(20)) {}
    }
    void quit(bool send = true) {
        if (send) type("q");
        const auto end = steady_clock::now() + seconds(10);
        while (steady_clock::now() < end) {
            read_for(20);
            int status{};
            if (waitpid(child_, &status, WNOHANG) == child_) {
                child_ = -1;
                if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
                    throw std::runtime_error("application exited unsuccessfully\n" + snapshot());
                return;
            }
        }
        throw std::runtime_error("application did not quit");
    }
    pid_t pid() const { return child_; }

private:
    pid_t child_ = -1;
    int fd_ = -1;
    std::string output_;
    bool answer_terminal_query_;
    std::size_t queries_answered_ = 0;

    void write_input(std::string_view input) {
        while (!input.empty()) {
            const auto n = write(fd_, input.data(), input.size());
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) throw std::runtime_error("terminal input failed");
            input.remove_prefix(static_cast<std::size_t>(n));
        }
    }
};

void require(bool test, const char* message) { if (!test) throw std::runtime_error(message); }

std::string browser_url(Terminal& tty, const fs::path& file) {
    std::string opened;
    for (int i = 0; i < 20 && opened.empty(); ++i) {
        std::ifstream in(file);
        std::getline(in, opened);
        if (opened.empty()) tty.drain(25);
    }
    return opened;
}

void navigation(const char* app) {
    const Temp temp;
    const auto helper = temp.path / "browser";
    const auto editor = temp.path / "editor";
    const auto url_file = temp.path / "browser-url";
    std::ofstream(helper) << "#!/bin/sh\nprintf '%s\\n' \"$1\" > \"" << url_file.string() << "\"\n";
    fs::permissions(helper, fs::perms::owner_all);
    std::ofstream(editor) << "#!/bin/sh\nprintf '%s\\n' 'From editor' >> \"$1\"\n";
    fs::permissions(editor, fs::perms::owner_all);
    std::ofstream(temp.path / "config.toml") << "[web]\nbrowser='" << helper.string() << "'\n"
        "[general]\neditor='" << editor.string() << "'\n";
    {
        Terminal tty(app, temp.path, 105, 29);
        tty.expect("Notifications");
        tty.command("plan 2026-04-13");
        tty.expect("Planner · 2026-04-13");
        tty.type("\033[C");
        tty.expect("Planner · 2026-04-14");
        tty.type("\033[D");
        tty.expect("Planner · 2026-04-13");
        tty.command("add 08:00 09:00 Physics");
        tty.expect("Added block #1");
        tty.command("add 08:15 10:00 Reading");
        const auto overlap = tty.expect("Added block #2");
        require(overlap.find("Physics") != overlap.npos && overlap.find("Reading") != overlap.npos,
                "overlapping names should both render at full width");
        tty.command("all-day Lab day");
        tty.expect("Lab day");
        tty.command("move 2 09:00");
        tty.expect("Updated block #2");
        tty.command("resize 2 10:30");
        tty.expect("Updated block #2");
        tty.command("edit 2 09:00 10:30 Reading notes");
        tty.expect("Reading notes");
        tty.command("add 08:02 10:30 Bad start");
        tty.expect("15-minute boundary");
        tty.type("w");
        tty.expect("week of 2026-04-13");
        tty.resize(44, 12);
        const auto narrow = tty.expect("week of 2026-04-13 · Mon");
        require(narrow.find("Notifications") == narrow.npos, "narrow layout must hide the side panel");
        tty.type("\033[C");
        tty.expect("week of 2026-04-13 · Tue");
        tty.resize(105, 29);
        tty.type("\033OQ");
        tty.command("plan day");
        tty.expect("Planner · 2026-04-14");
        tty.command("task add due 2026-04-15 Read chapter");
        tty.expect("Read chapter");
        tty.type("\r");
        tty.expect("[x] #1");
        tty.command("task delete 1");
        tty.expect("Deleted task #1");
        tty.command("note new lab");
        tty.expect("Created note");
        tty.command("note append lab Measure carefully");
        tty.expect("Measure carefully");
        tty.type("e");
        tty.expect("From editor");
        tty.type(":sea\tblack holes\r");
        tty.expect("Open Google Search in the browser");
        tty.type("\r");
        tty.expect("Opening in browser");
        require(browser_url(tty, url_file) == "https://www.google.com/search?q=black%20holes",
                "browser did not receive the escaped URL");
        fs::remove(url_file);
        tty.command("history");
        tty.expect("black holes");
        tty.command("history clear");
        tty.expect("Search history cleared");
        tty.type("\033");
        tty.expect("Planner · 2026-04-14");
        tty.type(":help\r");
        tty.expect("Help");
        tty.type(":\033[A\r");
        tty.expect("Help");
        tty.type("\033OS");
        tty.expect("Gmail is unconfigured");
        tty.expect("Open Instagram Direct in browser");
        tty.type(":ins\t\r");
        tty.expect("Opening Instagram Direct");
        require(browser_url(tty, url_file) == "https://www.instagram.com/direct/inbox/",
                "Instagram should work through the normal browser without mirroring");
        tty.type("\033[18~");
        tty.expect("Board RSS");
        tty.resize(27, 8);
        tty.expect("System");
        tty.command("quit");
        tty.quit(false);
    }
    {
        Terminal tty(app, temp.path, 105, 29);
        tty.expect("Notifications");
        tty.command("plan 2026-04-13");
        tty.expect("Lab day");
        tty.type("jj");
        tty.expect("Physics");
        tty.type("d");
        tty.expect("delete 1");
        tty.type("\r");
        tty.expect("Deleted block #1");
        tty.quit();
    }
    std::ofstream(temp.path / "config.toml") << "[keys]\ncommand='/'\n[panels]\n"
        "tasks=false\nnotifications=false\nsystem=false\n[planner]\nfirst_hour=0\nlast_hour=24\n";
    Terminal tty(app, temp.path, 105, 29);
    const auto dashboard = tty.expect("/ command");
    require(dashboard.find("Notifications") == dashboard.npos, "disabled panels should be hidden");
    tty.type("/sys\r");
    tty.expect("System monitoring disabled");
    tty.type("\003");
    tty.quit(false);
}

#ifdef __linux__
void instagram_mirroring(const char* app) {
    const Temp temp;
    const auto helper = temp.path / "browser";
    const auto url_file = temp.path / "browser-url";
    const auto busctl = temp.path / "busctl";
    std::ofstream(helper) << "#!/bin/sh\nprintf '%s\\n' \"$1\" > \"" << url_file.string() << "\"\n";
    fs::permissions(helper, fs::perms::owner_all);
    std::ofstream(busctl) << R"fixture(#!/bin/sh
case "$*" in
  *" GetAll s org.kde.kdeconnect.device")
    reachable=true
    if test -f "$BASICBOARD_HOME/offline"; then reachable=false; fi
    printf '{"type":"a{sv}","data":[{"isPaired":{"type":"b","data":true},"isReachable":{"type":"b","data":%s}}]}\n' "$reachable"
    ;;
  *" org.kde.kdeconnect.device.notifications activeNotifications")
    printf '%s\n' '{"type":"as","data":[["31","9","broken/path","9"]]}'
    ;;
  *"/notifications/31 "*" internalId")
    printf '%s\n' '{"type":"s","data":"0|com.whatsapp|4|Instagram|1234"}'
    ;;
  *"/notifications/9 "*" internalId")
    printf '%s\n' '{"type":"s","data":"0|com.instagram.android|4|null|1234"}'
    ;;
  *"/notifications/9 "*" GetAll s "*)
    printf '%s\n' '{"type":"a{sv}","data":[{"internalId":{"type":"s","data":"0|com.instagram.android|4|null|1234"},"title":{"type":"s","data":"Ari"},"text":{"type":"s","data":"<b>Display markup</b>"},"isConversation":{"type":"b","data":true},"ticker":{"type":"s","data":"Ari: Sent a message"}}]}'
    ;;
  *) exit 1 ;;
esac
)fixture";
    fs::permissions(busctl, fs::perms::owner_all);
    auto config = [&](bool previews) {
        std::ofstream(temp.path / "config.toml") << "[web]\nbrowser='" << helper.string() << "'\n"
            "[instagram]\ndevice='test_phone'\nrefresh_seconds=0\n"
            "[notifications]\npreviews=" << (previews ? "true\n" : "false\n");
    };
    config(true);
    {
        Terminal tty(app, temp.path, 105, 29, true, temp.path);
        tty.expect("Instagram · waiting for phone alerts");
        tty.type("\033OS");
        const auto inbox = tty.expect("Instagram · Ari · Sent a message");
        require(inbox.find("1 mirrored alert") != inbox.npos, "only the Instagram package should count");
        require(inbox.find("unread") == inbox.npos, "Android alerts do not provide an unread count");
        tty.type("\r");
        tty.expect("Opening in browser");
        require(browser_url(tty, url_file) == "https://www.instagram.com/direct/inbox/",
                "selecting a mirrored notification should open Instagram Direct");
        std::ofstream(temp.path / "offline").put('\n');
        tty.command("instagram refresh");
        const auto offline = tty.expect("KDE Connect phone is offline");
        require(offline.find("Sent a message") == offline.npos, "offline state must clear old previews");
        tty.quit();
    }
    fs::remove(temp.path / "offline");
    config(false);
    Terminal tty(app, temp.path, 105, 29, true, temp.path);
    tty.expect("Notifications");
    tty.command("sync");
    tty.expect("1 mirrored alert");
    tty.type("\033OS");
    tty.expect("Instagram · Ari");
    tty.drain();
    require(tty.snapshot().find("Sent a message") == std::string::npos, "hidden previews must stay hidden");
    tty.quit();
}
#endif

void capture(const char* app, const fs::path& file) {
    const Temp temp;
    Terminal tty(app, temp.path, 108, 30);
    tty.expect("Notifications");
    tty.command("all-day Library due date");
    tty.expect("Added block #1");
    tty.command("add 08:00 09:30 Physics");
    tty.expect("Added block #2");
    tty.command("category 2 Study");
    tty.expect("Updated block #2");
    tty.command("add 08:30 10:00 Lab prep");
    tty.expect("Added block #3");
    tty.command("add 11:00 11:45 Lunch");
    tty.expect("Added block #4");
    tty.command("task add Read chapter 5");
    tty.expect("Added task #1");
    tty.command("task add Email the lab");
    tty.expect("Added task #2");
    tty.type("\033OQ");
    tty.expect("Notifications");
    tty.type("\033[H");
    tty.expect("07:00");
    tty.command("clear");
    tty.expect("Notifications");
    tty.drain(150);
    auto screen = tty.snapshot();
    std::ofstream out(file);
    std::istringstream lines(screen);
    int count = 0;
    for (std::string row; std::getline(lines, row) && count < 30; ++count) {
        if (const auto last = row.find_last_not_of(' '); last != row.npos) row.resize(last + 1);
        else row.clear();
        out << row << '\n';
    }
    if (!out || count < 29) throw std::runtime_error("could not save a complete terminal frame");
    tty.quit();
}

#ifdef __linux__
struct ProcessSample { long rss_kib = 0, ticks = 0; };
ProcessSample sample(pid_t pid) {
    const auto proc = fs::path("/proc") / std::to_string(pid);
    ProcessSample out;
    std::ifstream status(proc / "status");
    for (std::string row; std::getline(status, row);) {
        if (row.starts_with("VmRSS:")) {
            std::istringstream data(row.substr(6));
            data >> out.rss_kib;
            break;
        }
    }
    std::ifstream stat(proc / "stat");
    std::string row;
    std::getline(stat, row);
    const auto closing = row.rfind(')');
    if (!out.rss_kib || closing == row.npos) throw std::runtime_error("process stats unavailable");
    std::istringstream fields(row.substr(closing + 1));
    std::string value;
    for (int field = 3; field <= 15 && fields >> value; ++field)
        if (field == 14 || field == 15) out.ticks += std::stol(value);
    return out;
}

void benchmark(const char* app) {
    std::vector<double> startup;
    for (int i = 0; i < 21; ++i) {
        const Temp temp;
        const auto from = steady_clock::now();
        Terminal tty(app, temp.path, 100, 30);
        tty.expect("command or search");
        const auto elapsed = duration<double, std::milli>(steady_clock::now() - from).count();
        if (i) startup.push_back(elapsed);
        tty.quit();
    }
    std::sort(startup.begin(), startup.end());
    const Temp temp;
    const auto probe_start = steady_clock::now();
    Terminal silent(app, temp.path, 100, 30, false);
    silent.expect("command or search");
    const auto silent_startup = duration<double, std::milli>(steady_clock::now() - probe_start).count();
    silent.quit();
    Terminal tty(app, temp.path, 100, 30);
    tty.expect("command or search");
    tty.drain(3000);
    const auto from = steady_clock::now();
    const auto first = sample(tty.pid());
    long max_rss = first.rss_kib;
    for (int i = 0; i < 7; ++i) {
        tty.drain(5000);
        max_rss = std::max(max_rss, sample(tty.pid()).rss_kib);
    }
    const auto end = sample(tty.pid());
    const auto seconds_elapsed = duration<double>(steady_clock::now() - from).count();
    const auto cpu = static_cast<double>(end.ticks - first.ticks) / static_cast<double>(sysconf(_SC_CLK_TCK));
    std::cout << "Startup ms (20 launches): min " << startup.front() << ", median "
              << (startup[9] + startup[10]) / 2 << ", p95 " << startup[18] << ", max " << startup.back() << '\n'
              << "Startup ms without a terminal probe reply: " << silent_startup << '\n'
              << "Idle RSS KiB: first " << first.rss_kib << ", peak sampled " << max_rss
              << ", final " << end.rss_kib << '\n'
              << "Idle CPU seconds: " << cpu << " over " << seconds_elapsed << " seconds (" <<
                 cpu * 100 / seconds_elapsed << "% of one CPU)\n"
              << "Executable bytes: " << fs::file_size(app) << '\n';
    tty.quit();
}
#endif
}

int main(int argc, char** argv) {
    try {
        if (argc == 2) {
            navigation(argv[1]);
#ifdef __linux__
            instagram_mirroring(argv[1]);
#endif
        } else if (argc == 4 && std::string_view(argv[1]) == "--capture") capture(argv[2], argv[3]);
#ifdef __linux__
        else if (argc == 3 && std::string_view(argv[1]) == "--benchmark") benchmark(argv[2]);
#endif
        else throw std::runtime_error("pass the path to basicboard");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

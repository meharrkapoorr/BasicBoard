#include "platform.h"
#include "storage.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <shellapi.h>
#include <wincred.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#endif
extern char** environ;
#endif

namespace board {
namespace {
using Args = std::vector<std::string>;

#ifdef _WIN32
std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    const auto length = static_cast<int>(value.size());
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), length, nullptr, 0);
    if (!n) throw std::runtime_error("invalid UTF-8");
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), length, out.data(), n);
    return out;
}
std::wstring windows_quote(std::wstring_view value) {
    std::wstring out = L"\"";
    std::size_t slashes = 0;
    for (wchar_t ch : value) {
        if (ch == L'\\') { ++slashes; continue; }
        out.append(ch == L'"' ? slashes * 2 + 1 : slashes, L'\\');
        slashes = 0;
        out += ch;
    }
    out.append(slashes * 2, L'\\');
    return out + L'"';
}
int run_windows(const Args& args, bool wait) {
    std::wstring command;
    for (const auto& arg : args) {
        if (!command.empty()) command += L' ';
        command += windows_quote(wide(arg));
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE,
                        wait ? 0 : CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return -1;
    CloseHandle(process.hThread);
    DWORD result = 0;
    if (wait) {
        WaitForSingleObject(process.hProcess, INFINITE);
        GetExitCodeProcess(process.hProcess, &result);
    }
    CloseHandle(process.hProcess);
    return static_cast<int>(result);
}
#else
std::mutex children_mutex;
std::vector<pid_t> children;

pid_t spawn(const Args& args, bool quiet, int in = -1, int out = -1) {
    if (args.empty()) return -1;
    std::vector<char*> argv;
    for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    posix_spawn_file_actions_t files;
    if (posix_spawn_file_actions_init(&files)) return -1;
    int err = 0;
    if (in >= 0) err = posix_spawn_file_actions_adddup2(&files, in, STDIN_FILENO);
    else if (quiet) err = posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    if (!err && out >= 0) err = posix_spawn_file_actions_adddup2(&files, out, STDOUT_FILENO);
    else if (!err && quiet) err = posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    if (!err && quiet) err = posix_spawn_file_actions_addopen(&files, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    if (!err) err = posix_spawnp(&pid, argv.front(), &files, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&files);
    return err ? -1 : pid;
}
int exit_status(int status) { return WIFEXITED(status) ? WEXITSTATUS(status) : -1; }
int wait_for(pid_t pid) {
    if (pid < 0) return -1;
    int status{};
    pid_t rc;
    do { rc = waitpid(pid, &status, 0); } while (rc < 0 && errno == EINTR);
    return rc == pid ? exit_status(status) : -1;
}
void reap_locked() {
    std::erase_if(children, [](pid_t child) {
        int status{};
        const auto rc = waitpid(child, &status, WNOHANG);
        return rc == child || (rc < 0 && errno == ECHILD);
    });
}
bool launch(const Args& args) {
    std::lock_guard lock(children_mutex);
    reap_locked();
    if (children.size() >= 32) return false;
    const pid_t child = spawn(args, true);
    if (child < 0) return false;
    children.push_back(child);
    return true;
}
struct RunResult { int status = -1; std::string output; };

// A socketpair lets clipboard and keyring helpers receive secrets over stdin
// without inheriting them in argv or killing the dashboard on a closed pipe.
RunResult run_helper(const Args& args, std::string_view input = {}, bool capture = false) {
    if (input.size() > 8192) return {};
    int sockets[2]{};
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets)) return {};
    for (int fd : sockets) fcntl(fd, F_SETFD, FD_CLOEXEC);
#ifdef SO_NOSIGPIPE
    int yes = 1;
    setsockopt(sockets[0], SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
#endif
    const pid_t pid = spawn(args, true, sockets[1], capture ? sockets[1] : -1);
    close(sockets[1]);
    if (pid < 0) { close(sockets[0]); return {}; }
#ifdef MSG_NOSIGNAL
    constexpr int send_flags = MSG_NOSIGNAL;
#else
    constexpr int send_flags = 0;
#endif
    bool written = true;
    while (!input.empty()) {
        const auto bytes = send(sockets[0], input.data(), input.size(), send_flags);
        if (bytes < 0 && errno == EINTR) continue;
        if (bytes <= 0) { written = false; break; }
        input.remove_prefix(static_cast<std::size_t>(bytes));
    }
    shutdown(sockets[0], SHUT_WR);
    RunResult result;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(4);
    bool eof = !capture;
    while (std::chrono::steady_clock::now() < until) {
        if (!eof) {
            pollfd fd{sockets[0], POLLIN, 0};
            if (poll(&fd, 1, 30) > 0) {
                std::array<char, 1024> buffer{};
                const auto bytes = read(sockets[0], buffer.data(), buffer.size());
                if (bytes > 0) {
                    result.output.append(buffer.data(), static_cast<std::size_t>(bytes));
                    if (result.output.size() > 8192) break;
                } else if (!bytes) eof = true;
                else if (errno != EINTR) break;
            }
        }
        if (eof) {
            int status{};
            const auto rc = waitpid(pid, &status, WNOHANG);
            if (rc == pid) {
                close(sockets[0]);
                result.status = written ? exit_status(status) : -1;
                return result;
            }
            if (rc < 0 && errno != EINTR) break;
            poll(nullptr, 0, 20);
        }
    }
    close(sockets[0]);
    kill(pid, SIGKILL);
    wait_for(pid);
    return {};
}
#endif

std::string path_arg(const fs::path& path) {
    const auto u8 = path.u8string();
    return {reinterpret_cast<const char*>(u8.data()), u8.size()};
}

#ifdef __APPLE__
CFMutableDictionaryRef keychain_query(std::string_view name) {
    auto query = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                            &kCFTypeDictionaryValueCallBacks);
    auto account = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(name.data()),
        static_cast<CFIndex>(name.size()), kCFStringEncodingUTF8, false);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("basicboard"));
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(account);
    return query;
}
#endif
}

bool terminal_session() {
#ifdef _WIN32
    return _isatty(_fileno(stdin)) && _isatty(_fileno(stdout));
#else
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
#endif
}

#ifdef __linux__
std::optional<std::string> busctl_output(std::vector<std::string> args) {
    args.insert(args.begin(), "busctl");
    auto result = run_helper(args, {}, true);
    if (result.status != 0) return std::nullopt;
    return std::move(result.output);
}
#endif

bool valid_web_url(std::string_view url) {
    if (url.size() > 7400 || (!url.starts_with("https://") && !url.starts_with("http://"))) return false;
    if (std::any_of(url.begin(), url.end(), [](unsigned char ch) { return ch <= 32 || ch == 127 || ch == '\\'; }))
        return false;
    auto authority = url.substr(url.find("://") + 3);
    authority = authority.substr(0, authority.find_first_of("/?#"));
    return !authority.empty() && authority.find_first_of("@\"<>") == authority.npos;
}
bool open_url(const Config& config, const Paths& paths, std::string_view url, bool dedicated) {
    if (!valid_web_url(url)) return false;
    Args args;
    if (!config.browser.empty()) {
        args.push_back(config.browser);
        auto name = fs::path(config.browser).filename().string();
        for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (dedicated && config.dedicated_browser &&
            (name.find("chromium") != name.npos || name.find("chrome") != name.npos ||
             name.find("brave") != name.npos || name.find("msedge") != name.npos)) {
            try {
                const auto profile = fs::absolute(paths.data / "browser-profile");
                create_private_dir(profile);
                if (fs::is_directory(profile)) args.push_back("--user-data-dir=" + path_arg(profile));
            } catch (const fs::filesystem_error&) {
                // The same browser can still open a normal tab.
            }
        }
        args.emplace_back(url);
#ifdef _WIN32
        if (run_windows(args, false) == 0) return true;
#else
        if (launch(args)) return true;
#endif
    }
#ifdef _WIN32
    const auto target = wide(url);
    return reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL)) > 32;
#elif defined(__APPLE__)
    return launch({"open", std::string(url)});
#else
    if (env("DISPLAY").empty() && env("WAYLAND_DISPLAY").empty()) return false;
    return launch({"xdg-open", std::string(url)});
#endif
}
void reap_processes() {
#ifndef _WIN32
    std::lock_guard lock(children_mutex);
    reap_locked();
#endif
}

bool copy_text(std::string_view input) {
#ifdef _WIN32
    const auto value = wide(input);
    if (!OpenClipboard(nullptr)) return false;
    const std::size_t bytes = (value.size() + 1) * sizeof(wchar_t);
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool copied = false;
    if (memory) {
        if (auto* dst = static_cast<wchar_t*>(GlobalLock(memory))) {
            std::copy_n(value.c_str(), value.size() + 1, dst);
            GlobalUnlock(memory);
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
        }
        if (!copied) GlobalFree(memory);
    }
    CloseClipboard();
    return copied;
#elif defined(__APPLE__)
    return run_helper({"pbcopy"}, input).status == 0;
#else
    if (!env("WAYLAND_DISPLAY").empty() && run_helper({"wl-copy"}, input).status == 0) return true;
    return !env("DISPLAY").empty() && run_helper({"xclip", "-selection", "clipboard"}, input).status == 0;
#endif
}

int run_editor(const Config& config, const fs::path& path) {
    auto editor = config.editor;
    if (editor.empty()) editor = env("VISUAL");
    if (editor.empty()) editor = env("EDITOR");
#ifdef _WIN32
    if (editor.empty()) editor = "notepad.exe";
    return run_windows({editor, path_arg(fs::absolute(path))}, true);
#else
    if (editor.empty()) editor = "vi";
    return wait_for(spawn({editor, path_arg(fs::absolute(path))}, false));
#endif
}

std::string secret_read(std::string_view name) {
#ifdef _WIN32
    const auto target = wide("basicboard/" + std::string(name));
    PCREDENTIALW item = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &item)) {
        if (GetLastError() == ERROR_NOT_FOUND) return {};
        throw std::runtime_error("Windows Credential Manager read failed");
    }
    std::string value(reinterpret_cast<const char*>(item->CredentialBlob), item->CredentialBlobSize);
    CredFree(item);
    return value;
#elif defined(__APPLE__)
    const auto query = keychain_query(name);
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    CFTypeRef result = nullptr;
    const auto rc = SecItemCopyMatching(query, &result);
    CFRelease(query);
    if (rc == errSecItemNotFound) return {};
    if (rc != errSecSuccess) throw std::runtime_error("Keychain read failed");
    const auto data = static_cast<CFDataRef>(result);
    std::string value(reinterpret_cast<const char*>(CFDataGetBytePtr(data)), static_cast<std::size_t>(CFDataGetLength(data)));
    CFRelease(data);
    return value;
#else
    const auto result = run_helper({"secret-tool", "lookup", "application", "basicboard", "account", std::string(name)}, {}, true);
    return result.status == 0 ? trim(result.output) : std::string{};
#endif
}
void secret_write(std::string_view name, std::string_view value) {
    if (value.empty() || value.size() > 2048 || value.find_first_of("\r\n") != value.npos)
        throw std::runtime_error("secret must be one line of 1–2048 bytes");
#ifdef _WIN32
    auto target = wide("basicboard/" + std::string(name));
    CREDENTIALW item{};
    item.Type = CRED_TYPE_GENERIC;
    item.TargetName = target.data();
    item.CredentialBlobSize = static_cast<DWORD>(value.size());
    item.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(value.data()));
    item.Persist = CRED_PERSIST_LOCAL_MACHINE;
    if (!CredWriteW(&item, 0)) throw std::runtime_error("Windows Credential Manager write failed");
#elif defined(__APPLE__)
    const auto query = keychain_query(name);
    const auto data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(value.data()), static_cast<CFIndex>(value.size()));
    const void* key = kSecValueData;
    const void* attribute = data;
    const auto update = CFDictionaryCreate(nullptr, &key, &attribute, 1,
        &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    auto rc = SecItemUpdate(query, update);
    CFRelease(update);
    if (rc == errSecItemNotFound) {
        CFDictionarySetValue(query, kSecValueData, data);
        rc = SecItemAdd(query, nullptr);
    }
    CFRelease(data);
    CFRelease(query);
    if (rc != errSecSuccess) throw std::runtime_error("Keychain write failed");
#else
    const auto result = run_helper({"secret-tool", "store", "--label=Basic Board " + std::string(name),
        "application", "basicboard", "account", std::string(name)}, value);
    if (result.status != 0) throw std::runtime_error("unlock a Secret Service keyring and install secret-tool");
#endif
}
void secret_delete(std::string_view name) {
#ifdef _WIN32
    const auto target = wide("basicboard/" + std::string(name));
    if (!CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) && GetLastError() != ERROR_NOT_FOUND)
        throw std::runtime_error("Windows Credential Manager deletion failed");
#elif defined(__APPLE__)
    const auto query = keychain_query(name);
    const auto rc = SecItemDelete(query);
    CFRelease(query);
    if (rc != errSecSuccess && rc != errSecItemNotFound) throw std::runtime_error("Keychain deletion failed");
#else
    const auto result = run_helper({"secret-tool", "clear", "application", "basicboard", "account", std::string(name)});
    if (result.status != 0) throw std::runtime_error("could not remove the credential from Secret Service");
#endif
}
std::string read_secret_line() {
    std::string value;
#ifdef _WIN32
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode{};
    const bool tty = GetConsoleMode(input, &mode) != 0;
    if (tty && !SetConsoleMode(input, mode & ~ENABLE_ECHO_INPUT)) throw std::runtime_error("could not disable echo");
#else
    termios mode{};
    const bool tty = isatty(STDIN_FILENO);
    if (tty) {
        if (tcgetattr(STDIN_FILENO, &mode)) throw std::runtime_error("could not read terminal mode");
        auto hidden = mode;
        hidden.c_lflag &= static_cast<tcflag_t>(~ECHO);
        if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &hidden)) throw std::runtime_error("could not disable echo");
    }
#endif
    if (tty) std::cerr << "Secret: " << std::flush;
    std::getline(std::cin, value);
#ifdef _WIN32
    if (tty) SetConsoleMode(input, mode);
#else
    if (tty) tcsetattr(STDIN_FILENO, TCSANOW, &mode);
#endif
    if (tty) std::cerr << '\n';
    return trim(value);
}
}

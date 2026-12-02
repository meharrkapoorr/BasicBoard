#include "config.h"
#include "notifications.h"

#include <charconv>
#include <cstdlib>
#include <fstream>
#include <set>
#include <stdexcept>

namespace board {
std::string env(const char* name) {
    const char* value = std::getenv(name);
    return value ? value : "";
}

std::string trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return {};
    return std::string(text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1));
}

std::string display_text(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i < text.size();) {
        const auto first = static_cast<unsigned char>(text[i]);
        if (first < 128) {
            if (first == '\t' || first == '\n' || first == '\r') out += ' ';
            else if (first >= 32 && first != 127) out += text[i];
            ++i;
            continue;
        }
        const std::size_t bytes = first >= 0xC2 && first <= 0xDF ? 2 :
            first >= 0xE0 && first <= 0xEF ? 3 : first >= 0xF0 && first <= 0xF4 ? 4 : 0;
        bool valid = bytes && bytes <= text.size() - i;
        unsigned codepoint = valid ? first & ((1u << (7 - bytes)) - 1u) : 0;
        for (std::size_t j = 1; valid && j < bytes; ++j) {
            const auto next = static_cast<unsigned char>(text[i + j]);
            valid = (next & 0xC0) == 0x80;
            codepoint = (codepoint << 6) | (next & 0x3F);
        }
        valid = valid && (bytes != 3 || codepoint >= 0x800) &&
            (bytes != 4 || codepoint >= 0x10000) &&
            (codepoint < 0xD800 || codepoint > 0xDFFF) && codepoint <= 0x10FFFF;
        if (!valid) out += "�";
        else if (codepoint >= 0xA0) out.append(text.substr(i, bytes));
        i += valid ? bytes : 1;
    }
    return out;
}

Paths app_paths() {
    if (const auto root = env("BASICBOARD_HOME"); !root.empty()) {
        const fs::path base(root);
        return {base / "config.toml", base};
    }
#if defined(_WIN32)
    const auto root = env("LOCALAPPDATA");
    if (root.empty()) throw std::runtime_error("LOCALAPPDATA is unavailable");
    const fs::path dir = fs::path(root) / "BasicBoard";
    return {dir / "config.toml", dir};
#else
    const auto home = env("HOME");
#if defined(__APPLE__)
    if (home.empty()) throw std::runtime_error("HOME is unavailable");
    const auto dir = fs::path(home) / "Library" / "Application Support" / "BasicBoard";
    return {dir / "config.toml", dir};
#else
    const auto cfg = fs::path(env("XDG_CONFIG_HOME"));
    const auto data = fs::path(env("XDG_DATA_HOME"));
    if (home.empty() && (!cfg.is_absolute() || !data.is_absolute()))
        throw std::runtime_error("set HOME or both XDG application directories");
    return {(cfg.is_absolute() ? cfg : fs::path(home) / ".config") / "basicboard/config.toml",
            (data.is_absolute() ? data : fs::path(home) / ".local/share") / "basicboard"};
#endif
#endif
}

namespace {
std::string config_line(std::string_view line) {
    char quote = 0;
    bool escaped = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (escaped) { escaped = false; continue; }
        if (quote == '"' && ch == '\\') { escaped = true; continue; }
        if (quote) {
            if (ch == quote) quote = 0;
        } else if (ch == '"' || ch == '\'') {
            quote = ch;
        } else if (ch == '#') {
            return trim(line.substr(0, i));
        }
    }
    if (quote) throw std::runtime_error("unclosed string");
    return trim(line);
}

std::string read_string(std::string_view value) {
    if (value.size() < 2 || (value.front() != '\'' && value.front() != '"') ||
        value.back() != value.front())
        throw std::runtime_error("expected a quoted string");
    std::string result;
    for (std::size_t i = 1; i + 1 < value.size(); ++i) {
        char ch = value[i];
        if (ch == '\\' && value.front() == '"') {
            if (++i + 1 >= value.size() || (value[i] != '\\' && value[i] != '"'))
                throw std::runtime_error("use single quotes for literal paths");
            ch = value[i];
        } else if (ch == value.front()) {
            throw std::runtime_error("unexpected quote");
        }
        result += ch;
    }
    return result;
}

int read_int(std::string_view value, int low, int high) {
    int result{};
    const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
    if (error != std::errc{} || end != value.data() + value.size() || result < low || result > high)
        throw std::runtime_error("expected an integer from " + std::to_string(low) + " to " + std::to_string(high));
    return result;
}

bool read_bool(std::string_view value) {
    if (value == "true") return true;
    if (value == "false") return false;
    throw std::runtime_error("expected true or false");
}
}

Config load_config(const fs::path& file) {
    Config config;
    std::ifstream input(file);
    if (!input) {
        if (!fs::exists(file)) return config;
        throw std::runtime_error("could not read " + file.string());
    }
    const std::map<std::string, std::string*> strings{
        {"theme.foreground", &config.foreground}, {"theme.secondary", &config.secondary},
        {"theme.background", &config.background}, {"web.provider", &config.search},
        {"web.browser", &config.browser}, {"general.editor", &config.editor},
        {"web.google_engine_id", &config.google_engine}, {"google.client_id", &config.google_client},
        {"instagram.device", &config.instagram_device}};
    const std::map<std::string, bool*> flags{
        {"panels.tasks", &config.tasks}, {"panels.notifications", &config.notifications},
        {"panels.system", &config.system}, {"planner.twelve_hour", &config.twelve_hour},
        {"web.history", &config.search_history}, {"web.dedicated_browser", &config.dedicated_browser},
        {"notifications.previews", &config.previews}};
    std::set<std::string> seen;
    std::string line, section;
    int number = 0;
    try {
        while (std::getline(input, line)) {
            ++number;
            line = config_line(line);
            if (line.empty()) continue;
            if (line.front() == '[' && line.back() == ']') {
                section = trim(std::string_view(line).substr(1, line.size() - 2));
                continue;
            }
            const auto split = line.find('=');
            if (split == line.npos) throw std::runtime_error("expected key = value");
            const auto key = trim(std::string_view(line).substr(0, split));
            const auto full = section + "." + key;
            const auto value = trim(std::string_view(line).substr(split + 1));
            if (!seen.insert(full).second) throw std::runtime_error("duplicate setting " + full);
            if (const auto it = strings.find(full); it != strings.end()) {
                *it->second = read_string(value);
            } else if (const auto flag = flags.find(full); flag != flags.end()) {
                *flag->second = read_bool(value);
            } else if (section == "keys" && config.keys.contains(key)) {
                config.keys.at(key) = read_string(value);
            } else if (full == "planner.first_hour") {
                config.first_hour = read_int(value, 0, 23);
            } else if (full == "planner.last_hour") {
                config.last_hour = read_int(value, 1, 24);
            } else if (full == "google.sync_minutes") {
                config.sync_minutes = read_int(value, 0, 1440);
                if (config.sync_minutes && config.sync_minutes < 5) throw std::runtime_error("use 0 or at least 5");
            } else if (full == "panels.system_seconds") {
                config.system_seconds = read_int(value, 15, 3600);
            } else if (full == "instagram.refresh_seconds") {
                config.instagram_refresh_seconds = read_int(value, 0, 3600);
                if (config.instagram_refresh_seconds && config.instagram_refresh_seconds < 15)
                    throw std::runtime_error("use 0 or at least 15");
            } else {
                throw std::runtime_error("unknown setting " + full);
            }
        }
        if (input.bad()) throw std::runtime_error("could not read settings");
        if (config.last_hour <= config.first_hour) throw std::runtime_error("last_hour must follow first_hour");
        if (config.search != "browser" && config.search != "brave" && config.search != "google")
            throw std::runtime_error("web.provider must be browser, brave or google");
        if (!config.instagram_device.empty() && !valid_kde_path_component(config.instagram_device))
            throw std::runtime_error("instagram.device must be a KDE Connect device ID");
        const std::set<std::string> colors{"black", "green", "dark-green", "white", "gray",
            "cyan", "blue", "yellow", "red", "magenta", "default"};
        for (const auto* color : {&config.foreground, &config.secondary, &config.background}) {
            if (!colors.contains(*color)) throw std::runtime_error("unknown theme colour " + *color);
        }
        seen.clear();
        for (const auto& [action, key] : config.keys) {
            const std::set<std::string> function_keys{"F1", "F2", "F3", "F4", "F5", "F6",
                "F7", "F8", "F9", "F10", "F11", "F12"};
            const bool character = key.size() == 1 && key.front() > ' ' && key.front() <= '~';
            const bool reserved = character && std::string_view("cCemrdjklhqwn").find(key.front()) != std::string_view::npos;
            if ((!character && !function_keys.contains(key)) || reserved || !seen.insert(key).second)
                throw std::runtime_error("invalid or duplicate shortcut for " + action);
        }
    } catch (const std::runtime_error& error) {
        throw std::runtime_error(file.string() + " line " + std::to_string(number) + ": " + error.what());
    }
    return config;
}
}

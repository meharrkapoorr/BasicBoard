#pragma once
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

namespace board {
namespace fs = std::filesystem;

struct Paths { fs::path config, data; };

struct Config {
    std::string foreground = "green", secondary = "dark-green", background = "black";
    bool tasks = true, notifications = true, system = true;
    int first_hour = 7, last_hour = 23;
    bool twelve_hour = false;
    std::string search = "browser";
    bool search_history = true;
    std::string browser, editor, google_engine, google_client;
    std::string instagram_device;
    bool dedicated_browser = false, previews = true;
    int sync_minutes = 0, system_seconds = 30;
    int instagram_refresh_seconds = 60;
    std::map<std::string, std::string> keys{
        {"command", ":"}, {"help", "F1"}, {"planner", "F2"}, {"search", "F3"},
        {"inbox", "F4"}, {"tasks", "F5"}, {"notes", "F6"}, {"system", "F7"}};
};

Paths app_paths();
Config load_config(const fs::path& file);
std::string env(const char* name);
std::string trim(std::string_view text);
std::string display_text(std::string_view text);
}

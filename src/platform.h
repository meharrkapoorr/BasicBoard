#pragma once
#include "config.h"
#include <optional>
#include <vector>

namespace board {
bool terminal_session();
std::string secret_read(std::string_view name);
void secret_write(std::string_view name, std::string_view value);
void secret_delete(std::string_view name);
std::string read_secret_line();
bool valid_web_url(std::string_view url);
bool open_url(const Config& config, const Paths& paths, std::string_view url, bool dedicated = true);
bool copy_text(std::string_view text);
int run_editor(const Config& config, const fs::path& path);
void reap_processes();
#ifdef __linux__
std::optional<std::string> busctl_output(std::vector<std::string> args);
#endif
}

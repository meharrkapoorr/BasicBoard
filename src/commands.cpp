#include "commands.h"
#include "config.h"

#include <array>
#include <charconv>
#include <stdexcept>

namespace board {
Words split_command(std::string_view line) {
    if (line.size() > 8192) throw std::runtime_error("command exceeds 8192 bytes");
    Words out;
    std::string word;
    char quote = 0;
    bool started = false;
    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (ch == '\\' && quote != '\'' && i + 1 < line.size() &&
            (line[i + 1] == '\\' || line[i + 1] == '"' || (!quote && line[i + 1] == ' '))) {
            word += line[++i];
            started = true;
        } else if (quote) {
            if (ch == quote) quote = 0;
            else word += ch;
        } else if (ch == '"' || (ch == '\'' && !started)) {
            started = true;
            quote = ch;
        } else if (ch == ' ' || ch == '\t') {
            if (started) { out.push_back(std::move(word)); word.clear(); started = false; }
        } else {
            if (static_cast<unsigned char>(ch) < 32) throw std::runtime_error("command contains a control character");
            word += ch;
            started = true;
        }
    }
    if (quote) throw std::runtime_error("unclosed quote");
    if (started) out.push_back(std::move(word));
    return out;
}
std::string join_words(const Words& words, std::size_t from) {
    std::string result;
    for (std::size_t i = from; i < words.size(); ++i) {
        if (i > from) result += ' ';
        result += words[i];
    }
    return result;
}
std::string quote_word(std::string_view word) {
    std::string out = "\"";
    for (char ch : display_text(word)) {
        if (ch == '\\' || ch == '"') out += '\\';
        out += ch;
    }
    return out + '"';
}
int positive_id(std::string_view text) {
    int id{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), id);
    if (error != std::errc{} || end != text.data() + text.size() || id <= 0)
        throw std::runtime_error("expected a positive item number");
    return id;
}
std::string complete_command(std::string_view line) {
    constexpr std::array<std::string_view, 44> entries{
        "add ", "all-day ", "auth calendar", "auth gmail", "auth forget ", "category ",
        "clear", "copy ", "delete ", "edit ", "help", "history", "history clear", "inbox",
        "instagram", "instagram refresh",
        "move ", "note new ", "note edit ", "note show ", "note list", "note append ", "notes",
        "open ", "plan ", "plan week", "plan tomorrow", "plan full", "plan hours", "quit",
        "rename ", "resize ", "search ", "settings", "sync", "sys", "task add ", "task done ",
        "task delete ", "tasks", "today", "web ", "import ", "export "};
    if (line.empty()) return {};
    std::string prefix;
    for (auto entry : entries) {
        if (!entry.starts_with(line)) continue;
        if (prefix.empty()) prefix = entry;
        else {
            std::size_t match = 0;
            while (match < prefix.size() && match < entry.size() && prefix[match] == entry[match]) ++match;
            prefix.resize(match);
        }
    }
    return prefix.empty() ? std::string(line) : prefix;
}
}

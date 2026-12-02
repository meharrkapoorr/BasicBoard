#pragma once
#include <string>
#include <string_view>
#include <vector>

namespace board {
using Words = std::vector<std::string>;
Words split_command(std::string_view line);
std::string join_words(const Words& words, std::size_t from);
std::string quote_word(std::string_view word);
int positive_id(std::string_view text);
std::string complete_command(std::string_view line);
}

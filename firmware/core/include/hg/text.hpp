// UTF-8 character boundaries and display columns for the device's bitmap fonts.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace hg {
// Invalid input consumes one byte and yields '?', so callers always progress.
uint32_t next_character(std::string_view text, size_t& offset);
size_t text_length(std::string_view text);
std::string_view text_prefix(std::string_view text, size_t characters);

// Display columns: Chinese characters and fullwidth forms take two.
int character_columns(uint32_t codepoint);
size_t text_columns(std::string_view text);
// The longest prefix that fits in `columns`; never splits a character.
std::string_view text_prefix_columns(std::string_view text, size_t columns);
bool has_wide(std::string_view text);
}  // namespace hg

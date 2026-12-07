#include "hg/text.hpp"

namespace hg {
uint32_t next_character(std::string_view text, size_t& offset) {
  if (offset >= text.size()) return 0;
  const auto first = static_cast<uint8_t>(text[offset++]);
  if (first < 0x80) return first;
  const int bytes = first >= 0xC2 && first <= 0xDF ? 2 : first >= 0xE0 && first <= 0xEF ? 3
                    : first >= 0xF0 && first <= 0xF4 ? 4 : 0;
  if (!bytes || offset + bytes - 1 > text.size()) return '?';
  uint32_t cp = first & (0x7F >> bytes);
  for (int i = 0; i < bytes - 1; ++i) {
    const auto b = static_cast<uint8_t>(text[offset + i]);
    if ((b & 0xC0) != 0x80) return '?';
    cp = (cp << 6) | (b & 0x3F);
  }
  if ((bytes == 2 && cp < 0x80) || (bytes == 3 && cp < 0x800) || (bytes == 4 && cp < 0x10000) ||
      (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF) return '?';
  offset += bytes - 1;
  return cp;
}

size_t text_length(std::string_view text) {
  size_t offset = 0, count = 0;
  while (offset < text.size()) { next_character(text, offset); ++count; }
  return count;
}

std::string_view text_prefix(std::string_view text, size_t characters) {
  size_t offset = 0;
  while (characters-- && offset < text.size()) next_character(text, offset);
  return text.substr(0, offset);
}

int character_columns(uint32_t cp) {
  const bool wide = (cp >= 0x2E80 && cp <= 0x303E) || (cp >= 0x3040 && cp <= 0x9FFF) ||
                    (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
                    (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF01 && cp <= 0xFF60) ||
                    (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x3FFFD);
  return wide ? 2 : 1;
}

size_t text_columns(std::string_view text) {
  size_t offset = 0, columns = 0;
  while (offset < text.size()) columns += static_cast<size_t>(character_columns(next_character(text, offset)));
  return columns;
}

std::string_view text_prefix_columns(std::string_view text, size_t columns) {
  size_t offset = 0, used = 0;
  while (offset < text.size()) {
    size_t next = offset;
    const auto width = static_cast<size_t>(character_columns(next_character(text, next)));
    if (used + width > columns) break;
    used += width;
    offset = next;
  }
  return text.substr(0, offset);
}

bool has_wide(std::string_view text) {
  size_t offset = 0;
  while (offset < text.size()) {
    if (character_columns(next_character(text, offset)) > 1) return true;
  }
  return false;
}
}  // namespace hg

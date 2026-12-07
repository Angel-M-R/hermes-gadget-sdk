#pragma once

#include <cstdint>

namespace hg::font {

constexpr int kGlyphWidth = 5;
constexpr int kGlyphHeight = 7;
// Advance and line pitch at scale 1 (glyph plus one pixel of spacing).
constexpr int kCellWidth = 6;
constexpr int kCellHeight = 9;

// Row-major glyph pixels: kGlyphWidth * kGlyphHeight chars, '#' = on.
// ASCII, Spanish and pinyin accented letters and common typographic
// punctuation; unsupported characters use '?'.
const char* glyph(uint32_t codepoint);

// Chinese characters, CJK punctuation and fullwidth forms take two cells: a
// kWideSize square drawn kWideRise pixels above the line's top, so lines that
// hold them need kTallCellHeight (see Canvas::tall_line_height).
constexpr int kWideSize = 12;
constexpr int kWideRise = 2;
constexpr int kTallCellHeight = 13;
// Row-major kWideSize x kWideSize bits, MSB first, no row padding; nullptr when
// the font has no glyph (third_party/fusion_pixel/font_cjk12.cpp).
const uint8_t* wide_glyph(uint32_t codepoint);

}  // namespace hg::font

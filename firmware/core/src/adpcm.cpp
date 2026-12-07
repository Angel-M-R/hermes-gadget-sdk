#include "hg/adpcm.hpp"

#include <algorithm>

namespace hg::adpcm {
namespace {

constexpr int16_t kSteps[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
constexpr int8_t kIndexStep[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

int step_once(int code, int& predictor, int& index) {
  const int step = kSteps[index];
  int diff = step >> 3;
  if (code & 4) diff += step;
  if (code & 2) diff += step >> 1;
  if (code & 1) diff += step >> 2;
  predictor = std::clamp(code & 8 ? predictor - diff : predictor + diff, -32768, 32767);
  index = std::clamp(index + kIndexStep[code & 7], 0, 88);
  return predictor;
}

}  // namespace

size_t samples_in(const uint8_t* block, size_t len) {
  if (!block || len < kHeader || block[2] > 88 || block[3] > 1) return 0;
  const size_t nibbles = (len - kHeader) * 2;
  if (block[3] > nibbles) return 0;
  return 1 + nibbles - block[3];
}

size_t decode(const uint8_t* block, size_t len, int16_t* out, size_t max) {
  const size_t n = samples_in(block, len);
  if (n == 0 || n > max) return 0;
  int predictor = static_cast<int16_t>(block[0] | (block[1] << 8));
  int index = block[2];
  out[0] = static_cast<int16_t>(predictor);
  for (size_t i = 1; i < n; ++i) {
    const uint8_t byte = block[kHeader + (i - 1) / 2];
    const int code = (i - 1) % 2 == 0 ? byte & 0x0F : byte >> 4;
    out[i] = static_cast<int16_t>(step_once(code, predictor, index));
  }
  return n;
}

size_t block_bytes(size_t count) { return count == 0 ? 0 : kHeader + count / 2; }

size_t encode(const int16_t* samples, size_t count, uint8_t& index_io, uint8_t* out) {
  if (count == 0) return 0;
  int predictor = samples[0];
  int index = std::min<int>(index_io, 88);
  out[0] = static_cast<uint8_t>(predictor & 0xFF);
  out[1] = static_cast<uint8_t>((predictor >> 8) & 0xFF);
  out[2] = static_cast<uint8_t>(index);
  out[3] = static_cast<uint8_t>((count - 1) % 2);
  const size_t bytes = block_bytes(count);
  std::fill(out + kHeader, out + bytes, 0);
  for (size_t i = 1; i < count; ++i) {
    const int step = kSteps[index];
    int diff = samples[i] - predictor;
    int code = 0;
    if (diff < 0) { code = 8; diff = -diff; }
    if (diff >= step) { code |= 4; diff -= step; }
    if (diff >= step >> 1) { code |= 2; diff -= step >> 1; }
    if (diff >= step >> 2) code |= 1;
    step_once(code, predictor, index);
    uint8_t& byte = out[kHeader + (i - 1) / 2];
    byte |= static_cast<uint8_t>((i - 1) % 2 == 0 ? code : code << 4);
  }
  index_io = static_cast<uint8_t>(index);
  return bytes;
}

}  // namespace hg::adpcm

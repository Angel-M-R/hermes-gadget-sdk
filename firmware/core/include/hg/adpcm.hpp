#pragma once

#include <cstddef>
#include <cstdint>

namespace hg::adpcm {

// IMA ADPCM, one self-contained block per audio frame (a quarter of the bytes
// of pcm16 at the same rate). Block layout, little-endian:
//   int16  first sample
//   uint8  step index (0..88) for the codes that follow
//   uint8  padding nibbles at the end (0 or 1)
//   codes  4 bits per further sample, low nibble first
// A block decodes on its own, so a lost or skipped frame cannot desync the rest.
constexpr size_t kHeader = 4;

// Samples a block of `len` bytes holds (0 when it is malformed).
size_t samples_in(const uint8_t* block, size_t len);

// Decodes one block into `out` (room for at least samples_in() samples).
// Returns the number of samples written; 0 for a malformed block.
size_t decode(const uint8_t* block, size_t len, int16_t* out, size_t max);

// Encodes `count` samples as one block into `out` (room for block_bytes(count)),
// carrying the step index across blocks in `index`. Used by tests and tools.
size_t block_bytes(size_t count);
size_t encode(const int16_t* samples, size_t count, uint8_t& index, uint8_t* out);

}  // namespace hg::adpcm

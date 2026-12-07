#pragma once

#include <cstdint>

namespace hg {

// Decodes keys that share one ADC pin through a resistor ladder. Each key pulls
// the pin to its own voltage window; the released pin sits near the supply.
//
// Contacts bounce, and on the way up a bouncing key's voltage sweeps through
// the windows of the keys above it. So a key only counts as pressed after its
// window has held for `confirm_ms`, and once a key is held, any other reading
// (release included) must hold for `hold_ms` before the decision changes. A
// press is reported about `confirm_ms` late and a release about `hold_ms` late.
class AdcKeys {
 public:
  static constexpr int kNone = -1;
  static constexpr int kMaxKeys = 4;

  struct Config {
    uint16_t max_mv[kMaxKeys] = {};  // upper bound of each key's window, lowest first
    uint8_t count = 0;
    uint16_t released_min_mv = 0;    // at or above: released. Between: no decision
    uint16_t confirm_ms = 40, hold_ms = 120;
  };

  explicit AdcKeys(const Config& config) : config_(config) {}

  // The key a raw reading falls in, kNone when released, or -2 when the reading
  // sits in no window (a contact mid-bounce, or a voltage between windows). Two
  // keys held together are not reliably told apart: their voltage can land in
  // another key's window.
  int classify(int mv) const {
    if (mv < 0) return -2;
    if (mv >= config_.released_min_mv) return kNone;
    uint16_t low = 0;
    for (int i = 0; i < config_.count && i < kMaxKeys; ++i) {
      if (mv >= low && mv < config_.max_mv[i]) return i;
      low = config_.max_mv[i];
    }
    return -2;
  }

  // Feeds one reading. Returns true when the held key changed; `held()` is then
  // the new key, or kNone for a release.
  bool update(int mv, uint32_t now_ms) {
    const int seen = classify(mv);
    if (seen == -2) {  // ambiguous: restart the wait, keep the decision
      candidate_ = -2;
      return false;
    }
    if (seen == held_) {
      candidate_ = held_;
      return false;
    }
    if (seen != candidate_) {
      candidate_ = seen;
      since_ = now_ms;
      return false;
    }
    const uint32_t need = held_ == kNone ? config_.confirm_ms : config_.hold_ms;
    if (now_ms - since_ < need) return false;
    // From one key straight to another: release first, then press the new one
    // on a later reading once the window has held again.
    if (held_ != kNone && seen != kNone) {
      held_ = kNone;
      since_ = now_ms;
      return true;
    }
    held_ = seen;
    return true;
  }

  int held() const { return held_; }

 private:
  Config config_;
  int held_ = kNone;
  int candidate_ = kNone;
  uint32_t since_ = 0;
};

}  // namespace hg

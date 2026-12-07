#include "cw2017.hpp"

namespace hg {
namespace {

constexpr uint8_t kVersion = 0x00;
constexpr uint8_t kVcell = 0x02;    // 14-bit cell voltage, 312.5 uV per step
constexpr uint8_t kSoc = 0x04;      // integer percent; 0x05 holds 1/256 %
constexpr uint8_t kConfig = 0x08;
constexpr uint8_t kSocAlert = 0x0B;  // bit 7: the profile has been loaded
constexpr uint8_t kProfile = 0x10;

constexpr uint8_t kActive = 0x00;
constexpr uint8_t kRestart = 0x30;
constexpr uint8_t kSleep = 0xF0;
constexpr uint8_t kUpdateFlag = 0x80;

// A powered board can't read a 0 V cell, and below 2.5 V it would not run: such
// readings mean the gauge has not finished its first estimate.
constexpr uint16_t kMinPlausibleMv = 2500;

}  // namespace

bool Cw2017::restart_into(uint8_t config) {
  if (!write_(kConfig, kRestart)) return false;
  delay_(20);
  if (!write_(kConfig, config)) return false;
  delay_(10);
  return true;
}

bool Cw2017::profile_matches(bool& matches) {
  matches = false;
  uint8_t value = 0;
  if (!reg(kSocAlert, value)) return false;
  if (!(value & kUpdateFlag)) return true;
  for (size_t i = 0; i < kProfileSize; ++i) {
    if (!reg(static_cast<uint8_t>(kProfile + i), value)) return false;
    if (value != (*profile_)[i]) return true;
  }
  matches = true;
  return true;
}

bool Cw2017::write_profile() {
  const Profile& profile = *profile_;
  bool ok = restart_into(kSleep);
  for (size_t i = 0; ok && i < kProfileSize; ++i) ok = write_(static_cast<uint8_t>(kProfile + i), profile[i]);
  uint8_t value = 0;
  for (size_t i = 0; ok && i < kProfileSize; ++i)
    ok = reg(static_cast<uint8_t>(kProfile + i), value) && value == profile[i];
  ok = ok && reg(kSocAlert, value) && write_(kSocAlert, value | kUpdateFlag);
  // Woken again even after a failure, so the gauge never stays asleep.
  const bool awake = restart_into(kActive);
  return ok && awake;
}

Cw2017::Begin Cw2017::begin(uint32_t ready_ms) {
  uint8_t value = 0;
  if (!reg(kVersion, value)) return Begin::Absent;
  if (!profile_) return Begin::Failed;
  bool matches = false;
  if (!profile_matches(matches)) return Begin::Failed;
  Begin result = Begin::Matched;
  if (!matches) {
    if (!write_profile()) return Begin::Failed;
    result = Begin::Written;
  } else {
    if (!reg(kConfig, value)) return Begin::Failed;
    if (value != kActive && !restart_into(kActive)) return Begin::Failed;
  }
  for (uint32_t waited = 0; waited < ready_ms; waited += 100) {
    delay_(100);
    const auto mv = millivolts();
    if (percent() && mv && *mv >= kMinPlausibleMv) break;
  }
  return result;
}

std::optional<uint8_t> Cw2017::percent() {
  uint8_t b[2] = {};
  if (!read_(kSoc, b, sizeof(b)) || b[0] > 100) return std::nullopt;  // 0xFF while not ready
  return b[0];
}

std::optional<uint16_t> Cw2017::millivolts() {
  uint8_t b[2] = {};
  if (!read_(kVcell, b, sizeof(b))) return std::nullopt;
  const uint32_t raw = ((static_cast<uint32_t>(b[0]) << 8) | b[1]) & 0x3FFF;
  return static_cast<uint16_t>(raw * 3125 / 10000);
}

std::optional<PowerStatus> Cw2017::read() {
  const auto mv = millivolts();
  if (!mv) return std::nullopt;
  PowerStatus status;
  if (*mv >= kMinPlausibleMv) {
    status.battery_present = true;
    status.battery_mv = *mv;
    status.battery_percent = percent();
  }
  return status;
}

}  // namespace hg

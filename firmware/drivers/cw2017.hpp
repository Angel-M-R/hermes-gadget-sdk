#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

#include "hg/hal.hpp"

namespace hg {

// CellWise CW2017 fuel gauge. Its state of charge is only right once the
// battery's 80-byte profile is loaded: begin() compares the chip's copy with
// the board's profile and writes it, in sleep mode, only when they differ.
// The register sequence follows FoloToy's AI Passport board support package
// (MIT), which tunes it for that board's 500 mAh cell.
//
// The gauge reports the cell, not the charger: charging and external power
// stay unknown.
class Cw2017 final : public Power {
 public:
  static constexpr uint8_t kAddress = 0x63;
  static constexpr size_t kProfileSize = 80;
  using Read = std::function<bool(uint8_t reg, uint8_t* data, size_t len)>;
  using Write = std::function<bool(uint8_t reg, uint8_t value)>;
  using Delay = std::function<void(uint32_t ms)>;
  using Profile = uint8_t[kProfileSize];

  // The profile's length is part of its type, so a short table doesn't compile.
  Cw2017(Read read, Write write, Delay delay, const Profile* profile)
      : read_(std::move(read)), write_(std::move(write)), delay_(std::move(delay)), profile_(profile) {}

  enum class Begin : uint8_t {
    Absent,         // no answer from the chip
    Failed,         // the profile could not be read, written or verified
    Matched,        // the chip already held the profile
    Written,        // the profile was written and verified
  };
  // Checks the profile and wakes the gauge. Waits up to `ready_ms` for the
  // first plausible reading; a gauge still settling then keeps working.
  Begin begin(uint32_t ready_ms = 5000);

  std::optional<PowerStatus> read() override;
  bool can_power_off() const override { return false; }
  bool power_off() override { return false; }

  std::optional<uint8_t> percent();
  std::optional<uint16_t> millivolts();

 private:
  bool reg(uint8_t r, uint8_t& value) { return read_(r, &value, 1); }
  bool restart_into(uint8_t config);
  bool profile_matches(bool& matches);
  bool write_profile();

  Read read_;
  Write write_;
  Delay delay_;
  const Profile* profile_;
};

}  // namespace hg

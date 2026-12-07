#include <array>
#include <vector>

#include "check.hpp"
#include "cw2017.hpp"

namespace {

// A CW2017 as registers: reads copy them, writes set them, and a write to the
// register in `fail_reg` fails.
struct FakeGauge {
  std::array<uint8_t, 256> regs{};
  int fail_reg = -1;
  std::vector<std::pair<uint8_t, uint8_t>> writes;
  hg::Cw2017::Profile profile{};

  FakeGauge() {
    for (size_t i = 0; i < hg::Cw2017::kProfileSize; ++i) profile[i] = static_cast<uint8_t>(0x40 + i);
    set_mv(3800);
    regs[0x04] = 64;  // SoC
  }
  void set_mv(uint32_t mv) {
    const uint32_t raw = mv * 10000 / 3125;
    regs[0x02] = static_cast<uint8_t>(raw >> 8);
    regs[0x03] = static_cast<uint8_t>(raw);
  }
  hg::Cw2017 chip() {
    return hg::Cw2017(
        [this](uint8_t reg, uint8_t* out, size_t n) {
          for (size_t i = 0; i < n; ++i) out[i] = regs[static_cast<uint8_t>(reg + i)];
          return true;
        },
        [this](uint8_t reg, uint8_t value) {
          if (reg == fail_reg) return false;
          writes.emplace_back(reg, value);
          regs[reg] = value;
          return true;
        },
        [](uint32_t) {}, &profile);
  }
};

constexpr uint8_t kConfig = 0x08, kSocAlert = 0x0B, kProfile = 0x10;

}  // namespace

TEST("CW2017: a gauge without the board's profile gets it written, verified and woken") {
  FakeGauge g;
  g.regs[kConfig] = 0xF0;  // asleep, as a fresh chip is
  auto chip = g.chip();
  CHECK(chip.begin(0) == hg::Cw2017::Begin::Written);
  for (size_t i = 0; i < hg::Cw2017::kProfileSize; ++i) CHECK_EQ(g.regs[kProfile + i], g.profile[i]);
  CHECK(g.regs[kSocAlert] & 0x80);    // the "profile loaded" flag
  CHECK_EQ(g.regs[kConfig], uint8_t(0x00));  // active
}

TEST("CW2017: a gauge that already holds the profile is only woken, never rewritten") {
  FakeGauge g;
  for (size_t i = 0; i < hg::Cw2017::kProfileSize; ++i) g.regs[kProfile + i] = g.profile[i];
  g.regs[kSocAlert] = 0x80;
  g.regs[kConfig] = 0xF0;
  auto chip = g.chip();
  CHECK(chip.begin(0) == hg::Cw2017::Begin::Matched);
  for (const auto& [reg, value] : g.writes) CHECK(reg < kProfile || reg >= kProfile + hg::Cw2017::kProfileSize);
  CHECK_EQ(g.regs[kConfig], uint8_t(0x00));
}

TEST("CW2017: a failed profile write still leaves the gauge awake") {
  FakeGauge g;
  g.fail_reg = kProfile + 7;
  auto chip = g.chip();
  CHECK(chip.begin(0) == hg::Cw2017::Begin::Failed);
  CHECK_EQ(g.regs[kConfig], uint8_t(0x00));
}

TEST("CW2017: readings report the cell, and nothing about the charger") {
  FakeGauge g;
  auto chip = g.chip();
  auto p = chip.read();
  CHECK(p.has_value());
  CHECK(p->battery_present == true);
  CHECK(p->battery_mv.has_value() && *p->battery_mv >= 3799 && *p->battery_mv <= 3800);
  CHECK(p->battery_percent == uint8_t(64));
  CHECK(!p->external_power && !p->charging);

  g.regs[0x04] = 0xFF;  // not ready yet
  CHECK(!chip.read()->battery_percent);
  g.set_mv(0);  // the first estimate isn't in: no battery claims at all
  p = chip.read();
  CHECK(!p->battery_present && !p->battery_mv && !p->battery_percent);
}

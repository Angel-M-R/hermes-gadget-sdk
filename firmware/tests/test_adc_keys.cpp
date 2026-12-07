#include "adc_keys.hpp"
#include "check.hpp"

namespace {

// The FoloToy AI Passport's ladder: UP ~0 mV, DOWN ~300 mV, OK ~595 mV, released ~3.3 V.
hg::AdcKeys passport() {
  hg::AdcKeys::Config c;
  c.max_mv[0] = 150;
  c.max_mv[1] = 447;
  c.max_mv[2] = 1900;
  c.count = 3;
  c.released_min_mv = 1900;
  return hg::AdcKeys(c);
}

// Feeds `mv` every 10 ms for `ms`; returns how many times the held key changed.
int hold(hg::AdcKeys& keys, int mv, uint32_t& now, uint32_t ms) {
  int changes = 0;
  for (uint32_t end = now + ms; now < end; now += 10) changes += keys.update(mv, now);
  return changes;
}

}  // namespace

TEST("ADC keys: a press counts after confirm_ms, a release after hold_ms") {
  auto keys = passport();
  uint32_t now = 0;
  CHECK_EQ(hold(keys, 3300, now, 100), 0);
  CHECK_EQ(hold(keys, 300, now, 30), 0);  // DOWN, not yet confirmed
  CHECK_EQ(hold(keys, 300, now, 30), 1);
  CHECK_EQ(keys.held(), 1);
  CHECK_EQ(hold(keys, 3300, now, 100), 0);  // released, not yet for hold_ms
  CHECK_EQ(hold(keys, 3300, now, 40), 1);
  CHECK_EQ(keys.held(), hg::AdcKeys::kNone);
}

TEST("ADC keys: a bounce sweeping through other windows never presses them") {
  auto keys = passport();
  uint32_t now = 0;
  // UP bouncing on its way down: brief readings in OK's and DOWN's windows.
  for (int mv : {600, 300, 0, 3300, 300, 0}) CHECK(!keys.update(mv, now += 10));
  CHECK_EQ(hold(keys, 0, now, 60), 1);
  CHECK_EQ(keys.held(), 0);
  // Released: the pin rises through DOWN and OK; only the release is reported.
  int changes = 0;
  for (int mv : {300, 600, 3300}) changes += keys.update(mv, now += 10);
  changes += hold(keys, 3300, now, 200);
  CHECK_EQ(changes, 1);
  CHECK_EQ(keys.held(), hg::AdcKeys::kNone);
}

TEST("ADC keys: from one key straight to another releases first, then presses") {
  auto keys = passport();
  uint32_t now = 0;
  hold(keys, 0, now, 60);
  CHECK_EQ(keys.held(), 0);
  CHECK_EQ(hold(keys, 595, now, 130), 1);  // UP's release
  CHECK_EQ(keys.held(), hg::AdcKeys::kNone);
  CHECK_EQ(hold(keys, 595, now, 60), 1);   // then OK's press
  CHECK_EQ(keys.held(), 2);
}

TEST("ADC keys: readings between windows or failed reads make no decision") {
  auto keys = passport();
  uint32_t now = 0;
  CHECK_EQ(keys.classify(-1), -2);
  CHECK_EQ(keys.classify(2500), hg::AdcKeys::kNone);
  hg::AdcKeys::Config c;
  c.max_mv[0] = 100;
  c.count = 1;
  c.released_min_mv = 2000;
  hg::AdcKeys gap(c);
  CHECK_EQ(gap.classify(1000), -2);  // above the only window, below released
  CHECK_EQ(hold(gap, 1000, now, 300), 0);
  CHECK_EQ(hold(keys, -1, now, 300), 0);
  CHECK_EQ(keys.held(), hg::AdcKeys::kNone);
}

TEST("ADC keys: a count above kMaxKeys reads only the windows that exist") {
  hg::AdcKeys::Config c;
  c.max_mv[0] = 100;
  c.max_mv[1] = 200;
  c.max_mv[2] = 300;
  c.max_mv[3] = 400;
  c.count = 9;
  c.released_min_mv = 2000;
  hg::AdcKeys keys(c);
  CHECK_EQ(keys.classify(350), 3);
  CHECK_EQ(keys.classify(1000), -2);
}

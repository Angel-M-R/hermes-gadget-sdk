// Active-low push buttons, polled from the app task with a short debounce.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include "driver/gpio.h"

namespace hgp {
namespace {
constexpr uint8_t kDebounceTicks = 3;  // 3 polls at ~10 ms
}

void Buttons::begin(const ButtonConfig& cfg) {
  const int gpios[4] = {cfg.talk, cfg.cancel, cfg.up, cfg.down};
  const hg::Button ids[4] = {hg::Button::Talk, hg::Button::Cancel, hg::Button::Up, hg::Button::Down};
  for (int i = 0; i < 4; ++i) {
    buttons_[i].gpio = gpios[i];
    buttons_[i].id = ids[i];
    if (gpios[i] < 0) continue;
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << gpios[i];
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    gpio_config(&io);
  }
}

void Buttons::poll(hg::App& app) {
  for (auto& b : buttons_) {
    if (b.gpio < 0) continue;
    bool down = gpio_get_level(static_cast<gpio_num_t>(b.gpio)) == 0;
    if (down == b.pressed) {
      b.stable = 0;
      continue;
    }
    if (++b.stable >= kDebounceTicks) {
      b.pressed = down;
      b.stable = 0;
      app.on_button(b.id, down);
    }
  }
}

}  // namespace hgp

// ---------------------------------------------------------------------------
// Keys on one ADC pin (see AdcButtons in port.hpp).

#include "driver/gpio.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"

namespace hgp {
namespace {
const char* kAdcTag = "hg.keys";
constexpr uint32_t kLongPressMs = 700;

hg::Button button_of(AdcKeysConfig::Role role) {
  switch (role) {
    case AdcKeysConfig::Talk: return hg::Button::Talk;
    case AdcKeysConfig::Cancel: return hg::Button::Cancel;
    case AdcKeysConfig::Up: return hg::Button::Up;
    case AdcKeysConfig::Down: return hg::Button::Down;
  }
  return hg::Button::Talk;
}
const char* role_name(AdcKeysConfig::Role role) {
  switch (role) {
    case AdcKeysConfig::Talk: return "TALK";
    case AdcKeysConfig::Cancel: return "CANCEL";
    case AdcKeysConfig::Up: return "UP";
    case AdcKeysConfig::Down: return "DOWN";
  }
  return "?";
}
}  // namespace

bool AdcButtons::begin(const AdcKeysConfig& cfg) {
  cfg_ = cfg;
  if (cfg.gpio < 0 || cfg.count == 0 || cfg.count > hg::AdcKeys::kMaxKeys) return false;
  adc_unit_t unit;
  if (adc_oneshot_io_to_channel(cfg.gpio, &unit, &channel_) != ESP_OK || unit != ADC_UNIT_1) {
    ESP_LOGE(kAdcTag, "GPIO %d is not an ADC1 pin", cfg.gpio);
    return false;
  }
  adc_oneshot_unit_init_cfg_t unit_cfg = {};
  unit_cfg.unit_id = ADC_UNIT_1;
  if (adc_oneshot_new_unit(&unit_cfg, &adc_) != ESP_OK) return false;
  adc_oneshot_chan_cfg_t chan = {};
  chan.atten = ADC_ATTEN_DB_12;
  chan.bitwidth = ADC_BITWIDTH_DEFAULT;
  if (adc_oneshot_config_channel(adc_, channel_, &chan) != ESP_OK) return false;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
  adc_cali_curve_fitting_config_t cali = {};
  cali.unit_id = ADC_UNIT_1;
  cali.chan = channel_;
  cali.atten = ADC_ATTEN_DB_12;
  cali.bitwidth = ADC_BITWIDTH_DEFAULT;
  if (adc_cali_create_scheme_curve_fitting(&cali, &calibration_) != ESP_OK) calibration_ = nullptr;
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
  adc_cali_line_fitting_config_t cali = {};
  cali.unit_id = ADC_UNIT_1;
  cali.atten = ADC_ATTEN_DB_12;
  cali.bitwidth = ADC_BITWIDTH_DEFAULT;
  if (adc_cali_create_scheme_line_fitting(&cali, &calibration_) != ESP_OK) calibration_ = nullptr;
#endif
  if (!calibration_) {
    // The windows are in millivolts: an uncalibrated reading could land a key in
    // its neighbour's window, so the keys stay off rather than misfire.
    ESP_LOGE(kAdcTag, "no ADC calibration on this chip; keys disabled");
    return false;
  }
  hg::AdcKeys::Config k;
  for (int i = 0; i < cfg.count && i < hg::AdcKeys::kMaxKeys; ++i) k.max_mv[i] = cfg.keys[i].max_mv;
  k.count = cfg.count;
  k.released_min_mv = cfg.released_min_mv;
  k.confirm_ms = cfg.confirm_ms;
  k.hold_ms = cfg.hold_ms;
  keys_.emplace(k);
  ESP_LOGI(kAdcTag, "%u keys on GPIO %d, now reading %d mV", cfg.count, cfg.gpio, read_mv());
  return true;
}

int AdcButtons::read_mv() {
  int raw = 0, mv = 0;
  if (adc_oneshot_read(adc_, channel_, &raw) != ESP_OK) return -1;
  if (adc_cali_raw_to_voltage(calibration_, raw, &mv) != ESP_OK) return -1;
  return mv;
}

void AdcButtons::pressed(hg::App& app, AdcKeysConfig::Role role, uint32_t now_ms) {
  down_at_ = now_ms;
  long_fired_ = false;
  if (role == AdcKeysConfig::Talk || role == AdcKeysConfig::Cancel) app.on_button(button_of(role), true);
}

void AdcButtons::released(hg::App& app, AdcKeysConfig::Role role) {
  switch (role) {
    case AdcKeysConfig::Talk:
    case AdcKeysConfig::Cancel:
      app.on_button(button_of(role), false);
      break;
    case AdcKeysConfig::Down:
      if (long_fired_) {
        app.on_button(hg::Button::Cancel, false);
        break;
      }
      [[fallthrough]];
    case AdcKeysConfig::Up:
      if (long_fired_) break;
      app.on_button(button_of(role), true);
      app.on_button(button_of(role), false);
      break;
  }
}

void AdcButtons::poll(hg::App& app, uint32_t now_ms) {
  if (!keys_) return;
  const int mv = read_mv();
  if (!armed_) {
    // Wait for a release first: the key that picked this firmware at power-on
    // is still down.
    if (keys_->classify(mv) == hg::AdcKeys::kNone) armed_ = true;
    return;
  }
  if (keys_->update(mv, now_ms)) {
    const int key = keys_->held();
    // Which key, and the voltage that decided it: a misread key shows here.
    if (held_ >= 0) ESP_LOGI(kAdcTag, "%s up at %d mV", role_name(cfg_.keys[held_].role), mv);
    if (key >= 0) ESP_LOGI(kAdcTag, "%s down at %d mV", role_name(cfg_.keys[key].role), mv);
    if (held_ >= 0) released(app, cfg_.keys[held_].role);
    held_ = key;
    if (held_ >= 0) pressed(app, cfg_.keys[held_].role, now_ms);
  }
  if (held_ < 0 || long_fired_ || now_ms - down_at_ < kLongPressMs) return;
  const auto role = cfg_.keys[held_].role;
  if (role == AdcKeysConfig::Down) {
    ESP_LOGI(kAdcTag, "DOWN held: cancel (%d mV)", mv);
    long_fired_ = true;
    app.on_button(hg::Button::Cancel, true);  // held on: the core's long CANCEL starts a new session
  } else if (role == AdcKeysConfig::Up) {
    long_fired_ = true;
    if (!app.settings_open()) app.open_settings();
  }
}

}  // namespace hgp

// Chips without an RGB LCD peripheral: no RGB display, so a board that asks for
// one runs headless and says why.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

namespace hgp {

bool RgbDisplay::begin(const LcdConfig& cfg, i2c_master_bus_handle_t) {
  cfg_ = cfg;
  ESP_LOGE("hg.lcd.rgb", "RGB panels need a chip with an RGB LCD peripheral (ESP32-S3)");
  return false;
}

hg::DisplayInfo RgbDisplay::info() const { return {}; }
void RgbDisplay::flush(uint16_t, uint16_t) {}
void RgbDisplay::set_backlight(uint8_t) {}

}  // namespace hgp

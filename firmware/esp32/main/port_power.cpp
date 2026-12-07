#include "port.hpp"

#include "esp_log.h"
#include "freertos/task.h"

namespace hgp {

bool AxpPower::begin(i2c_master_bus_handle_t bus) {
  if (!bus || i2c_master_probe(bus, 0x34, 50) != ESP_OK) return false;
  i2c_device_config_t cfg = {};
  cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  cfg.device_address = 0x34;
  cfg.scl_speed_hz = 400000;
  if (i2c_master_bus_add_device(bus, &cfg, &dev_) != ESP_OK) return false;
  chip_ = std::make_unique<hg::Axp2101>(
      [this](uint8_t reg, uint8_t* data, size_t size) {
        return i2c_master_transmit_receive(dev_, &reg, 1, data, size, 50) == ESP_OK;
      },
      [this](uint8_t reg, uint8_t value) {
        const uint8_t data[] = {reg, value};
        return i2c_master_transmit(dev_, data, sizeof(data), 50) == ESP_OK;
      });
  if (!chip_->read()) {
    chip_.reset();
    i2c_master_bus_rm_device(dev_);
    dev_ = nullptr;
    return false;
  }
  ESP_LOGI("hg.power", "AXP2101 reporting ready; charging and supply settings unchanged");
  return true;
}

void AxpPower::use_power_key() {
  key_ = chip_ && chip_->enable_key_press();
  if (!key_) ESP_LOGW("hg.power", "can't enable the PWR key's short press on the AXP2101");
}

}  // namespace hgp

namespace hgp {

bool Cw2017Power::begin(i2c_master_bus_handle_t bus, const hg::Cw2017::Profile* profile) {
  if (!bus) return false;
  if (i2c_master_probe(bus, hg::Cw2017::kAddress, 50) != ESP_OK) {
    ESP_LOGW("hg.power", "CW2017 fuel gauge not found at 0x%02X", hg::Cw2017::kAddress);
    return false;
  }
  i2c_device_config_t cfg = {};
  cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  cfg.device_address = hg::Cw2017::kAddress;
  cfg.scl_speed_hz = 100000;
  if (i2c_master_bus_add_device(bus, &cfg, &dev_) != ESP_OK) return false;
  chip_ = std::make_unique<hg::Cw2017>(
      [this](uint8_t reg, uint8_t* data, size_t size) {
        return i2c_master_transmit_receive(dev_, &reg, 1, data, size, 100) == ESP_OK;
      },
      [this](uint8_t reg, uint8_t value) {
        const uint8_t data[] = {reg, value};
        return i2c_master_transmit(dev_, data, sizeof(data), 100) == ESP_OK;
      },
      [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }, profile);
  const auto result = chip_->begin(1000);
  if (result == hg::Cw2017::Begin::Absent || result == hg::Cw2017::Begin::Failed) {
    ESP_LOGE("hg.power", "CW2017 fuel gauge %s", result == hg::Cw2017::Begin::Absent ? "not answering" : "profile check failed");
    chip_.reset();
    i2c_master_bus_rm_device(dev_);
    dev_ = nullptr;
    return false;
  }
  const auto pct = chip_->percent();
  const auto mv = chip_->millivolts();
  ESP_LOGI("hg.power", "CW2017 ready (profile %s): %d%%, %d mV",
           result == hg::Cw2017::Begin::Written ? "written" : "matched", pct ? *pct : -1, mv ? *mv : -1);
  return true;
}

}  // namespace hgp

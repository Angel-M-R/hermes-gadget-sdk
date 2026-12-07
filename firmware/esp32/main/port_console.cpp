// Serial console: every line goes to hg::App::console() on the app task, so the
// same commands work here, in the simulator and from `hermes-gadget provision`.
// The one exception is `wifi-scan`, which waits for the radio here, on the
// console task, so the app keeps running meanwhile; `help` lists it through
// DeviceProfile::extra_commands.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include <cstdio>
#include <string>

#include "esp_console.h"
#include "esp_log.h"
#include "sdkconfig.h"

namespace hgp::console {
namespace {

const char* TAG = "hg.console";

int run(int argc, char** argv) {
  std::string line;
  for (int i = 0; i < argc; ++i) {
    if (i) line.push_back(' ');
    line += argv[i];
  }
  // The app task answers on its own time. The slot outlives this function
  // if that answer comes after the wait below gave up.
  ConsoleRequest* req = ConsoleRequest::create();
  if (!events::post(EventType::Console, line.data(), line.size(), 0, req)) {
    req->release();  // nobody will answer: drop the app task's share too
    std::printf("@error device busy\n");
  } else if (!req->wait(3000)) {
    std::printf("@error device busy\n");
  } else {
    std::printf("%s\n", req->reply().c_str());
  }
  req->release();
  return 0;
}

int scan(int, char**) {
  if (!wifi_scan_begin()) { std::printf("@error the radio is busy; try again\n"); return 0; }
  for (int waited = 0; waited < 10000 && wifi_scanning(); waited += 100) vTaskDelay(pdMS_TO_TICKS(100));
  std::printf("@networks %s\n", wifi_scan_json().c_str());
  return 0;
}

}  // namespace

void begin() {
  static const char* const kCommands[] = {"help",      "status", "diag",   "get",         "set",       "say",
                                          "talk",      "release", "cancel", "new-session", "reconnect", "forget-key",
                                          "factory-reset", "settings", "wifi-setup"};
  for (const char* name : kCommands) {
    esp_console_cmd_t cmd = {};
    cmd.command = name;
    cmd.help = "Hermes Gadget command (see: help)";
    cmd.func = &run;
    esp_console_cmd_register(&cmd);
  }
  esp_console_cmd_t scan_cmd = {};
  scan_cmd.command = "wifi-scan";
  scan_cmd.help = "List nearby Wi-Fi networks (as the phone setup page does)";
  scan_cmd.func = &scan;
  esp_console_cmd_register(&scan_cmd);
  esp_console_repl_t* repl = nullptr;
  esp_console_repl_config_t repl_cfg = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
  repl_cfg.prompt = "gadget>";
  repl_cfg.max_cmdline_length = 256;
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
  esp_console_dev_usb_serial_jtag_config_t dev = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&dev, &repl_cfg, &repl));
#elif CONFIG_ESP_CONSOLE_USB_CDC
  esp_console_dev_usb_cdc_config_t dev = ESP_CONSOLE_DEV_CDC_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_console_new_repl_usb_cdc(&dev, &repl_cfg, &repl));
#else
  esp_console_dev_uart_config_t dev = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_console_new_repl_uart(&dev, &repl_cfg, &repl));
#endif
  ESP_ERROR_CHECK(esp_console_start_repl(repl));
  ESP_LOGI(TAG, "console ready (type: help)");
}

}  // namespace hgp::console

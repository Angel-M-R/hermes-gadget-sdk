// Diagnostics for bug reports: a RAM copy of recent log lines, a boot summary,
// and the port's half of the console's `diag` report.
#include "port.hpp"  // first: pulls in FreeRTOS.h ahead of task.h/queue.h

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <vector>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_private/panic_internal.h"
#include "freertos/task.h"
#include "i2c_scan.hpp"
#include "sdkconfig.h"
#if CONFIG_IDF_TARGET_ARCH_RISCV
#include "riscv/rvruntime-frames.h"
#elif CONFIG_IDF_TARGET_ARCH_XTENSA
#include "esp_cpu_utils.h"
#include "xtensa_context.h"
#endif

namespace hgp::diag {
namespace {

const char* TAG = "hg.diag";
constexpr size_t kLineBytes = 192;  // longer log lines are cut in the copy, never on the console

char* g_ring = nullptr;
size_t g_cap = 0;
size_t g_head = 0;  // next byte to write
bool g_wrapped = false;
SemaphoreHandle_t g_lock = nullptr;
vprintf_like_t g_next = nullptr;
char g_line[kLineBytes];
Parts g_parts;

// What the panic handler saw, kept in RTC memory that a restart leaves alone,
// so the next boot can report a crash that happened away from a USB cable.
constexpr uint32_t kCrashMagic = 0x48474352;  // "HGCR"
constexpr size_t kCrashLog = 768;
struct CrashRecord {
  uint32_t magic;
  uint32_t pc, ra, sp, cause, value;
  char reason[96];
  char task[16];
  uint32_t log_len;
  char log[kCrashLog];
};
RTC_NOINIT_ATTR CrashRecord g_crash;
bool g_have_crash = false;
CrashRecord g_last;  // the previous boot's record, copied out of RTC memory at begin()

void copy_str(char* dst, size_t cap, const char* src) {
  size_t i = 0;
  for (; src && src[i] && i + 1 < cap; ++i) dst[i] = src[i];
  dst[i] = 0;
}

void ring_put(char c) {
  g_ring[g_head] = c;
  if (++g_head == g_cap) {
    g_head = 0;
    g_wrapped = true;
  }
}

// Every ESP_LOG line passes through here on its way to the console.
int capture(const char* fmt, va_list args) {
  // Never wait: a line logged while another task holds the copy still reaches the console.
  if (g_ring && !xPortInIsrContext() && xSemaphoreTake(g_lock, 0) == pdTRUE) {
    va_list copy;
    va_copy(copy, args);
    int n = std::vsnprintf(g_line, sizeof(g_line), fmt, copy);
    va_end(copy);
    if (n > 0) {
      size_t len = std::min(static_cast<size_t>(n), sizeof(g_line) - 1);
      bool escape = false;  // drop colour codes
      for (size_t i = 0; i < len; ++i) {
        char c = g_line[i];
        if (c == '\x1b') escape = true;
        else if (escape) escape = c != 'm';
        else ring_put(c);
      }
      if (len < static_cast<size_t>(n)) ring_put('\n');
    }
    xSemaphoreGive(g_lock);
  }
  return g_next ? g_next(fmt, args) : std::vprintf(fmt, args);
}

const char* reset_reason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power-on";
    case ESP_RST_EXT: return "reset pin";
    case ESP_RST_SW: return "software restart";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "interrupt watchdog";
    case ESP_RST_TASK_WDT: return "task watchdog";
    case ESP_RST_WDT: return "watchdog";
    case ESP_RST_DEEPSLEEP: return "deep sleep";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_SDIO: return "SDIO";
    default: return "other";
  }
}

unsigned kb(size_t bytes) { return static_cast<unsigned>(bytes / 1024); }

hg::json::Value memory() {
  hg::json::Value m = hg::json::Value::object();
  m.set("internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL))
      .set("internal_min_free", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL))
      .set("internal_largest", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL))
      .set("dma_free", heap_caps_get_free_size(MALLOC_CAP_DMA))
      .set("dma_largest", heap_caps_get_largest_free_block(MALLOC_CAP_DMA))
      .set("psram_total", heap_caps_get_total_size(MALLOC_CAP_SPIRAM))
      .set("psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  return m;
}

hg::json::Value wifi() {
  hg::json::Value w = hg::json::Value::object();
  wifi_ap_record_t ap = {};
  bool joined = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
  w.set("joined", joined);
  if (joined) {
    w.set("ssid", reinterpret_cast<const char*>(ap.ssid)).set("rssi", ap.rssi).set("channel", ap.primary);
  }
  esp_netif_ip_info_t ip = {};
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (sta && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ip.ip));
    w.set("ip", buf);
  }
  return w;
}

// Which addresses answer on the board's I2C bus: the quickest way to tell a
// dead or unpowered chip from a driver problem.
hg::json::Value i2c_scan() {
  hg::json::Value found = hg::json::Value::array();
  if (!g_parts.i2c) return found;
  struct Ops {
    i2c_master_bus_handle_t bus;
    hg::i2c_scan::Probe probe(uint16_t addr) {
      // One limit covers the wait for the bus and for the transfer. 50 ms as in
      // the drivers: at the 100 Hz tick, 10 ms is a single tick, which can run
      // out mid-transfer.
      esp_err_t err = i2c_master_probe(bus, addr, 50);
      if (err == ESP_OK) return hg::i2c_scan::Probe::Ack;
      return err == ESP_ERR_TIMEOUT ? hg::i2c_scan::Probe::Timeout : hg::i2c_scan::Probe::Nack;
    }
    void pause() { vTaskDelay(pdMS_TO_TICKS(20)); }
    uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
  } ops{g_parts.i2c};
  for (const std::string& entry : hg::i2c_scan::scan(ops)) found.push(entry);
  return found;
}

hg::json::Value stacks() {
  hg::json::Value out = hg::json::Value::array();
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
  std::vector<TaskStatus_t> tasks(uxTaskGetNumberOfTasks() + 4);
  tasks.resize(uxTaskGetSystemState(tasks.data(), tasks.size(), nullptr));
  // Closest to overflowing first.
  std::sort(tasks.begin(), tasks.end(),
            [](const TaskStatus_t& a, const TaskStatus_t& b) { return a.usStackHighWaterMark < b.usStackHighWaterMark; });
  for (const auto& t : tasks) {
    hg::json::Value o = hg::json::Value::object();
    o.set("name", t.pcTaskName).set("stack_free", static_cast<unsigned>(t.usStackHighWaterMark));
    out.push(o);
  }
#endif
  return out;
}

}  // namespace

void begin() {
  if (g_crash.magic == kCrashMagic && g_crash.log_len <= kCrashLog) {
    g_last = g_crash;
    g_have_crash = true;
  }
  g_crash.magic = 0;
  // A few KB of history is enough for a first boot and the minutes before a fault.
  size_t cap = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) ? 8 * 1024 : 2 * 1024;
  g_ring = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (!g_ring) g_ring = static_cast<char*>(heap_caps_malloc(cap, MALLOC_CAP_8BIT));
  g_lock = xSemaphoreCreateMutex();
  if (!g_ring || !g_lock) {
    ESP_LOGW(TAG, "no memory for the log copy; diag log stays empty");
    g_ring = nullptr;
    return;
  }
  g_cap = cap;
  g_next = esp_log_set_vprintf(&capture);
}

void set_parts(const Parts& parts) { g_parts = parts; }

void log_boot_summary() {
  const esp_app_desc_t* app = esp_app_get_description();
  ESP_LOGI(TAG, "reset reason: %s; built %s %s with ESP-IDF %s", reset_reason(), app->date, app->time,
           app->idf_ver);
  ESP_LOGI(TAG, "memory: internal %u KB free (largest block %u KB), DMA %u KB, PSRAM %u KB of %u KB",
           kb(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)), kb(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)),
           kb(heap_caps_get_free_size(MALLOC_CAP_DMA)), kb(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)),
           kb(heap_caps_get_total_size(MALLOC_CAP_SPIRAM)));
  ESP_LOGI(TAG, "parts: display %s, microphone %s, speaker %s, touch %s, key %s", g_parts.display, g_parts.mic,
           g_parts.speaker, g_parts.touch ? "yes" : "no", g_parts.key ? "yes" : "no");
}

void report(hg::json::Value& r) {
  const esp_app_desc_t* app = esp_app_get_description();
  char elf[17];
  for (int i = 0; i < 8; ++i) std::snprintf(elf + 2 * i, 3, "%02x", app->app_elf_sha256[i]);
  hg::json::Value build = hg::json::Value::object();
  build.set("idf", app->idf_ver).set("date", app->date).set("time", app->time).set("elf_sha256", elf);
  hg::json::Value parts = hg::json::Value::object();
  parts.set("display", g_parts.display)
      .set("microphone", g_parts.mic)
      .set("speaker", g_parts.speaker)
      .set("touch", g_parts.touch)
      .set("key", g_parts.key);
  r.set("build", build)
      .set("uptime_s", static_cast<long long>(esp_timer_get_time() / 1000000))
      .set("reset_reason", reset_reason())
      .set("memory", memory())
      .set("wifi", wifi())
      .set("parts", parts)
      .set("i2c", i2c_scan())
      .set("stacks", stacks());
}

std::string recent_log() {
  if (!g_ring || xSemaphoreTake(g_lock, pdMS_TO_TICKS(200)) != pdTRUE) return {};
  std::string out;
  if (g_wrapped) out.assign(g_ring + g_head, g_cap - g_head);
  out.append(g_ring, g_head);
  xSemaphoreGive(g_lock);
  if (g_wrapped) {
    size_t nl = out.find('\n');  // the oldest line lost its start
    out.erase(0, nl == std::string::npos ? 0 : nl + 1);
  }
  return out;
}

std::optional<hg::json::Value> take_crash_report() {
  const esp_reset_reason_t why = esp_reset_reason();
  const bool fault = why == ESP_RST_PANIC || why == ESP_RST_INT_WDT || why == ESP_RST_TASK_WDT ||
                     why == ESP_RST_WDT || why == ESP_RST_BROWNOUT;
  static bool taken = false;
  if (!fault || taken) return std::nullopt;
  taken = true;
  hg::json::Value r = hg::json::Value::object();
  r.set("reset_reason", reset_reason());
  const esp_app_desc_t* app = esp_app_get_description();
  char elf[17];
  for (int i = 0; i < 8; ++i) std::snprintf(elf + 2 * i, 3, "%02x", app->app_elf_sha256[i]);
  r.set("elf_sha256", elf);
  if (g_have_crash) {
    char hex[11];
    auto h = [&](uint32_t v) { std::snprintf(hex, sizeof(hex), "0x%08lx", static_cast<unsigned long>(v)); return std::string(hex); };
    r.set("reason", g_last.reason).set("task", g_last.task).set("pc", h(g_last.pc)).set("ra", h(g_last.ra))
        .set("sp", h(g_last.sp)).set("cause", h(g_last.cause)).set("value", h(g_last.value))
        .set("log", std::string(g_last.log, g_last.log_len));
  }
  return r;
}

void log_crash_report() {
  if (!g_have_crash) return;
  ESP_LOGW(TAG, "previous boot crashed: %s in task %s, pc 0x%08lx ra 0x%08lx", g_last.reason, g_last.task,
           static_cast<unsigned long>(g_last.pc), static_cast<unsigned long>(g_last.ra));
}

}  // namespace hgp::diag

// The panic handler, wrapped (-Wl,--wrap=esp_panic_handler in CMakeLists.txt):
// note where and why, and the last log lines, then panic as usual. It runs with
// the system stopped: no locks, no allocation, no logging. ESP-IDF's
// panicHandler re-enables the flash cache before it calls esp_panic_handler,
// with or without CONFIG_ESP_PANIC_HANDLER_IRAM, so this code in flash and the
// log buffer in PSRAM are readable here.
extern "C" void __real_esp_panic_handler(panic_info_t* info);
extern "C" void __wrap_esp_panic_handler(panic_info_t* info) {
  using namespace hgp::diag;
  CrashRecord& c = g_crash;
  c.magic = 0;
  const char* reason = g_panic_abort && g_panic_abort_details ? g_panic_abort_details
                       : info->reason ? info->reason : info->description ? info->description : "panic";
  copy_str(c.reason, sizeof(c.reason), reason);
  TaskHandle_t task = xTaskGetCurrentTaskHandle();
  copy_str(c.task, sizeof(c.task), task ? pcTaskGetName(task) : "-");
  c.pc = reinterpret_cast<uint32_t>(info->addr);
  c.ra = c.sp = c.cause = c.value = 0;
#if CONFIG_IDF_TARGET_ARCH_RISCV
  if (info->frame) {
    const RvExcFrame* f = static_cast<const RvExcFrame*>(info->frame);
    c.pc = f->mepc;
    c.ra = f->ra;
    c.sp = f->sp;
    c.cause = f->mcause;
    c.value = f->mtval;
  }
#elif CONFIG_IDF_TARGET_ARCH_XTENSA
  if (info->frame) {
    const XtExcFrame* f = static_cast<const XtExcFrame*>(info->frame);
    // EPC1 is the faulting instruction itself, so it is kept as it is: the
    // backtrace helper's "minus 3" is for return addresses only. Should a
    // window-encoded value ever reach it, its top bits are mapped back into
    // the code address space, as the helper does.
    c.pc = (f->pc & 0x80000000) ? ((f->pc & 0x3fffffff) | 0x40000000) : f->pc;
    c.ra = esp_cpu_process_stack_pc(f->a0);  // a0 holds the window bits; this gives the code address
    c.sp = f->a1;
    c.cause = f->exccause;
    c.value = f->excvaddr;
  }
#endif
  c.log_len = 0;
  if (g_ring && g_cap) {
    const size_t have = g_wrapped ? g_cap : g_head;
    const size_t n = std::min(have, kCrashLog);
    size_t from = (g_head + g_cap - n) % g_cap;
    for (size_t i = 0; i < n; ++i) c.log[i] = g_ring[(from + i) % g_cap];
    c.log_len = n;
  }
  c.magic = kCrashMagic;
  __real_esp_panic_handler(info);
}

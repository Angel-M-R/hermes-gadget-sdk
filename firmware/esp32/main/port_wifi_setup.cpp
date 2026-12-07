#include "port.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <cstdio>

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "sdkconfig.h"
#include "wifi_setup_page.hpp"

namespace hgp {
namespace {

// The setup page, with "Hermes" swapped for the board's assistant name.
const char* branded_setup_page() {
  static const std::string page = [] {
    std::string out = setup_page;
    const std::string brand = CONFIG_HG_BRAND_NAME;
    if (brand.empty() || brand == "Hermes") return out;
    std::string upper = brand;
    for (char& c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const auto& [from, to] : {std::pair<std::string, std::string>{"Hermes", brand}, {"HERMES", upper}}) {
      for (size_t at = out.find(from); at != std::string::npos; at = out.find(from, at + to.size()))
        out.replace(at, from.size(), to);
    }
    return out;
  }();
  return page.c_str();
}

std::string random_hex(size_t bytes) {
  uint8_t random[16];
  esp_fill_random(random, bytes);
  constexpr char hex[] = "0123456789abcdef";
  std::string out;
  for (size_t i = 0; i < bytes; ++i) { out += hex[random[i] >> 4]; out += hex[random[i] & 15]; }
  return out;
}

esp_err_t error_response(httpd_req_t* req, const char* status, const std::string& message) {
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "application/json");
  auto result = hg::json::Value::object();
  result.set("error", message);
  return httpd_resp_sendstr(req, result.dump().c_str());
}

// The IPv4 address of a socket name. With IPv6 enabled, esp_http_server listens
// on a dual-stack IPv6 socket and lwIP reports IPv4 clients as ::ffff:a.b.c.d.
bool ipv4_of(const sockaddr_storage& addr, uint32_t& out) {
  if (addr.ss_family == AF_INET) {
    out = reinterpret_cast<const sockaddr_in&>(addr).sin_addr.s_addr;
    return true;
  }
#if CONFIG_LWIP_IPV6
  if (addr.ss_family == AF_INET6) {
    static constexpr uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    const auto& ip6 = reinterpret_cast<const sockaddr_in6&>(addr).sin6_addr;
    if (std::memcmp(ip6.s6_addr, kMapped, sizeof(kMapped)) != 0) return false;
    std::memcpy(&out, ip6.s6_addr + 12, sizeof(out));
    return true;
  }
#endif
  return false;
}

bool local_request(httpd_req_t* req) {
  sockaddr_storage local{}, peer{};
  uint32_t local_ip = 0, peer_ip = 0;
  socklen_t length = sizeof(local);
  esp_netif_ip_info_t info{};
  auto* ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
  if (!ap || esp_netif_get_ip_info(ap, &info) != ESP_OK ||
      getsockname(httpd_req_to_sockfd(req), reinterpret_cast<sockaddr*>(&local), &length) != 0 ||
      !ipv4_of(local, local_ip) || local_ip != info.ip.addr) return false;
  esp_netif_ip_info_t station{};
  auto* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (sta && esp_netif_get_ip_info(sta, &station) == ESP_OK && station.ip.addr &&
      (station.ip.addr & station.netmask.addr) == (info.ip.addr & station.netmask.addr)) return false;
  length = sizeof(peer);
  if (getpeername(httpd_req_to_sockfd(req), reinterpret_cast<sockaddr*>(&peer), &length) != 0 ||
      !ipv4_of(peer, peer_ip) || (peer_ip & info.netmask.addr) != (info.ip.addr & info.netmask.addr)) return false;
  char host[32], origin[64];
  if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
      (std::strcmp(host, "192.168.4.1") && std::strcmp(host, "192.168.4.1:80"))) return false;
  if (httpd_req_get_hdr_value_len(req, "Origin") &&
      (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
       (std::strcmp(origin, "http://192.168.4.1") && std::strcmp(origin, "http://192.168.4.1:80")))) return false;
  return true;
}

}  // namespace

// Nearby networks for the setup page's list. A scan takes the radio off the
// setup network's channel for a few seconds, long enough for a phone to lose a
// request that waits on it, so scans run in the background: the page starts one
// and polls, and the last list stays available meanwhile.
namespace {
std::mutex g_scan_mutex;
std::string g_scan_list = "[]";  // JSON array from the last finished scan
bool g_scanning = false, g_scanned = false;
std::atomic<bool> g_scan_finished{false};  // set on the event task, read on the app task
}  // namespace

bool wifi_scan_begin() {
  std::lock_guard<std::mutex> lock(g_scan_mutex);
  if (g_scanning) return true;
  wifi_scan_config_t config = {};
  config.show_hidden = false;
  const esp_err_t err = esp_wifi_scan_start(&config, false);
  if (err != ESP_OK) {  // a connection attempt can hold the radio; the page asks again
    ESP_LOGW("hg.wifi", "network scan not started: %s", esp_err_to_name(err));
    return false;
  }
  g_scanning = true;
  return true;
}

void wifi_scan_finished() { g_scan_finished = true; }

// After WIFI_EVENT_SCAN_DONE: one entry per name, strongest first. Hidden
// networks have no name and are left to the page's "Other" field. Runs on the
// app task, since the default event loop's stack is small.
void wifi_scan_collect() {
  if (!g_scan_finished.exchange(false)) return;
  uint16_t count = 0;
  esp_wifi_scan_get_ap_num(&count);
  count = std::min<uint16_t>(count, 30);
  std::vector<wifi_ap_record_t> records(count);
  if (!count || esp_wifi_scan_get_ap_records(&count, records.data()) != ESP_OK) {
    esp_wifi_clear_ap_list();
    count = 0;
  }
  std::sort(records.begin(), records.begin() + count,
            [](const wifi_ap_record_t& a, const wifi_ap_record_t& b) { return a.rssi > b.rssi; });
  auto list = hg::json::Value::array();
  std::vector<std::string> seen;
  for (uint16_t i = 0; i < count && seen.size() < 20; ++i) {
    std::string ssid(reinterpret_cast<const char*>(records[i].ssid),
                     strnlen(reinterpret_cast<const char*>(records[i].ssid), sizeof(records[i].ssid)));
    if (ssid.empty() || std::find(seen.begin(), seen.end(), ssid) != seen.end()) continue;
    seen.push_back(ssid);
    auto net = hg::json::Value::object();
    net.set("ssid", ssid).set("rssi", static_cast<int>(records[i].rssi))
       .set("open", records[i].authmode == WIFI_AUTH_OPEN);
    list.push(std::move(net));
  }
  ESP_LOGI("hg.wifi", "network scan: %u networks", static_cast<unsigned>(seen.size()));
  std::lock_guard<std::mutex> lock(g_scan_mutex);
  g_scan_list = list.dump();
  g_scanning = false;
  g_scanned = true;
}

std::string wifi_scan_json() {
  std::lock_guard<std::mutex> lock(g_scan_mutex);
  return std::string("{\"scanning\":") + (g_scanning ? "true" : "false") +
         ",\"scanned\":" + (g_scanned ? "true" : "false") + ",\"networks\":" + g_scan_list + "}";
}

bool wifi_scanning() {
  std::lock_guard<std::mutex> lock(g_scan_mutex);
  return g_scanning;
}

void Wifi::setup_status(std::string status) {
  std::lock_guard<std::mutex> lock(setup_mutex_);
  setup_state_ = std::move(status);
}

std::string Wifi::start_setup() {
  if (!http_) {
    esp_netif_ip_info_t station{};
    auto* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta && esp_netif_get_ip_info(sta, &station) == ESP_OK && station.ip.addr &&
        (station.ip.addr & station.netmask.addr) == (inet_addr("192.168.4.1") & station.netmask.addr)) return {};
    uint8_t mac[6];
    if (esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP) != ESP_OK) return {};
    // The network name is the brand (at most 24 bytes, cut between characters) and
    // the MAC's last two bytes: 32 bytes is the most an SSID holds.
    std::string brand = CONFIG_HG_BRAND_NAME[0] ? CONFIG_HG_BRAND_NAME : "Hermes";
    if (brand.size() > 24) {
      size_t cut = 24;
      while (cut > 0 && (static_cast<unsigned char>(brand[cut]) & 0xC0) == 0x80) --cut;  // UTF-8 continuation
      brand.resize(cut);
    }
    char name[33];
    std::snprintf(name, sizeof(name), "%s-%02X%02X", brand.c_str(), mac[4], mac[5]);
    {
      std::lock_guard<std::mutex> lock(setup_mutex_);
      ap_name_ = name;
      ap_password_ = random_hex(8);
      nonce_ = random_hex(16);
      setup_state_ = "ready";
      accepting_setup_ = true;
    }
    wifi_config_t wifi = {};
    std::memcpy(wifi.ap.ssid, ap_name_.data(), ap_name_.size());
    wifi.ap.ssid_len = static_cast<uint8_t>(ap_name_.size());
    std::memcpy(wifi.ap.password, ap_password_.data(), ap_password_.size());
    wifi.ap.authmode = WIFI_AUTH_WPA2_PSK;
    wifi.ap.max_connection = 2;
    wifi.ap.channel = 1;
    wifi.ap.pmf_cfg.capable = true;
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK || esp_wifi_set_config(WIFI_IF_AP, &wifi) != ESP_OK) {
      stop_setup(); return {};
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.max_open_sockets = 3;
    config.recv_wait_timeout = 1;
    config.send_wait_timeout = 3;
    config.lru_purge_enable = true;
    if (httpd_start(&http_, &config) != ESP_OK) { stop_setup(); return {}; }
    for (const auto& route : {std::pair<const char*, httpd_method_t>{"/", HTTP_GET},
                             {"/api/setup", HTTP_GET}, {"/api/setup", HTTP_POST}, {"/api/scan", HTTP_GET}}) {
      httpd_uri_t uri = {};
      uri.uri = route.first;
      uri.method = route.second;
      uri.handler = &Wifi::setup_http;
      uri.user_ctx = this;
      if (httpd_register_uri_handler(http_, &uri) != ESP_OK) { stop_setup(); return {}; }
    }
    wifi_scan_begin();  // the list is ready by the time a phone opens the page
    setup_until_ = static_cast<uint32_t>(esp_timer_get_time() / 1000) + 600000;
    close_at_ = 0;
  }
  return "Network: " + ap_name_ + "\nPassword: " + ap_password_ +
         "\nOpen http://192.168.4.1\nAvailable for 10 minutes.";
}

// The temporary network's credentials. Returns empty fields when setup is not
// running, so the setup screen simply shows no code.
hg::WifiSetupAp Wifi::setup_ap() {
  std::lock_guard<std::mutex> lock(setup_mutex_);
  hg::WifiSetupAp ap;
  if (!accepting_setup_) return ap;
  ap.ssid = ap_name_;
  ap.password = ap_password_;
  return ap;
}

void Wifi::stop_setup() {
  {
    std::lock_guard<std::mutex> lock(setup_mutex_);
    accepting_setup_ = false;
  }
  if (http_) { httpd_stop(http_); http_ = nullptr; }
  esp_wifi_set_mode(WIFI_MODE_STA);
  {
    std::lock_guard<std::mutex> lock(setup_mutex_);
    nonce_.clear();
    ap_password_.clear();
    setup_state_.clear();
  }
  close_at_ = 0;
  if (joining_) reconfigure();
}

esp_err_t Wifi::setup_http(httpd_req_t* req) {
  auto* self = static_cast<Wifi*>(req->user_ctx);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
  httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
  httpd_resp_set_hdr(req, "Content-Security-Policy",
                     "default-src 'none'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'");
  if (!local_request(req)) return error_response(req, "403 Forbidden", "Open setup from the device's temporary Wi-Fi network");
  if (req->method == HTTP_GET && std::strcmp(req->uri, "/") == 0) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_sendstr(req, branded_setup_page());
  }
  if (req->method == HTTP_GET && std::strncmp(req->uri, "/api/scan", 9) == 0) {
    // ?refresh=1 starts a new scan; a first visit starts one if none ran yet.
    bool idle = false;
    {
      std::lock_guard<std::mutex> lock(self->setup_mutex_);
      idle = self->accepting_setup_;  // not while a connection is being checked
    }
    const std::string state = wifi_scan_json();
    if (idle && (std::strstr(req->uri, "refresh=1") || state.find("\"scanned\":false") != std::string::npos))
      wifi_scan_begin();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, wifi_scan_json().c_str());
  }
  if (req->method == HTTP_GET) {
    auto result = hg::json::Value::object();
    {
      std::lock_guard<std::mutex> lock(self->setup_mutex_);
      result.set("nonce", self->nonce_).set("state", self->setup_state_);
    }
    result.set("ssid", self->storage_->get("wifi_ssid").value_or(CONFIG_HG_DEFAULT_WIFI_SSID));
    result.set("server", self->storage_->get("server").value_or(CONFIG_HG_DEFAULT_SERVER_URL));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, result.dump().c_str());
  }
  char type[64];
  if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
      std::strncmp(type, "application/json", 16) != 0 || req->content_len == 0 || req->content_len > 1024)
    return error_response(req, "400 Bad Request", "Send a JSON setup request up to 1024 bytes");
  std::string body(req->content_len, '\0');
  size_t received = 0;
  const int64_t started = esp_timer_get_time();
  while (received < body.size()) {
    if (esp_timer_get_time() - started >= 3000000)
      return error_response(req, "408 Request Timeout", "Request timed out. Try again.");
    int size = httpd_req_recv(req, &body[received], body.size() - received);
    if (size <= 0) return error_response(req, "408 Request Timeout", "Request timed out. Try again.");
    received += static_cast<size_t>(size);
  }
  hg::WifiCredentials credentials;
  std::string error;
  {
    std::lock_guard<std::mutex> lock(self->setup_mutex_);
    if (!self->accepting_setup_) return error_response(req, "409 Conflict", "Wait for the current connection attempt");
    if (!hg::parse_wifi_setup(body, self->nonce_, credentials, error)) return error_response(req, "400 Bad Request", error);
    if (!events::post(EventType::WifiProvision, &credentials, sizeof(credentials)))
      return error_response(req, "503 Service Unavailable", "Device busy. Try again.");
    self->accepting_setup_ = false;
    self->setup_state_ = "joining";
  }
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_sendstr(req, "{\"state\":\"joining\"}");
}

}  // namespace hgp

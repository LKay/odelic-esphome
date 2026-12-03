#include "setup_portal.h"
#include <cstring>
#include <string>
#include <esp_event.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_mac.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/event_groups.h>
#include <freertos/task.h>
#include "config.h"
#include "text.h"

static const char *TAG = "setup";
static constexpr int64_t IDLE_TIMEOUT_US = 10LL * 60 * 1000000;
static EventGroupHandle_t s_events;
static constexpr EventBits_t GOT_IP = 1;
static volatile int64_t s_last_activity;
static volatile bool s_reboot;
static volatile bool s_sta_retry;

static std::string input(const std::string &label, const std::string &name, const std::string &value,
                         const char *type = "text", const char *extra = "") {
  return "<label>" + label + "<input type=\"" + type + "\" name=\"" + name + "\" value=\"" + text::html_escape(value) +
         "\" " + extra + "></label>";
}

static std::string page(const std::string &message) {
  std::string p =
      "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\">"
      "<title>Odelic Matter setup</title><style>body{font:16px system-ui;max-width:32rem;margin:auto;padding:1rem}"
      "label{display:block;margin:.5rem 0}input,select,button{display:block;width:100%;box-sizing:border-box;"
      "font:inherit;padding:.5rem}fieldset{margin:1rem 0}</style></head><body><h1>Odelic Matter setup</h1>";
  if (!message.empty())
    p += "<p><strong>" + text::html_escape(message) + "</strong></p>";
  p += "<form method=\"post\" action=\"/save\" autocomplete=\"off\">";
  p += input("Setup code (printed on the serial console)", "code", "", "password", "required");
  p += input(g_config.lighting_id[0] ? "Lighting ID (saved; blank keeps it)" : "Lighting ID (8 digits)", "lighting_id",
             "", "password", "inputmode=\"numeric\" maxlength=\"8\"");
  p += "<fieldset><legend>Wi-Fi for this setup page (optional)</legend>";
  p += input("Network name", "ssid", g_config.wifi_ssid, "text", "maxlength=\"32\"");
  p += input("Password (blank keeps saved)", "pass", "", "password", "maxlength=\"64\"");
  p += "</fieldset>";
  for (size_t i = 0; i < MAX_FIXTURES; i++) {
    const FixtureConfig &f = g_config.fixtures[i];
    const std::string n = std::to_string(i);
    p += "<fieldset><legend>Fixture " + std::to_string(i + 1) + "</legend>";
    p += input("Name", "name" + n, f.used ? f.name : "", "text", "maxlength=\"24\"");
    p += input("Bluetooth MAC (blank removes)", "mac" + n, f.used ? text::format_mac(f.addr) : "", "text",
               "placeholder=\"AA:BB:CC:DD:EE:FF\" maxlength=\"17\"");
    p += "<label>Address type<select name=\"type" + n + "\"><option value=\"0\">Public</option><option value=\"1\"" +
         (f.used && f.addr_random ? " selected" : "") + ">Random</option></select></label>";
    p += input("Unit", "unit" + n, std::to_string(f.used ? f.unit : 0), "number", "min=\"0\" max=\"255\"");
    p += input("Warmest colour (K)", "warm" + n, std::to_string(f.used ? f.kelvin_warm : 2700), "number");
    p += input("Coolest colour (K)", "cool" + n, std::to_string(f.used ? f.kelvin_cool : 6500), "number");
    p += "</fieldset>";
  }
  p += "<button>Save and restart</button></form></body></html>";
  return p;
}

static esp_err_t send_page(httpd_req_t *req, const char *status, const std::string &message) {
  const std::string body = page(message);
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, body.c_str(), body.size());
}

static esp_err_t get_handler(httpd_req_t *req) {
  s_last_activity = esp_timer_get_time();
  return send_page(req, "200 OK", "");
}

// Validates into a copy so a rejected form changes nothing. Returns an error text or "".
static std::string apply_form(std::map<std::string, std::string> &form) {
  AppConfig next = g_config;
  const std::string id = form["lighting_id"];
  if (!id.empty()) {
    if (!text::valid_lighting_id(id))
      return "Lighting ID must be 8 digits";
    memcpy(next.lighting_id, id.c_str(), 9);
  }
  if (!next.lighting_id[0])
    return "Lighting ID is required";
  const std::string ssid = form["ssid"], pass = form["pass"];
  if (ssid.size() > 32 || pass.size() > 64)
    return "Wi-Fi name or password is too long";
  if (ssid != next.wifi_ssid)
    memset(next.wifi_pass, 0, sizeof(next.wifi_pass));
  memset(next.wifi_ssid, 0, sizeof(next.wifi_ssid));
  memcpy(next.wifi_ssid, ssid.data(), ssid.size());
  if (!pass.empty()) {
    memset(next.wifi_pass, 0, sizeof(next.wifi_pass));
    memcpy(next.wifi_pass, pass.data(), pass.size());
  }
  size_t count = 0;
  for (size_t i = 0; i < MAX_FIXTURES; i++) {
    FixtureConfig &f = next.fixtures[i];
    memset(&f, 0, sizeof(f));
    const std::string n = std::to_string(i), mac = form["mac" + n];
    if (mac.empty())
      continue;
    const std::string where = "Fixture " + std::to_string(i + 1) + ": ";
    long unit, warm, cool;
    if (!text::parse_mac(mac, f.addr))
      return where + "invalid MAC address";
    if (!text::parse_number(form["unit" + n], 0, 255, unit))
      return where + "unit must be 0-255";
    if (!text::parse_number(form["warm" + n], 1000, 20000, warm) ||
        !text::parse_number(form["cool" + n], 1000, 20000, cool) || warm >= cool)
      return where + "check the colour range";
    const std::string name = form["name" + n].empty() ? "Odelic " + std::to_string(i + 1) : form["name" + n];
    if (name.size() > 24)
      return where + "name is too long (24 bytes)";
    for (size_t j = 0; j < i; j++)
      if (next.fixtures[j].used && !memcmp(next.fixtures[j].addr, f.addr, 6))
        return where + "duplicate MAC address";
    memcpy(f.name, name.data(), name.size());
    f.used = true;
    f.addr_random = form["type" + n] == "1";
    f.unit = unit;
    f.kelvin_warm = warm;
    f.kelvin_cool = cool;
    // Keep the Matter endpoint when the same fixture stays configured, even if it moves rows.
    for (const auto &old : g_config.fixtures)
      if (old.used && !memcmp(old.addr, f.addr, 6))
        f.endpoint_id = old.endpoint_id;
    count++;
  }
  if (!count)
    return "Add at least one fixture";
  const AppConfig previous = g_config;
  g_config = next;
  if (config_save() != ESP_OK) {
    g_config = previous;
    return "Could not write to flash";
  }
  return "";
}

static esp_err_t save_handler(httpd_req_t *req) {
  s_last_activity = esp_timer_get_time();
  if (req->content_len == 0 || req->content_len > 4096)
    return send_page(req, "400 Bad Request", "Invalid form size");
  std::string body(req->content_len, '\0');
  size_t got = 0;
  while (got < body.size()) {
    const int n = httpd_req_recv(req, &body[got], body.size() - got);
    if (n <= 0)
      return ESP_FAIL;
    got += n;
  }
  auto form = text::parse_form(body);
  if (form["code"] != g_config.setup_code) {
    vTaskDelay(pdMS_TO_TICKS(1000));  // slow down guessing
    return send_page(req, "403 Forbidden", "Wrong setup code");
  }
  const std::string error = apply_form(form);
  if (!error.empty())
    return send_page(req, "400 Bad Request", error);
  const esp_err_t result = send_page(req, "200 OK", "Saved. Restarting into Matter mode.");
  s_reboot = true;
  return result;
}

static void wifi_event(void *, esp_event_base_t base, int32_t id, void *data) {
  if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED && s_sta_retry) {
    esp_wifi_connect();
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    auto *event = static_cast<ip_event_got_ip_t *>(data);
    ESP_LOGW(TAG, "Open http://" IPSTR "/", IP2STR(&event->ip_info.ip));
    xEventGroupSetBits(s_events, GOT_IP);
  }
}

static bool start_station() {
  esp_netif_create_default_wifi_sta();
  wifi_config_t cfg = {};
  memcpy(cfg.sta.ssid, g_config.wifi_ssid, strnlen(g_config.wifi_ssid, 32));
  memcpy(cfg.sta.password, g_config.wifi_pass, strnlen(g_config.wifi_pass, 64));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
  ESP_ERROR_CHECK(esp_wifi_start());
  s_sta_retry = true;
  esp_wifi_connect();
  if (xEventGroupWaitBits(s_events, GOT_IP, pdFALSE, pdFALSE, pdMS_TO_TICKS(20000)) & GOT_IP)
    return true;
  s_sta_retry = false;
  esp_wifi_stop();
  return false;
}

static void start_access_point() {
  esp_netif_create_default_wifi_ap();
  uint8_t mac[6];
  ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_SOFTAP));
  wifi_config_t cfg = {};
  const int len =
      snprintf(reinterpret_cast<char *>(cfg.ap.ssid), sizeof(cfg.ap.ssid), "odelic-setup-%02X%02X", mac[4], mac[5]);
  cfg.ap.ssid_len = len;
  memcpy(cfg.ap.password, g_config.setup_code, strlen(g_config.setup_code));
  cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
  cfg.ap.max_connection = 2;
  cfg.ap.channel = 1;
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &cfg));
  ESP_ERROR_CHECK(esp_wifi_start());
  ESP_LOGW(TAG, "Join Wi-Fi \"%s\" and open http://192.168.4.1/", cfg.ap.ssid);
}

void setup_portal_run() {
  s_events = xEventGroupCreate();
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&init));
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, nullptr));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, nullptr));
  ESP_LOGW(TAG, "SETUP MODE. Setup code / access point password: %s", g_config.setup_code);
  if (!g_config.wifi_ssid[0] || !start_station())
    start_access_point();

  httpd_handle_t server = nullptr;
  httpd_config_t http = HTTPD_DEFAULT_CONFIG();
  http.stack_size = 8192;
  ESP_ERROR_CHECK(httpd_start(&server, &http));
  httpd_uri_t get = {};
  get.uri = "/";
  get.method = HTTP_GET;
  get.handler = get_handler;
  httpd_uri_t save = {};
  save.uri = "/save";
  save.method = HTTP_POST;
  save.handler = save_handler;
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &get));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &save));

  s_last_activity = esp_timer_get_time();
  while (true) {
    vTaskDelay(pdMS_TO_TICKS(500));
    if (s_reboot || (config_complete() && esp_timer_get_time() - s_last_activity > IDLE_TIMEOUT_US)) {
      vTaskDelay(pdMS_TO_TICKS(1500));
      esp_restart();
    }
  }
}

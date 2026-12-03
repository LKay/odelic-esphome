// Configuration page, used both in setup mode and while the bridge is running.
#include "web_ui.h"
#include <atomic>
#include <cstring>
#include <string>
#include <esp_http_server.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "config.h"
#include "text.h"

static constexpr uint64_t RESTART_DELAY_US = 1500000;  // lets the browser receive the reply
static std::atomic<int64_t> s_last_activity{0};

static void schedule_restart() {
  esp_timer_create_args_t args = {};
  args.callback = [](void *) { esp_restart(); };
  args.name = "restart";
  esp_timer_handle_t timer;
  ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
  ESP_ERROR_CHECK(esp_timer_start_once(timer, RESTART_DELAY_US));
}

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
  p += "<fieldset><legend>Wi-Fi (serves this page on your network)</legend>";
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
  }
  // g_config stays untouched: the running tasks read it, and the restart loads the new copy.
  if (config_save(next) != ESP_OK)
    return "Could not write to flash";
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
  const esp_err_t result = send_page(req, "200 OK", "Saved. Restarting.");
  schedule_restart();
  return result;
}

void web_ui_start() {
  httpd_handle_t server = nullptr;
  httpd_config_t http = HTTPD_DEFAULT_CONFIG();
  http.stack_size = 8192;
  http.max_open_sockets = 3;  // keep RAM for Matter
  http.lru_purge_enable = true;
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
}

int64_t web_ui_idle_us() { return esp_timer_get_time() - s_last_activity; }

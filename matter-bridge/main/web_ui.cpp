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
#include <qrcode.h>
#include "ble_scan.h"
#include "config.h"
#include "form.h"
#include "matter_bridge.h"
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

static constexpr size_t MAX_BODY = 16384;  // ten fixtures plus a URL-encoded CA certificate
static constexpr int QR_QUIET_ZONE = 4;    // modules of white border required around a QR code

static void append_qr_svg(esp_qrcode_handle_t qr, void *out) {
  const int size = esp_qrcode_get_size(qr), full = size + 2 * QR_QUIET_ZONE;
  std::string &svg = *static_cast<std::string *>(out);
  svg +=
      "<svg viewBox=\"0 0 " + std::to_string(full) + " " + std::to_string(full) +
      "\" shape-rendering=\"crispEdges\"><rect width=\"100%\" height=\"100%\" fill=\"#fff\"/><path fill=\"#000\" d=\"";
  for (int y = 0; y < size; y++)
    for (int x = 0; x < size; x++)
      if (esp_qrcode_get_module(qr, x, y))
        svg += "M" + std::to_string(x + QR_QUIET_ZONE) + " " + std::to_string(y + QR_QUIET_ZONE) + "h1v1h-1z";
  svg += "\"/></svg>";
}

static std::string pairing_html() {
  const MatterStatus status = matter_bridge_status();
  std::string p = "<p>Paired with " + std::to_string(status.fabrics) + " hub(s). Pairing window " +
                  (status.window_open ? "open." : "closed: open it before scanning.") + "</p>";
  if (!status.qr_payload.empty()) {
    esp_qrcode_config_t qr = {};
    qr.display_func_with_cb = append_qr_svg;
    qr.max_qrcode_version = 10;
    qr.qrcode_ecc_level = ESP_QRCODE_ECC_MED;
    qr.user_data = &p;
    if (esp_qrcode_generate(&qr, status.qr_payload.c_str()) != ESP_OK)
      p += "<p>QR code could not be drawn.</p>";
    p += "<p class=\"code\">" + text::html_escape(status.manual_code) + "</p><p>" +
         text::html_escape(status.qr_payload) + "</p>";
  }
  return p;
}

static esp_err_t send_page(httpd_req_t *req, const char *status, const std::string &message,
                           const std::string &pairing = "") {
  form::PageState state{matter_bridge_status().running, !config_load_ca().empty(), message, pairing};
  const std::string body = form::page(g_config, state);
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, body.c_str(), body.size());
}

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *message) {
  httpd_resp_set_status(req, status);
  httpd_resp_set_type(req, "text/plain");
  return httpd_resp_sendstr(req, message);
}

static esp_err_t get_handler(httpd_req_t *req) {
  s_last_activity = esp_timer_get_time();
  return send_page(req, "200 OK", "");
}

static std::string header(httpd_req_t *req, const char *name) {
  char value[96];
  const esp_err_t err = httpd_req_get_hdr_value_str(req, name, value, sizeof(value));
  if (err == ESP_ERR_NOT_FOUND)
    return "";
  return err == ESP_OK ? value : "?";  // too long to be ours: never matches
}

// Reads a URL-encoded body posted by this page. On false a reply has already been sent.
static bool read_form(httpd_req_t *req, form::Fields &fields) {
  if (!text::same_site(header(req, "Host"), header(req, "Origin"))) {
    send_text(req, "403 Forbidden", "Open the page by the device's own address");
    return false;
  }
  s_last_activity = esp_timer_get_time();
  if (req->content_len == 0 || req->content_len > MAX_BODY) {
    send_text(req, "400 Bad Request", "Invalid form size");
    return false;
  }
  std::string body(req->content_len, '\0');
  size_t got = 0;
  while (got < body.size()) {
    const int n = httpd_req_recv(req, &body[got], body.size() - got);
    if (n <= 0)
      return false;
    got += n;
  }
  fields = text::parse_form(body);
  return true;
}

static esp_err_t save_handler(httpd_req_t *req) {
  form::Fields fields;
  if (!read_form(req, fields))
    return ESP_OK;
  const form::Result result = form::apply(fields, g_config);
  if (!result.error.empty())
    return send_page(req, "400 Bad Request", result.error);
  // g_config stays untouched: the running tasks read it, and the restart loads the new copy.
  esp_err_t err = ESP_OK;
  if (result.ca_action == form::CaAction::REPLACE)
    err = config_save_ca(result.ca);
  else if (result.ca_action == form::CaAction::REMOVE)
    err = config_save_ca("");
  if (err == ESP_OK)
    err = config_save(result.config);
  if (err != ESP_OK)
    return send_page(req, "500 Internal Server Error", "Could not write to flash");
  const esp_err_t sent = send_text(req, "200 OK", "Saved. Restarting.");
  schedule_restart();
  return sent;
}

static esp_err_t pair_handler(httpd_req_t *req) {
  form::Fields fields;
  if (!read_form(req, fields))
    return ESP_OK;
  // Only pairing needs the setup code: it would let someone add their own hub.
  if (fields["code"] != g_config.setup_code) {
    vTaskDelay(pdMS_TO_TICKS(1000));  // slow down guessing
    return send_text(req, "403 Forbidden", "Wrong setup code");
  }
  std::string message;
  if (fields["action"] == "open" && !matter_bridge_open_pairing_window())
    message = "Could not open the pairing window";
  return send_page(req, "200 OK", message, pairing_html());
}

static esp_err_t scan_handler(httpd_req_t *req) {
  form::Fields fields;
  if (!read_form(req, fields))
    return ESP_OK;
  if (matter_bridge_status().running)
    return send_text(req, "409 Conflict", "Scanning needs setup mode");
  if (fields["start"] == "1" && !ble_scan_start())
    return send_text(req, "500 Internal Server Error", "Bluetooth scan could not start");
  const std::string json = ble_scan_json();
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, json.c_str(), json.size());
}

static esp_err_t setup_mode_handler(httpd_req_t *req) {
  form::Fields fields;
  if (!read_form(req, fields))
    return ESP_OK;
  config_request_setup(SetupRequest::NETWORK);
  const esp_err_t sent = send_text(req, "200 OK", "Restarting in setup mode. Reload this address shortly.");
  schedule_restart();
  return sent;
}

static void route(httpd_handle_t server, const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *)) {
  httpd_uri_t entry = {};
  entry.uri = uri;
  entry.method = method;
  entry.handler = handler;
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &entry));
}

void web_ui_start() {
  httpd_handle_t server = nullptr;
  httpd_config_t http = HTTPD_DEFAULT_CONFIG();
  http.stack_size = 8192;
  http.max_open_sockets = 3;  // keep RAM for Matter
  http.lru_purge_enable = true;
  ESP_ERROR_CHECK(httpd_start(&server, &http));
  route(server, "/", HTTP_GET, get_handler);
  route(server, "/save", HTTP_POST, save_handler);
  route(server, "/pair", HTTP_POST, pair_handler);
  route(server, "/scan", HTTP_POST, scan_handler);
  route(server, "/setup-mode", HTTP_POST, setup_mode_handler);
  s_last_activity = esp_timer_get_time();
}

int64_t web_ui_idle_us() { return esp_timer_get_time() - s_last_activity; }

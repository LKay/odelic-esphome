#include "config.h"
#include <cstring>
#include <nvs.h>

AppConfig g_config;
static const char *NS = "odelic_cfg";

void config_load() {
  nvs_handle_t h;
  ESP_ERROR_CHECK(nvs_open(NS, NVS_READWRITE, &h));
  size_t size = sizeof(g_config);
  if (nvs_get_blob(h, "config", &g_config, &size) != ESP_OK || size != sizeof(g_config) ||
      g_config.version != CONFIG_VERSION) {
    g_config = AppConfig{};
    g_config.version = CONFIG_VERSION;
  }
  nvs_close(h);
}

esp_err_t config_save() { return config_save(g_config); }

esp_err_t config_save(const AppConfig &config) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
  if (err != ESP_OK)
    return err;
  err = nvs_set_blob(h, "config", &config, sizeof(config));
  if (err == ESP_OK)
    err = nvs_commit(h);
  nvs_close(h);
  return err;
}

bool config_complete() {
  if (strlen(g_config.lighting_id) != 8)
    return false;
  for (const auto &f : g_config.fixtures)
    if (f.used)
      return true;
  return false;
}

std::string config_load_ca() {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK)
    return "";
  size_t size = 0;
  std::string pem;
  if (nvs_get_blob(h, "ca", nullptr, &size) == ESP_OK && size > 0 && size <= MAX_CA_CERT) {
    pem.resize(size);
    if (nvs_get_blob(h, "ca", &pem[0], &size) != ESP_OK)
      pem.clear();
  }
  nvs_close(h);
  return pem;
}

esp_err_t config_save_ca(const std::string &pem) {
  nvs_handle_t h;
  esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
  if (err != ESP_OK)
    return err;
  if (pem.empty()) {
    err = nvs_erase_key(h, "ca");
    if (err == ESP_ERR_NVS_NOT_FOUND)
      err = ESP_OK;
  } else {
    err = nvs_set_blob(h, "ca", pem.data(), pem.size());
  }
  if (err == ESP_OK)
    err = nvs_commit(h);
  nvs_close(h);
  return err;
}

void config_request_setup(SetupRequest request) {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK)
    return;
  nvs_set_u8(h, "setup", static_cast<uint8_t>(request));
  nvs_commit(h);
  nvs_close(h);
}

SetupRequest config_take_setup_request() {
  nvs_handle_t h;
  if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK)
    return SetupRequest::NONE;
  uint8_t v = 0;
  nvs_get_u8(h, "setup", &v);
  if (v) {
    nvs_erase_key(h, "setup");
    nvs_commit(h);
  }
  nvs_close(h);
  return v <= static_cast<uint8_t>(SetupRequest::NETWORK) ? static_cast<SetupRequest>(v) : SetupRequest::NONE;
}

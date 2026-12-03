#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <esp_err.h>

constexpr size_t MAX_FIXTURES = 4;  // keep in step with sdkconfig.defaults (endpoints, BLE connections)

struct FixtureConfig {
  bool used;
  char name[25];
  uint8_t addr[6];  // BLE address, least significant byte first (NimBLE order)
  uint8_t addr_random;
  uint8_t unit;
  uint16_t kelvin_warm, kelvin_cool;
  uint16_t endpoint_id;  // assigned Matter endpoint, 0 = not yet created
};

struct AppConfig {
  uint32_t version;
  char lighting_id[9];
  char wifi_ssid[33];
  char wifi_pass[65];
  char setup_code[33];  // setup hotspot password and web form code
  FixtureConfig fixtures[MAX_FIXTURES];
};

extern AppConfig g_config;

void config_load();
esp_err_t config_save();  // saves g_config
esp_err_t config_save(const AppConfig &config);
bool config_complete();              // lighting ID and at least one fixture
void config_request_hotspot();       // next boot opens the setup hotspot
bool config_take_hotspot_request();  // reads and clears the request

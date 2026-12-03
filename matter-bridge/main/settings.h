// Stored settings (plain data, host-testable).
#pragma once
#include <cstddef>
#include <cstdint>

// Each fixture holds its own BLE connection: keep in step with sdkconfig.defaults (endpoints, connections).
constexpr size_t MAX_FIXTURES = 10;
constexpr size_t MAX_CA_CERT = 3500;  // PEM bytes, stored separately from AppConfig
constexpr uint8_t FIXTURE_UNIT = 0;   // Odelic unit number addressed in setting commands
constexpr uint16_t DEFAULT_KELVIN_WARM = 2700, DEFAULT_KELVIN_COOL = 6500;
constexpr uint32_t CONFIG_VERSION = 4;  // other versions are discarded on load

enum class WifiSecurity : uint8_t { OPEN, PERSONAL, ENTERPRISE_PEAP, ENTERPRISE_TTLS };

struct FixtureConfig {
  bool used;
  char name[25];
  uint8_t addr[6];       // BLE address, least significant byte first (NimBLE order)
  uint8_t addr_random;   // address type, taken from the scan
  uint16_t endpoint_id;  // assigned Matter endpoint, 0 = not yet created
};

struct AppConfig {
  uint32_t version;
  char lighting_id[9];
  char wifi_ssid[33];
  WifiSecurity wifi_security;
  char wifi_pass[65];
  char wifi_user[65];      // enterprise only
  char wifi_identity[65];  // enterprise outer identity; empty = username
  // Colour range of the fixtures, shared by all of them.
  uint16_t kelvin_warm{DEFAULT_KELVIN_WARM}, kelvin_cool{DEFAULT_KELVIN_COOL};
  FixtureConfig fixtures[MAX_FIXTURES];
};

inline bool is_enterprise(WifiSecurity s) {
  return s == WifiSecurity::ENTERPRISE_PEAP || s == WifiSecurity::ENTERPRISE_TTLS;
}

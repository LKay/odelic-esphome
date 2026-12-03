#pragma once
#include <string>
#include <esp_err.h>
#include "settings.h"

extern AppConfig g_config;

enum class SetupRequest : uint8_t { NONE, HOTSPOT, NETWORK };

void config_load();
esp_err_t config_save();  // saves g_config
esp_err_t config_save(const AppConfig &config);
std::string config_load_ca();                      // empty when none is stored
esp_err_t config_save_ca(const std::string &pem);  // empty removes it
bool config_complete();                            // lighting ID and at least one fixture
void config_request_setup(SetupRequest request);   // next boot enters setup mode
SetupRequest config_take_setup_request();          // reads and clears the request

#include <cstring>
#include <driver/gpio.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>
#include "button.h"
#include "config.h"
#include "matter_bridge.h"
#include "pairing.h"
#include "wifi_net.h"

static const char *TAG = "app";
static constexpr uint32_t BUTTON_POLL_MS = 50;

static void forget_wifi() {
  AppConfig next = g_config;
  memset(next.wifi_ssid, 0, sizeof(next.wifi_ssid));
  memset(next.wifi_pass, 0, sizeof(next.wifi_pass));
  memset(next.wifi_user, 0, sizeof(next.wifi_user));
  memset(next.wifi_identity, 0, sizeof(next.wifi_identity));
  next.wifi_security = WifiSecurity::OPEN;
  ESP_ERROR_CHECK(config_save(next));
  ESP_ERROR_CHECK(config_save_ca(""));
}

// Works in setup mode and normal operation. See button.h for the timings. Holding BOOT during reset
// enters the ROM downloader instead, so press it only after the device has started.
static void button_task(void *) {
  const gpio_num_t pin = static_cast<gpio_num_t>(CONFIG_ODELIC_BUTTON_GPIO);
  gpio_config_t io = {};
  io.pin_bit_mask = 1ULL << pin;
  io.mode = GPIO_MODE_INPUT;
  io.pull_up_en = GPIO_PULLUP_ENABLE;
  ESP_ERROR_CHECK(gpio_config(&io));
  int64_t pressed_at = 0;
  button::Gesture announced = button::Gesture::NONE;
  while (true) {
    vTaskDelay(pdMS_TO_TICKS(BUTTON_POLL_MS));
    const int64_t now = esp_timer_get_time();
    if (gpio_get_level(pin) == 0) {
      if (!pressed_at)
        pressed_at = now;
      const uint32_t held = (now - pressed_at) / 1000;
      const button::Gesture current = button::on_release(held);
      if (current != announced) {
        announced = current;
        if (current == button::Gesture::HOTSPOT)
          ESP_LOGW(TAG, "release now: open setup hotspot");
        else if (current == button::Gesture::FORGET_WIFI)
          ESP_LOGW(TAG, "release now: forget Wi-Fi and open setup hotspot");
      }
      if (held >= button::ERASE_MS) {
        // Removes Wi-Fi, fixtures, lighting ID, setup and pairing codes, Thread credentials and Matter pairings.
        ESP_LOGW(TAG, "erasing all settings");
        ESP_ERROR_CHECK(nvs_flash_erase());
        esp_restart();
      }
    } else if (pressed_at) {
      const button::Gesture gesture = button::on_release((now - pressed_at) / 1000);
      pressed_at = 0;
      announced = button::Gesture::NONE;
      if (gesture == button::Gesture::NONE)
        continue;
      if (gesture == button::Gesture::FORGET_WIFI)
        forget_wifi();
      config_request_setup(SetupRequest::HOTSPOT);
      esp_restart();
    }
  }
}

extern "C" void app_main() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);
  config_load();
  pairing_load();
  ESP_ERROR_CHECK(xTaskCreate(button_task, "button", 4096, nullptr, 3, nullptr) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
  const SetupRequest request = config_take_setup_request();
  if (request != SetupRequest::NONE || !config_complete())
    wifi_setup_run(request == SetupRequest::HOTSPOT);
  matter_bridge_run();
#if CONFIG_ODELIC_RUNTIME_WIFI
  wifi_runtime_start();
#endif
}

#include <driver/gpio.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <nvs_flash.h>
#include "config.h"
#include "matter_bridge.h"
#include "setup_portal.h"

static const char *TAG = "app";

// Runtime only (holding BOOT during reset enters the ROM downloader instead).
// Release after 3-10 s: setup mode. Hold 15 s or more: Matter factory reset.
static void button_task(void *) {
  const gpio_num_t pin = static_cast<gpio_num_t>(CONFIG_ODELIC_BUTTON_GPIO);
  gpio_config_t io = {};
  io.pin_bit_mask = 1ULL << pin;
  io.mode = GPIO_MODE_INPUT;
  io.pull_up_en = GPIO_PULLUP_ENABLE;
  ESP_ERROR_CHECK(gpio_config(&io));
  int64_t pressed_at = 0;
  while (true) {
    vTaskDelay(pdMS_TO_TICKS(50));
    const int64_t now = esp_timer_get_time();
    if (gpio_get_level(pin) == 0) {
      if (!pressed_at)
        pressed_at = now;
      if (now - pressed_at >= 15000000) {
        ESP_LOGW(TAG, "factory reset");
        matter_bridge_factory_reset();
        vTaskDelete(nullptr);
      }
    } else if (pressed_at) {
      const int64_t held = now - pressed_at;
      pressed_at = 0;
      if (held >= 3000000 && held < 10000000) {
        config_request_setup();
        esp_restart();
      }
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
  if (config_take_setup_request() || !config_complete())
    setup_portal_run();
  matter_bridge_run();
  xTaskCreate(button_task, "button", 4096, nullptr, 3, nullptr);
}

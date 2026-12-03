#include "matter_bridge.h"
#include <atomic>
#include <cstring>
#include <esp_log.h>
#include <esp_matter.h>
#include <esp_matter_bridge.h>
#include <app/server/CommissioningWindowManager.h>
#include <app/server/Server.h>
#include <common_macros.h>
#include <platform/ESP32/OpenthreadLauncher.h>
#include <setup_payload/OnboardingCodesUtil.h>
#include "config.h"
#include "odelic_ble.h"

using namespace esp_matter;
using namespace chip::app::Clusters;

static const char *TAG = "bridge";
static uint16_t s_endpoints[MAX_FIXTURES];
static std::atomic<bool> s_accept{false};
static std::atomic<bool> s_running{false};
static constexpr uint32_t PAIRING_WINDOW_S = 900;

static int slot_of(uint16_t endpoint_id) {
  for (size_t i = 0; i < MAX_FIXTURES; i++)
    if (s_endpoints[i] && s_endpoints[i] == endpoint_id)
      return i;
  return -1;
}

static esp_err_t attribute_cb(attribute::callback_type_t type, uint16_t endpoint_id, uint32_t cluster_id,
                              uint32_t attribute_id, esp_matter_attr_val_t *val, void *) {
  const int slot = slot_of(endpoint_id);
  if (type != attribute::PRE_UPDATE || !s_accept || slot < 0)
    return ESP_OK;
  const FixtureConfig &f = g_config.fixtures[slot];
  if (cluster_id == OnOff::Id && attribute_id == OnOff::Attributes::OnOff::Id) {
    odelic::ble_command(slot, odelic::Field::ON, val->val.b);
  } else if (cluster_id == LevelControl::Id && attribute_id == LevelControl::Attributes::CurrentLevel::Id) {
    if (val->val.u8 >= 1 && val->val.u8 <= 254)
      odelic::ble_command(slot, odelic::Field::LEVEL, odelic::protocol::matter_to_level(val->val.u8));
  } else if (cluster_id == ColorControl::Id && attribute_id == ColorControl::Attributes::ColorTemperatureMireds::Id) {
    if (val->val.u16)
      odelic::ble_command(slot, odelic::Field::COLOR,
                          odelic::protocol::mireds_to_step(val->val.u16, f.kelvin_warm, f.kelvin_cool));
  }
  return ESP_OK;
}

static esp_err_t identify_cb(identification::callback_type_t, uint16_t, uint8_t, uint8_t, void *) { return ESP_OK; }

static void report(uint16_t endpoint, uint32_t cluster, uint32_t attr, esp_matter_attr_val_t val) {
  if (attribute::report(endpoint, cluster, attr, &val) != ESP_OK)
    ESP_LOGW(TAG, "report failed: endpoint %u cluster 0x%lx", endpoint, static_cast<unsigned long>(cluster));
}

// BLE worker task: mirror confirmed fixture state into Matter. report() does not call attribute_cb.
static void state_cb(size_t slot, bool reachable, const odelic::protocol::Status &actual) {
  const uint16_t ep = s_endpoints[slot];
  if (!ep)
    return;
  const FixtureConfig &f = g_config.fixtures[slot];
  lock::ScopedChipStackLock lock(portMAX_DELAY);
  report(ep, BridgedDeviceBasicInformation::Id, BridgedDeviceBasicInformation::Attributes::Reachable::Id,
         esp_matter_bool(reachable));
  if (!reachable || !actual.known)
    return;
  report(ep, OnOff::Id, OnOff::Attributes::OnOff::Id, esp_matter_bool(actual.on));
  if (!actual.levels)
    return;
  const uint8_t level = odelic::protocol::BRIGHTNESS_STEPS - actual.dimming;
  esp_matter_attr_val_t current = {};
  // Only overwrite when the Matter value maps to a different fixture step, so sliders do not jump.
  if (attribute::get_val(ep, LevelControl::Id, LevelControl::Attributes::CurrentLevel::Id, &current) != ESP_OK ||
      odelic::protocol::matter_to_level(current.val.u8) != level)
    report(ep, LevelControl::Id, LevelControl::Attributes::CurrentLevel::Id,
           esp_matter_nullable_uint8(nullable<uint8_t>(odelic::protocol::level_to_matter(level))));
  current = {};
  if (attribute::get_val(ep, ColorControl::Id, ColorControl::Attributes::ColorTemperatureMireds::Id, &current) !=
          ESP_OK ||
      !current.val.u16 ||
      odelic::protocol::mireds_to_step(current.val.u16, f.kelvin_warm, f.kelvin_cool) != actual.color)
    report(ep, ColorControl::Id, ColorControl::Attributes::ColorTemperatureMireds::Id,
           esp_matter_uint16(odelic::protocol::step_to_mireds(actual.color, f.kelvin_warm, f.kelvin_cool)));
}

// BLE belongs to Matter until the device is commissioned and the window is closed.
static void update_ble_permission() {
  auto &server = chip::Server::GetInstance();
  odelic::ble_set_allowed(server.GetFabricTable().FabricCount() > 0 &&
                          !server.GetCommissioningWindowManager().IsCommissioningWindowOpen());
}

static void event_cb(const ChipDeviceEvent *event, intptr_t) {
  using namespace chip::DeviceLayer;
  switch (event->Type) {
    case DeviceEventType::kCommissioningSessionStarted:
    case DeviceEventType::kCommissioningWindowOpened:
      odelic::ble_set_allowed(false);
      break;
    case DeviceEventType::kCommissioningComplete:
    case DeviceEventType::kCommissioningWindowClosed:
    case DeviceEventType::kFailSafeTimerExpired:
      update_ble_permission();
      break;
    case DeviceEventType::kFabricRemoved:
      // Removed from the last hub: start over so it can be paired again over Bluetooth.
      if (chip::Server::GetInstance().GetFabricTable().FabricCount() == 0)
        matter_bridge_factory_reset();
      break;
    default:
      break;
  }
}

static esp_err_t device_type_cb(endpoint_t *endpoint, uint32_t device_type_id, void *priv_data) {
  if (device_type_id != ESP_MATTER_COLOR_TEMPERATURE_LIGHT_DEVICE_TYPE_ID)
    return ESP_ERR_NOT_SUPPORTED;
  const FixtureConfig &f = *static_cast<const FixtureConfig *>(priv_data);
  endpoint::color_temperature_light::config_t light;
  light.on_off.on_off = false;
  light.on_off_lighting.start_up_on_off = nullptr;
  light.level_control.current_level = 254;
  light.level_control.on_level = nullptr;
  light.level_control_lighting.start_up_current_level = nullptr;
  light.color_control.color_mode = static_cast<uint8_t>(ColorControl::ColorMode::kColorTemperature);
  light.color_control.enhanced_color_mode = static_cast<uint8_t>(ColorControl::ColorMode::kColorTemperature);
  const uint16_t min = odelic::protocol::step_to_mireds(odelic::protocol::COLOR_STEP_MAX, f.kelvin_warm, f.kelvin_cool);
  const uint16_t max = odelic::protocol::step_to_mireds(0, f.kelvin_warm, f.kelvin_cool);
  light.color_control_color_temperature.color_temperature_mireds = (min + max) / 2;
  light.color_control_color_temperature.color_temp_physical_min_mireds = min;
  light.color_control_color_temperature.color_temp_physical_max_mireds = max;
  light.color_control_color_temperature.couple_color_temp_to_level_min_mireds = min;
  light.color_control_color_temperature.start_up_color_temperature_mireds = nullptr;
  return endpoint::color_temperature_light::add(endpoint, &light);
}

static void create_fixtures(node_t *node, uint16_t aggregator_id) {
  ESP_ERROR_CHECK(esp_matter_bridge::initialize(node, device_type_cb));
  // Forget endpoints of fixtures that were removed in setup.
  uint16_t stored[MAX_BRIDGED_DEVICE_COUNT];
  ESP_ERROR_CHECK(esp_matter_bridge::get_bridged_endpoint_ids(stored));
  for (uint16_t id : stored) {
    if (id == chip::kInvalidEndpointId)
      continue;
    bool wanted = false;
    for (const auto &f : g_config.fixtures)
      wanted |= f.used && f.endpoint_id == id;
    if (!wanted)
      ESP_ERROR_CHECK(esp_matter_bridge::erase_bridged_device_info(id));
  }
  ESP_ERROR_CHECK(esp_matter_bridge::get_bridged_endpoint_ids(stored));
  bool changed = false;
  for (size_t i = 0; i < MAX_FIXTURES; i++) {
    FixtureConfig &f = g_config.fixtures[i];
    if (!f.used)
      continue;
    bool known = false;
    for (uint16_t id : stored)
      known |= f.endpoint_id && id == f.endpoint_id;
    esp_matter_bridge::device_t *dev = known ? esp_matter_bridge::resume_device(node, f.endpoint_id, &f) : nullptr;
    if (!dev)
      dev =
          esp_matter_bridge::create_device(node, aggregator_id, ESP_MATTER_COLOR_TEMPERATURE_LIGHT_DEVICE_TYPE_ID, &f);
    if (!dev) {
      ESP_LOGE(TAG, "could not create endpoint for fixture %u", static_cast<unsigned>(i + 1));
      continue;
    }
    cluster_t *info = cluster::get(dev->endpoint, BridgedDeviceBasicInformation::Id);
    cluster::bridged_device_basic_information::attribute::create_node_label(info, f.name, strlen(f.name));
    s_endpoints[i] = endpoint::get_id(dev->endpoint);
    changed |= f.endpoint_id != s_endpoints[i];
    f.endpoint_id = s_endpoints[i];
    ESP_ERROR_CHECK(endpoint::enable(dev->endpoint));
    // Unreachable until the first confirmed readback.
    esp_matter_attr_val_t no = esp_matter_bool(false);
    lock::ScopedChipStackLock lock(portMAX_DELAY);
    attribute::report(s_endpoints[i], BridgedDeviceBasicInformation::Id,
                      BridgedDeviceBasicInformation::Attributes::Reachable::Id, &no);
  }
  if (changed)
    ESP_ERROR_CHECK(config_save());
}

void matter_bridge_run() {
  node::config_t node_config;
  node_t *node = node::create(&node_config, attribute_cb, identify_cb);
  ABORT_APP_ON_FAILURE(node != nullptr, ESP_LOGE(TAG, "node"));
  endpoint::aggregator::config_t aggregator_config;
  endpoint_t *aggregator = endpoint::aggregator::create(node, &aggregator_config, ENDPOINT_FLAG_NONE, nullptr);
  ABORT_APP_ON_FAILURE(aggregator != nullptr, ESP_LOGE(TAG, "aggregator"));

  esp_openthread_platform_config_t thread = {};
  thread.radio_config.radio_mode = RADIO_MODE_NATIVE;
  thread.host_config.host_connection_mode = HOST_CONNECTION_MODE_NONE;
  thread.port_config.storage_partition_name = "nvs";
  thread.port_config.netif_queue_size = 10;
  thread.port_config.task_queue_size = 10;
  set_openthread_platform_config(&thread);

  ESP_ERROR_CHECK(esp_matter::start(event_cb));
  create_fixtures(node, endpoint::get_id(aggregator));
  odelic::ble_start(state_cb);
  s_accept = true;
  s_running = true;
  lock::ScopedChipStackLock lock(portMAX_DELAY);
  update_ble_permission();
}

void matter_bridge_factory_reset() {
  for (auto &f : g_config.fixtures)
    f.endpoint_id = 0;
  config_save();
  esp_matter_bridge::factory_reset();
  esp_matter::factory_reset();
}

MatterStatus matter_bridge_status() {
  MatterStatus status{};
  if (!s_running)
    return status;
  lock::ScopedChipStackLock lock(portMAX_DELAY);
  auto &server = chip::Server::GetInstance();
  status.running = true;
  status.fabrics = server.GetFabricTable().FabricCount();
  status.window_open = server.GetCommissioningWindowManager().IsCommissioningWindowOpen();
  const chip::RendezvousInformationFlags rendezvous(chip::RendezvousInformationFlag::kBLE);
  char qr[128] = {}, manual[32] = {};
  chip::MutableCharSpan qr_span(qr), manual_span(manual);
  if (GetQRCode(qr_span, rendezvous) == CHIP_NO_ERROR)
    status.qr_payload.assign(qr_span.data(), qr_span.size());
  if (GetManualPairingCode(manual_span, rendezvous) == CHIP_NO_ERROR)
    status.manual_code.assign(manual_span.data(), manual_span.size());
  return status;
}

// The first hub pairs over Bluetooth. Further hubs find the already networked device through DNS-SD.
bool matter_bridge_open_pairing_window() {
  if (!s_running)
    return false;
  lock::ScopedChipStackLock lock(portMAX_DELAY);
  auto &server = chip::Server::GetInstance();
  auto &window = server.GetCommissioningWindowManager();
  if (window.IsCommissioningWindowOpen())
    return true;
  const auto advertise = server.GetFabricTable().FabricCount() ? chip::CommissioningWindowAdvertisement::kDnssdOnly
                                                               : chip::CommissioningWindowAdvertisement::kAllSupported;
  return window.OpenBasicCommissioningWindow(chip::System::Clock::Seconds32(PAIRING_WINDOW_S), advertise) ==
         CHIP_NO_ERROR;
}

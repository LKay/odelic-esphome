// NimBLE central for Odelic fixtures. Login, framing and state machine are ported from
// components/odelic/odelic.cpp in LKay/odelic-esphome (MIT, see ../LICENSE.odelic-esphome).
// All fixture state is owned by one worker task; NimBLE callbacks only post events.
#include "odelic_ble.h"
#include <atomic>
#include <cstring>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <host/ble_hs.h>
#include <host/ble_uuid.h>
#include <psa/crypto.h>
#include "config.h"

namespace odelic {
static const char *TAG = "odelic";

// 9e5d1e47-5c13-43a0-8635-82adffcX386f, X = 0 service, 1 command, 2 status (little-endian).
#define ODELIC_UUID(x) \
  BLE_UUID128_INIT(0x6f, 0x38, x, 0xff, 0xad, 0x82, 0x35, 0x86, 0xa0, 0x43, 0x13, 0x5c, 0x47, 0x1e, 0x5d, 0x9e)
static const ble_uuid128_t SERVICE = ODELIC_UUID(0xc0);
static const ble_uuid128_t COMMAND = ODELIC_UUID(0xc1);
static const ble_uuid128_t STATUS = ODELIC_UUID(0xc2);

static constexpr uint32_t CONNECT_TIMEOUT_MS = 5000;
static constexpr uint32_t GATT_SETUP_TIMEOUT_MS = 8000;
static constexpr uint32_t WRITE_TIMEOUT_MS = 3000;
static constexpr uint32_t TRANSACTION_TIMEOUT_MS = 4000;
static constexpr uint32_t REPLY_ADDRESS_TIMEOUT_MS = 3000;
static constexpr uint32_t SETTLE_MS = 500;
static constexpr uint32_t POLL_MS = 5000;
static constexpr uint32_t DEBOUNCE_MS = 300;
static constexpr uint32_t COMMAND_EXPIRY_MS = 60000;
static constexpr uint8_t MAX_ATTEMPTS = 3;
static constexpr size_t MAX_NOTIFY = 248;

enum class Phase {
  IDLE,
  CONNECTING,
  MTU,
  SERVICES,
  CHARS,
  DESCRIPTORS,
  SUBSCRIBING,
  CHALLENGE,
  LOGIN,
  READY,
  DISCOVERING,
  QUERYING,
  SETTLING
};
enum class Ev : uint8_t {
  COMMAND_IN,
  CONNECTED,
  DISCONNECTED,
  MTU,
  SERVICE,
  SERVICES_DONE,
  CHAR,
  CHARS_DONE,
  DESCRIPTOR,
  DESCRIPTORS_DONE,
  WRITTEN,
  NOTIFY
};

struct Event {
  Ev type;
  uint8_t slot;
  uint16_t generation;  // drops callbacks that belong to an earlier connection
  uint16_t conn;
  uint16_t a, b;  // handles, or command field/value
  int status;
  uint16_t length;
  uint8_t data[MAX_NOTIFY];
};

struct Fixture {
  Phase phase{Phase::IDLE};
  uint32_t phase_at{0}, write_at{0}, poll_at{0}, retry_at{0}, backoff{2000};
  uint16_t generation{0}, conn{BLE_HS_CONN_HANDLE_NONE};
  uint16_t svc_start{0}, svc_end{0}, command_handle{0}, notify_handle{0}, status_end{0}, cccd_handle{0};
  bool write_pending{false}, login_pending{false}, poll_due{true}, fresh{false};
  bool have_mask{false}, have_own{false}, have_fixture{false};
  uint8_t login_reply[19]{}, mask[4]{}, own[4]{}, address[4]{};
  protocol::Status actual{};
  // Requested by Matter, not yet turned into a transaction.
  bool want{false}, set_on{false}, set_level{false}, set_color{false};
  bool want_on{false};
  uint8_t want_level{20}, want_color{0};
  uint32_t want_at{0};
  // Transaction in progress.
  bool active{false};
  bool goal_on_set{false}, goal_level_set{false}, goal_color_set{false}, goal_on{false};
  uint8_t goal_level{20}, goal_color{0}, attempts{0};
  uint32_t goal_at{0};
};

static Fixture s_fixtures[MAX_FIXTURES];
static QueueHandle_t s_queue;
static StateCallback s_callback;
static std::atomic<bool> s_allowed{false};
static uint8_t s_home[4], s_password[4];

static uint32_t now_ms() { return static_cast<uint32_t>(esp_timer_get_time() / 1000); }
static bool reached(uint32_t deadline) { return static_cast<int32_t>(now_ms() - deadline) >= 0; }

// ---- NimBLE callbacks (host task) -----------------------------------------------------
static void *token(size_t slot) {
  return reinterpret_cast<void *>(static_cast<uintptr_t>(slot | (s_fixtures[slot].generation << 8)));
}
static Event make(Ev type, void *arg, uint16_t conn, int status) {
  const uintptr_t v = reinterpret_cast<uintptr_t>(arg);
  Event e{};
  e.type = type;
  e.slot = v & 0xff;
  e.generation = v >> 8;
  e.conn = conn;
  e.status = status;
  return e;
}
static void post(const Event &e) {
  if (xQueueSend(s_queue, &e, pdMS_TO_TICKS(50)) != pdTRUE)
    ESP_LOGE(TAG, "event queue full");
}
static int gap_cb(ble_gap_event *event, void *arg) {
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
      post(make(Ev::CONNECTED, arg, event->connect.conn_handle, event->connect.status));
      break;
    case BLE_GAP_EVENT_DISCONNECT:
      post(make(Ev::DISCONNECTED, arg, event->disconnect.conn.conn_handle, event->disconnect.reason));
      break;
    case BLE_GAP_EVENT_NOTIFY_RX: {
      Event e = make(Ev::NOTIFY, arg, event->notify_rx.conn_handle, 0);
      const uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
      if (len > MAX_NOTIFY || os_mbuf_copydata(event->notify_rx.om, 0, len, e.data) != 0)
        break;
      e.length = len;
      e.a = event->notify_rx.attr_handle;
      post(e);
      break;
    }
    default:
      break;
  }
  return 0;
}
static int mtu_cb(uint16_t conn, const ble_gatt_error *error, uint16_t, void *arg) {
  post(make(Ev::MTU, arg, conn, error->status));
  return 0;
}
static int svc_cb(uint16_t conn, const ble_gatt_error *error, const ble_gatt_svc *svc, void *arg) {
  if (error->status == 0) {
    Event e = make(Ev::SERVICE, arg, conn, 0);
    e.a = svc->start_handle;
    e.b = svc->end_handle;
    post(e);
  } else {
    post(make(Ev::SERVICES_DONE, arg, conn, error->status == BLE_HS_EDONE ? 0 : error->status));
  }
  return 0;
}
static int chr_cb(uint16_t conn, const ble_gatt_error *error, const ble_gatt_chr *chr, void *arg) {
  if (error->status == 0) {
    Event e = make(Ev::CHAR, arg, conn, 0);
    e.a = chr->def_handle;
    e.b = chr->val_handle;
    if (!ble_uuid_cmp(&chr->uuid.u, &COMMAND.u))
      e.length = 1;
    if (!ble_uuid_cmp(&chr->uuid.u, &STATUS.u))
      e.length = 2;
    post(e);
  } else {
    post(make(Ev::CHARS_DONE, arg, conn, error->status == BLE_HS_EDONE ? 0 : error->status));
  }
  return 0;
}
static int dsc_cb(uint16_t conn, const ble_gatt_error *error, uint16_t, const ble_gatt_dsc *dsc, void *arg) {
  if (error->status == 0) {
    if (ble_uuid_u16(&dsc->uuid.u) == 0x2902) {
      Event e = make(Ev::DESCRIPTOR, arg, conn, 0);
      e.a = dsc->handle;
      post(e);
    }
  } else {
    post(make(Ev::DESCRIPTORS_DONE, arg, conn, error->status == BLE_HS_EDONE ? 0 : error->status));
  }
  return 0;
}
static int write_cb(uint16_t conn, const ble_gatt_error *error, ble_gatt_attr *, void *arg) {
  post(make(Ev::WRITTEN, arg, conn, error->status));
  return 0;
}

// ---- Crypto ----------------------------------------------------------------------------
static bool aes_ecb(const char *suffix, bool encrypt, const uint8_t *in, uint8_t *out, size_t size) {
  uint8_t key[16];
  for (size_t i = 0; i < 4; i++) {
    key[2 * i] = s_home[i];
    key[2 * i + 1] = s_password[i];
  }
  memcpy(key + 8, suffix, 8);
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&attr, 128);
  psa_set_key_algorithm(&attr, PSA_ALG_ECB_NO_PADDING);
  psa_set_key_usage_flags(&attr, encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
  psa_key_id_t id;
  if (psa_import_key(&attr, key, sizeof(key), &id) != PSA_SUCCESS)
    return false;
  size_t written = 0;
  const psa_status_t status = encrypt ? psa_cipher_encrypt(id, PSA_ALG_ECB_NO_PADDING, in, size, out, size, &written)
                                      : psa_cipher_decrypt(id, PSA_ALG_ECB_NO_PADDING, in, size, out, size, &written);
  psa_destroy_key(id);
  return status == PSA_SUCCESS && written == size;
}

// ---- State machine (worker task) -------------------------------------------------------
static void enter(Fixture &f, Phase phase) {
  f.phase = phase;
  f.phase_at = now_ms();
}
static void reset_link(size_t slot) {
  Fixture &f = s_fixtures[slot];
  const bool was_reachable = f.actual.known;
  f.generation++;
  f.conn = BLE_HS_CONN_HANDLE_NONE;
  f.svc_start = f.svc_end = f.command_handle = f.notify_handle = f.status_end = f.cccd_handle = 0;
  f.write_pending = f.login_pending = f.fresh = f.active = false;
  f.have_mask = f.have_own = f.have_fixture = false;
  f.poll_due = true;
  f.actual = {};
  f.retry_at = now_ms() + f.backoff;
  f.backoff = f.backoff < 30000 ? f.backoff * 2 : 30000;
  enter(f, Phase::IDLE);
  if (was_reachable)
    s_callback(slot, false, f.actual);
}
static void fail(size_t slot, const char *reason) {
  Fixture &f = s_fixtures[slot];
  ESP_LOGW(TAG, "fixture %u: %s", static_cast<unsigned>(slot + 1), reason);
  if (f.phase == Phase::CONNECTING)
    ble_gap_conn_cancel();
  else if (f.conn != BLE_HS_CONN_HANDLE_NONE)
    ble_gap_terminate(f.conn, BLE_ERR_REM_USER_CONN_TERM);
  reset_link(slot);
}
static bool write_attr(size_t slot, uint16_t handle, const uint8_t *data, size_t size) {
  Fixture &f = s_fixtures[slot];
  if (f.write_pending || !handle)
    return false;
  if (ble_gattc_write_flat(f.conn, handle, data, size, write_cb, token(slot)) != 0) {
    fail(slot, "GATT write could not be queued");
    return false;
  }
  f.write_pending = true;
  f.write_at = now_ms();
  return true;
}
static void connect_fixture(size_t slot) {
  Fixture &f = s_fixtures[slot];
  const FixtureConfig &cfg = g_config.fixtures[slot];
  uint8_t own_type;
  if (ble_hs_id_infer_auto(0, &own_type) != 0)
    return;
  ble_addr_t peer = {};
  peer.type = cfg.addr_random ? BLE_ADDR_RANDOM : BLE_ADDR_PUBLIC;
  memcpy(peer.val, cfg.addr, 6);
  enter(f, Phase::CONNECTING);
  const int rc = ble_gap_connect(own_type, &peer, CONNECT_TIMEOUT_MS, nullptr, gap_cb, token(slot));
  if (rc != 0) {
    ESP_LOGW(TAG, "fixture %u: connect not started (%d)", static_cast<unsigned>(slot + 1), rc);
    reset_link(slot);
  }
}
static void start_query(size_t slot) {
  Fixture &f = s_fixtures[slot];
  if (!f.have_own || f.write_pending)
    return;
  uint8_t ping[] = {3, 255, 255, 255, 255, 0xfe, 0, 0, 0, 0};
  memcpy(ping + 6, f.own, 4);
  f.have_fixture = f.fresh = false;
  enter(f, Phase::DISCOVERING);
  write_attr(slot, f.command_handle, ping, sizeof(ping));
}
static bool login(size_t slot, const uint8_t *challenge) {
  Fixture &f = s_fixtures[slot];
  uint8_t plain[16], answer[16], reply[19] = {1, 0x16, 3};
  if (!aes_ecb("LOGINKEY", false, challenge, plain, 16) || memcmp(plain, s_home, 4))
    return false;
  memcpy(f.mask, plain + 4, 4);
  f.have_mask = true;
  memcpy(answer, s_home, 4);
  memcpy(answer + 4, s_password, 4);
  memcpy(answer + 8, plain + 4, 4);
  memset(answer + 12, 4, 4);
  if (!aes_ecb("LOGINKEY", true, answer, reply + 3, 16))
    return false;
  memcpy(f.login_reply, reply, sizeof(reply));
  f.login_pending = true;  // sent after the challenge request is acknowledged
  return true;
}
static size_t decrypt(const Fixture &f, const uint8_t *data, size_t size, uint8_t *plain) {
  if (!f.have_mask || size < 22 || size > 246 || (size - 6) % 16)
    return 0;
  uint8_t cipher[240];
  const size_t length = size - 6;
  for (size_t i = 0; i < length; i++)
    cipher[i] = data[i + 6] ^ f.mask[i % 4];
  if (!aes_ecb("EVENTKEY", false, cipher, plain, length))
    return 0;
  const uint8_t padding = plain[length - 1];
  if (padding < 1 || padding > 16)
    return 0;
  for (size_t i = length - padding; i < length; i++)
    if (plain[i] != padding)
      return 0;
  return length - padding;
}
static void notify(size_t slot, const uint8_t *data, size_t size) {
  Fixture &f = s_fixtures[slot];
  if (size == 18 && data[0] == 2 && data[1] == 0x20 && f.phase == Phase::CHALLENGE) {
    if (!login(slot, data + 2))
      fail(slot, "login challenge mismatch (check the lighting ID)");
    return;
  }
  if (size == 3 && data[0] == 2 && data[1] == 0x16 && f.phase == Phase::LOGIN) {
    if (data[2] != 0)
      return fail(slot, "login rejected");
    ESP_LOGI(TAG, "fixture %u: logged in", static_cast<unsigned>(slot + 1));
    f.poll_due = true;
    enter(f, Phase::READY);
    return;
  }
  if (size == 6 && data[0] == 1 && data[1] == 0x0a) {
    if (f.have_own && memcmp(f.own, data + 2, 4)) {
      f.have_fixture = f.fresh = false;
      f.poll_due = true;
      if (f.phase == Phase::DISCOVERING || f.phase == Phase::QUERYING)
        enter(f, Phase::READY);
    }
    memcpy(f.own, data + 2, 4);
    f.have_own = true;
    return;
  }
  if (size < 22 || data[0] != 6 || !f.have_own || memcmp(data + 1, f.own, 4))
    return;
  uint8_t plain[240];
  const size_t length = decrypt(f, data, size, plain);
  if (!length)
    return;
  if (data[5] == 0xff && length >= 14 && f.phase == Phase::DISCOVERING) {
    if (memcmp(plain, g_config.fixtures[slot].addr, 6))
      return;  // another fixture on the same network
    memcpy(f.address, plain + 6, 4);
    f.have_fixture = true;
    return;
  }
  if (data[5] == 0x27 && f.have_fixture && f.phase == Phase::QUERYING &&
      protocol::parse_status(plain, length, f.address, f.actual)) {
    f.fresh = true;
    f.poll_due = false;
    f.poll_at = now_ms() + POLL_MS;
    f.backoff = 2000;
    enter(f, Phase::READY);
    // Do not report an old state over a command that is still being applied.
    if (!f.want && !f.active)
      s_callback(slot, true, f.actual);
  }
}
static void finish(size_t slot) {
  Fixture &f = s_fixtures[slot];
  f.active = false;
  if (!f.want && f.actual.known)
    s_callback(slot, true, f.actual);
}
static void apply(size_t slot) {
  Fixture &f = s_fixtures[slot];
  protocol::Intent intent;
  intent.kind = protocol::Kind::LIGHT;
  intent.on = f.goal_on_set ? f.goal_on : f.actual.on;
  intent.brightness = f.goal_level_set  ? f.goal_level
                      : f.actual.levels ? protocol::BRIGHTNESS_STEPS - f.actual.dimming
                                        : protocol::BRIGHTNESS_STEPS;
  intent.set_color = f.goal_color_set;
  intent.color = f.goal_color;
  const protocol::Plan plan = protocol::plan(f.actual, intent);
  if (plan.action == protocol::Action::DONE)
    return finish(slot);
  if (plan.action == protocol::Action::REJECT || f.attempts >= MAX_ATTEMPTS) {
    ESP_LOGW(TAG, "fixture %u: command not confirmed", static_cast<unsigned>(slot + 1));
    return finish(slot);
  }
  std::array<uint8_t, 18> packet;
  if (!protocol::setting(f.address, f.own, g_config.fixtures[slot].unit, plan.color, plan.dimming, packet))
    return finish(slot);
  if (write_attr(slot, f.command_handle, packet.data(), packet.size())) {
    f.attempts++;
    f.fresh = false;
    enter(f, Phase::SETTLING);
  }
}
static void command(size_t slot, Field field, uint8_t value) {
  Fixture &f = s_fixtures[slot];
  if (!f.want)
    f.set_on = f.set_level = f.set_color = false;
  if (field == Field::ON) {
    f.set_on = true;
    f.want_on = value != 0;
  } else if (field == Field::LEVEL) {
    f.set_level = true;
    f.want_level = value;
  } else {
    f.set_color = true;
    f.want_color = value;
  }
  f.want = true;
  f.want_at = now_ms();
}
// Moves a settled request into the transaction, merging with one still in progress.
static void promote(Fixture &f) {
  if (!f.active)
    f.goal_on_set = f.goal_level_set = f.goal_color_set = false;
  if (f.set_on)
    f.goal_on_set = true, f.goal_on = f.want_on;
  if (f.set_level)
    f.goal_level_set = true, f.goal_level = f.want_level;
  if (f.set_color)
    f.goal_color_set = true, f.goal_color = f.want_color;
  f.want = false;
  f.active = true;
  f.attempts = 0;
  f.goal_at = f.want_at;
  f.fresh = false;  // always re-read the fixture before writing
  f.poll_due = true;
}
static void handle(const Event &e) {
  if (e.slot >= MAX_FIXTURES)
    return;
  Fixture &f = s_fixtures[e.slot];
  if (e.type == Ev::COMMAND_IN)
    return command(e.slot, static_cast<Field>(e.a), e.b);
  if (e.generation != f.generation) {
    // A connection we gave up on completed late: close it.
    if (e.type == Ev::CONNECTED && e.status == 0)
      ble_gap_terminate(e.conn, BLE_ERR_REM_USER_CONN_TERM);
    return;
  }
  switch (e.type) {
    case Ev::CONNECTED:
      if (e.status != 0)
        return reset_link(e.slot);
      f.conn = e.conn;
      enter(f, Phase::MTU);
      // The login reply and state notifications exceed the default 23-byte MTU.
      if (ble_gattc_exchange_mtu(f.conn, mtu_cb, token(e.slot)) != 0)
        fail(e.slot, "MTU exchange failed");
      break;
    case Ev::DISCONNECTED:
      ESP_LOGW(TAG, "fixture %u: disconnected (%d)", e.slot + 1, e.status);
      reset_link(e.slot);
      break;
    case Ev::MTU:
      if (e.status != 0)
        return fail(e.slot, "MTU exchange rejected");
      enter(f, Phase::SERVICES);
      if (ble_gattc_disc_svc_by_uuid(f.conn, &SERVICE.u, svc_cb, token(e.slot)) != 0)
        fail(e.slot, "service discovery");
      break;
    case Ev::SERVICE:
      f.svc_start = e.a;
      f.svc_end = f.status_end = e.b;
      break;
    case Ev::SERVICES_DONE:
      if (e.status != 0 || !f.svc_start)
        return fail(e.slot, "Odelic service missing");
      enter(f, Phase::CHARS);
      if (ble_gattc_disc_all_chrs(f.conn, f.svc_start, f.svc_end, chr_cb, token(e.slot)) != 0)
        fail(e.slot, "characteristic discovery");
      break;
    case Ev::CHAR:
      if (e.length == 1)
        f.command_handle = e.b;
      if (e.length == 2)
        f.notify_handle = e.b;
      if (f.notify_handle && e.a > f.notify_handle && e.a - 1 < f.status_end)
        f.status_end = e.a - 1;
      break;
    case Ev::CHARS_DONE:
      if (e.status != 0 || !f.command_handle || !f.notify_handle)
        return fail(e.slot, "characteristics missing");
      enter(f, Phase::DESCRIPTORS);
      if (ble_gattc_disc_all_dscs(f.conn, f.notify_handle, f.status_end, dsc_cb, token(e.slot)) != 0)
        fail(e.slot, "descriptor discovery");
      break;
    case Ev::DESCRIPTOR:
      if (!f.cccd_handle)
        f.cccd_handle = e.a;
      break;
    case Ev::DESCRIPTORS_DONE: {
      if (e.status != 0 || !f.cccd_handle)
        return fail(e.slot, "notification descriptor missing");
      enter(f, Phase::SUBSCRIBING);
      const uint8_t enable[] = {1, 0};
      write_attr(e.slot, f.cccd_handle, enable, sizeof(enable));
      break;
    }
    case Ev::WRITTEN:
      f.write_pending = false;
      if (e.status != 0)
        return fail(e.slot, "GATT write rejected");
      if (f.phase == Phase::SUBSCRIBING) {
        enter(f, Phase::CHALLENGE);
        const uint8_t request[] = {1, 0x20};
        write_attr(e.slot, f.command_handle, request, sizeof(request));
      }
      break;
    case Ev::NOTIFY:
      if (e.a == f.notify_handle)
        notify(e.slot, e.data, e.length);
      break;
    default:
      break;
  }
}
static void tick(size_t slot, bool &connecting) {
  Fixture &f = s_fixtures[slot];
  if (f.want && reached(f.want_at + COMMAND_EXPIRY_MS))
    f.want = false;
  if (f.active && reached(f.goal_at + COMMAND_EXPIRY_MS))
    f.active = false;
  if (f.phase == Phase::IDLE) {
    if (s_allowed && !connecting && ble_hs_synced() && reached(f.retry_at)) {
      connect_fixture(slot);
      connecting = f.phase == Phase::CONNECTING;
    }
    return;
  }
  const uint32_t elapsed = now_ms() - f.phase_at;
  if (f.phase == Phase::CONNECTING) {
    if (elapsed > CONNECT_TIMEOUT_MS + 1000)
      fail(slot, "connect timeout");
    return;
  }
  if (f.write_pending) {
    if (now_ms() - f.write_at > WRITE_TIMEOUT_MS)
      fail(slot, "write acknowledgement timeout");
    return;
  }
  const uint32_t limit = f.phase < Phase::CHALLENGE ? GATT_SETUP_TIMEOUT_MS : TRANSACTION_TIMEOUT_MS;
  if (f.phase != Phase::READY && elapsed > limit)
    return fail(slot, "transaction timeout");
  if (f.phase == Phase::CHALLENGE && f.login_pending) {
    f.login_pending = false;
    enter(f, Phase::LOGIN);
    write_attr(slot, f.command_handle, f.login_reply, sizeof(f.login_reply));
  } else if (f.phase == Phase::DISCOVERING && f.have_fixture) {
    uint8_t query[] = {3, 0, 0, 0, 0, 0x20, 0, 0, 0, 0, 0x70};
    memcpy(query + 1, f.address, 4);
    memcpy(query + 6, f.own, 4);
    enter(f, Phase::QUERYING);
    write_attr(slot, f.command_handle, query, sizeof(query));
  } else if (f.phase == Phase::SETTLING && elapsed >= SETTLE_MS) {
    start_query(slot);
  } else if (f.phase == Phase::READY) {
    if (!f.have_own) {
      if (elapsed > REPLY_ADDRESS_TIMEOUT_MS)
        fail(slot, "no reply address");
      return;
    }
    if (f.want && f.actual.known && now_ms() - f.want_at >= DEBOUNCE_MS)
      promote(f);
    if (f.active && f.fresh)
      apply(slot);
    else if (f.poll_due || f.active || reached(f.poll_at))
      start_query(slot);
  }
}
static void worker(void *) {
  static Event event;
  uint32_t last_warning = 0;
  while (true) {
    if (xQueueReceive(s_queue, &event, pdMS_TO_TICKS(50)) == pdTRUE) {
      do
        handle(event);
      while (xQueueReceive(s_queue, &event, 0) == pdTRUE);
    }
    bool connecting = false;
    for (const auto &f : s_fixtures)
      connecting |= f.phase == Phase::CONNECTING;
    for (size_t i = 0; i < MAX_FIXTURES; i++)
      if (g_config.fixtures[i].used)
        tick(i, connecting);
    if (s_allowed && !ble_hs_synced() && now_ms() - last_warning > 10000) {
      last_warning = now_ms();
      ESP_LOGW(TAG, "waiting for the BLE host started by Matter");
    }
  }
}

void ble_start(StateCallback callback) {
  s_callback = callback;
  ESP_ERROR_CHECK(psa_crypto_init() == PSA_SUCCESS ? ESP_OK : ESP_FAIL);
  // First four digits: decimal home ID, little-endian. Last four: ASCII password bytes.
  unsigned home = 0;
  for (size_t i = 0; i < 4; i++)
    home = home * 10 + (g_config.lighting_id[i] - '0');
  for (size_t i = 0; i < 4; i++) {
    s_home[i] = home >> (8 * i);
    s_password[i] = g_config.lighting_id[i + 4];
  }
  s_queue = xQueueCreate(32, sizeof(Event));
  ESP_ERROR_CHECK(s_queue ? ESP_OK : ESP_ERR_NO_MEM);
  ESP_ERROR_CHECK(xTaskCreate(worker, "odelic", 6144, nullptr, 5, nullptr) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
void ble_set_allowed(bool allowed) { s_allowed = allowed; }
void ble_command(size_t slot, Field field, uint8_t value) {
  if (!s_queue)
    return;
  Event e{};
  e.type = Ev::COMMAND_IN;
  e.slot = slot;
  e.a = static_cast<uint16_t>(field);
  e.b = value;
  if (xQueueSend(s_queue, &e, 0) != pdTRUE)
    ESP_LOGE(TAG, "command dropped: queue full");
}
}  // namespace odelic

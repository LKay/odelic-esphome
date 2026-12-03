#include <cassert>
#include <cstdio>
#include <cstring>
#include "../main/button.h"
#include "../main/form.h"
#include "../main/matter_payload.h"
#include "../main/protocol.h"
#include "../main/text.h"
using namespace odelic::protocol;
int main() {
  assert(matter_to_level(1) == 1 && matter_to_level(254) == 20 && matter_to_level(127) == 10);
  for (int l = 1; l <= 20; l++)
    assert(matter_to_level(level_to_matter(l)) == l);
  for (int s = 0; s <= 20; s++)
    assert(mireds_to_step(step_to_mireds(s, 2700, 6500), 2700, 6500) == s);
  assert(mireds_to_step(500, 2700, 6500) == 0 && mireds_to_step(100, 2700, 6500) == 20);
  Status off{true, false, false, POWER_OFF_LEVEL, POWER_OFF_LEVEL};
  assert(plan(off, {Kind::LIGHT, true, 10, 0, false}).action == Action::POWER_ON);
  Status on{true, true, true, 5, 0};
  Plan p = plan(on, {Kind::LIGHT, true, 10, 0, false});
  assert(p.action == Action::SET && p.color == 5 && p.dimming == 10);
  uint8_t a[6];
  assert(text::parse_mac("AA:BB:CC:DD:EE:0f", a) && a[0] == 0x0f && a[5] == 0xAA);
  assert(text::format_mac(a) == "AA:BB:CC:DD:EE:0F");
  assert(!text::parse_mac("AA:BB", a) && !text::parse_mac("GG:BB:CC:DD:EE:FF", a));
  auto f = text::parse_form("name0=Living+room&mac0=AA%3ABB&x=%zz");
  assert(f["name0"] == "Living room" && f["mac0"] == "AA:BB" && f["x"] == "%zz");
  assert(text::html_escape("<\"a'&>") == "&lt;&quot;a&#39;&amp;&gt;");
  assert(text::valid_lighting_id("01234567") && !text::valid_lighting_id("1234567a"));
  long n;
  assert(text::parse_number("255", 0, 255, n) && !text::parse_number("256", 0, 255, n) &&
         !text::parse_number("-1", 0, 255, n));
  using button::Gesture;
  assert(button::on_release(100) == Gesture::NONE && button::on_release(3000) == Gesture::HOTSPOT);
  assert(button::on_release(9000) == Gesture::NONE && button::on_release(12000) == Gesture::FORGET_WIFI);
  assert(button::on_release(17000) == Gesture::NONE);
  AppConfig current{};
  form::Fields in{{"security", "1"},           {"ssid", "home"},  {"pass", "password1"},
                  {"lighting_id", "00010007"}, {"name3", "Desk"}, {"mac3", "ec:c5:7f:01:02:03"}};
  form::Result r = form::apply(in, current);
  assert(r.error.empty() && r.config.fixtures[0].used && !r.config.fixtures[1].used);
  assert(r.config.kelvin_warm == 2700 && text::odelic_address(r.config.fixtures[0].addr));
  // blank password keeps the saved one only for the same network
  AppConfig saved = r.config;
  saved.fixtures[0].endpoint_id = 7;
  in["pass"] = "";
  r = form::apply(in, saved);
  assert(r.error.empty() && !strcmp(r.config.wifi_pass, "password1") && r.config.fixtures[0].endpoint_id == 7);
  in["ssid"] = "other";
  assert(!form::apply(in, saved).error.empty());
  in = {{"security", "2"}, {"ssid", "corp"}, {"user", "me"}, {"pass", "x"}, {"ca", "junk"}};
  assert(!form::apply(in, saved).error.empty());
  in["ca"] = "-----BEGIN CERTIFICATE-----\nAA\n-----END CERTIFICATE-----";
  r = form::apply(in, saved);
  assert(r.error.empty() && r.ca.find("BEGIN CERTIFICATE") != std::string::npos);
  in = {{"security", "1"}, {"ssid", ""}};
  r = form::apply(in, saved);
  assert(r.error.empty() && !r.config.wifi_ssid[0] && !r.config.wifi_pass[0]);
  in = {{"security", "0"}, {"ssid", "open"}, {"name0", "x"}};
  assert(!form::apply(in, saved).error.empty());
  in = {{"security", "0"}, {"ssid", "open"}, {"mac0", "EC:C5:7F:01:02:03"}, {"mac1", "ec:c5:7f:01:02:03"}};
  assert(!form::apply(in, saved).error.empty());
  assert(text::json_string("a\"b\\\n") == "\"a\\\"b\\\\?\"");
  const std::string normal = form::page(saved, {true, "", "", ""});
  assert(normal.find("name=\"code\"") == std::string::npos && normal.find("Advanced") == std::string::npos);
  assert(text::same_site("192.168.1.100", "http://192.168.1.100") && text::same_site("odelic-AB12.local:80", ""));
  assert(!text::same_site("192.168.1.100", "http://evil.example") && !text::same_site("192.168.1.100", "null"));
  assert(!text::same_site("evil.example", "http://evil.example") && !text::same_site("odelic-x.evil.com", ""));
  AppConfig corp = saved;
  corp.wifi_security = WifiSecurity::ENTERPRISE_PEAP;
  form::copy(corp.wifi_ssid, sizeof(corp.wifi_ssid), "corp");
  form::copy(corp.wifi_user, sizeof(corp.wifi_user), "me");
  in = {{"security", "2"}, {"ssid", "corp"}, {"user", "me"}};
  assert(form::apply(in, corp).error.empty());
  in["ca"] = "-----BEGIN CERTIFICATE-----\r\nAA\r\n-----END CERTIFICATE-----";
  r = form::apply(in, corp);
  assert(r.error.empty() && r.ca == "-----BEGIN CERTIFICATE-----\nAA\n-----END CERTIFICATE-----");
  assert(form::page(corp, {true, r.ca, "", ""}).find(r.ca + "</textarea>") != std::string::npos);
  in["ca"] = "";
  r = form::apply(in, corp);
  assert(r.error.empty() && r.ca.empty());
  // published Matter test values (VID 0xFFF1, PID 0x8000, discriminator 3840, passcode 20202021)
  assert(payload::manual_code(20202021, 3840) == "34970112332");
  assert(payload::qr_payload(0xFFF1, 0x8000, 3840, 20202021) == "MT:Y.K9042C00KA0648G00");
  assert(payload::valid_passcode(1) && payload::valid_passcode(99999998));
  assert(!payload::valid_passcode(0) && !payload::valid_passcode(11111111) && !payload::valid_passcode(12345678));
  assert(!payload::valid_passcode(87654321) && !payload::valid_passcode(99999999));
  in = {{"security", "0"}, {"ssid", "open"}, {"warm", "3000"}, {"cool", "5000"}};
  r = form::apply(in, saved);
  assert(r.error.empty() && r.config.kelvin_warm == 3000 && r.config.kelvin_cool == 5000);
  in["warm"] = "6000";
  assert(!form::apply(in, saved).error.empty());
  assert(form::code_text("34970112332", "MT:X").find("3497-011-2332") != std::string::npos);
  assert(form::page(saved, {true, "", "", ""}).find("name=\"lighting_id\" value=\"00010007\"") != std::string::npos);
  assert(form::page(saved, {false, "", "", ""}).find("name=\"lighting_id\" value=\"00010007\"") != std::string::npos);
  const std::string shown = form::page(saved, {true, "", "", ""});
  assert(shown.find("id=\"pass\" name=\"pass\" value=\"password1\"") != std::string::npos);
  assert(shown.find("id=\"lighting_id\" name=\"lighting_id\" value=\"00010007\"") != std::string::npos);
  assert(form::fixture_row("0", saved.fixtures[0]).find("readonly") != std::string::npos);
  assert(form::fixture_row("0", FixtureConfig{}).find("readonly") == std::string::npos);
  puts("all host tests passed");
}

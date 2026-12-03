#include <cassert>
#include <cstdio>
#include <cstring>
#include "../main/button.h"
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
  puts("all host tests passed");
}

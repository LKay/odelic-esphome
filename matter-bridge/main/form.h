// Setup page rendering and form validation (host-testable).
#pragma once
#include <cstring>
#include <map>
#include <string>
#include "settings.h"
#include "text.h"

namespace form {
using Fields = std::map<std::string, std::string>;

enum class CaAction { KEEP, REMOVE, REPLACE };

struct Result {
  std::string error;  // empty = accepted
  AppConfig config;
  CaAction ca_action{CaAction::KEEP};
  std::string ca;
};

inline void copy(char *out, size_t size, const std::string &in) {
  memset(out, 0, size);
  memcpy(out, in.data(), in.size() < size ? in.size() : size - 1);
}

inline std::string apply_wifi(Fields &in, const AppConfig &current, Result &r) {
  AppConfig &next = r.config;
  const std::string ssid = in["ssid"], pass = in["pass"], user = in["user"], identity = in["identity"];
  long security;
  if (!text::parse_number(in["security"], 0, 3, security))
    return "Choose a Wi-Fi security type";
  const auto type = static_cast<WifiSecurity>(security);
  // A saved password is only reused for the same network, security type, user and certificate: the certificate
  // decides which server receives the password.
  const bool same_server =
      !is_enterprise(type) || (user == current.wifi_user && in["ca"].empty() && in["ca_remove"] != "1");
  const bool same = ssid == current.wifi_ssid && type == current.wifi_security && same_server;
  const std::string password = !pass.empty() ? pass : same ? std::string(current.wifi_pass) : std::string();
  if (ssid.empty()) {  // Wi-Fi switched off
    next.wifi_security = WifiSecurity::OPEN;
    copy(next.wifi_ssid, sizeof(next.wifi_ssid), "");
    copy(next.wifi_pass, sizeof(next.wifi_pass), "");
    copy(next.wifi_user, sizeof(next.wifi_user), "");
    copy(next.wifi_identity, sizeof(next.wifi_identity), "");
    r.ca_action = CaAction::REMOVE;
    return "";
  }
  if (ssid.size() > 32)
    return "Wi-Fi name is too long";
  if (password.size() > 64 || user.size() > 64 || identity.size() > 64)
    return "Wi-Fi credentials are too long (64 characters)";
  if (type == WifiSecurity::PERSONAL && password.size() < 8)
    return "Wi-Fi password needs at least 8 characters";
  if (is_enterprise(type) && (user.empty() || password.empty()))
    return "Enterprise Wi-Fi needs a username and password";
  next.wifi_security = type;
  copy(next.wifi_ssid, sizeof(next.wifi_ssid), ssid);
  copy(next.wifi_pass, sizeof(next.wifi_pass), type == WifiSecurity::OPEN ? "" : password);
  copy(next.wifi_user, sizeof(next.wifi_user), is_enterprise(type) ? user : "");
  copy(next.wifi_identity, sizeof(next.wifi_identity), is_enterprise(type) ? identity : "");
  const std::string ca = in["ca"];
  if (!is_enterprise(type) || in["ca_remove"] == "1" || ssid != current.wifi_ssid)
    r.ca_action = CaAction::REMOVE;
  if (is_enterprise(type) && !ca.empty()) {
    if (ca.size() > MAX_CA_CERT || ca.find("-----BEGIN CERTIFICATE-----") == std::string::npos ||
        ca.find("-----END CERTIFICATE-----") == std::string::npos)
      return "CA certificate must be PEM text (up to 3500 bytes)";
    r.ca_action = CaAction::REPLACE;
    r.ca = ca;
  }
  return "";
}

inline std::string apply_fixtures(Fields &in, const AppConfig &current, AppConfig &next) {
  size_t count = 0;
  memset(next.fixtures, 0, sizeof(next.fixtures));
  for (size_t i = 0; i < MAX_FIXTURES; i++) {
    const std::string n = std::to_string(i), mac = in["mac" + n];
    if (mac.empty()) {
      if (!in["name" + n].empty())
        return "Fixture \"" + in["name" + n] + "\" needs a MAC address";
      continue;
    }
    FixtureConfig &f = next.fixtures[count];
    const std::string where = "Fixture " + std::to_string(count + 1) + ": ";
    if (!text::parse_mac(mac, f.addr))
      return where + "invalid MAC address";
    const std::string name = in["name" + n].empty() ? "Odelic " + std::to_string(count + 1) : in["name" + n];
    if (name.size() > 24)
      return where + "name is too long (24 bytes)";
    for (size_t j = 0; j < count; j++)
      if (!memcmp(next.fixtures[j].addr, f.addr, 6))
        return where + "duplicate MAC address";
    copy(f.name, sizeof(f.name), name);
    f.used = true;
    f.addr_random = in["type" + n] == "1";
    // Keep the Matter endpoint when the same fixture stays configured, even if it moves rows.
    for (const auto &old : current.fixtures)
      if (old.used && !memcmp(old.addr, f.addr, 6))
        f.endpoint_id = old.endpoint_id;
    count++;
  }
  return "";
}

// A partial configuration is accepted, so Wi-Fi can be set up first.
inline Result apply(Fields &in, const AppConfig &current) {
  Result r;
  r.config = current;
  const std::string id = in["lighting_id"];
  if (!id.empty()) {
    if (!text::valid_lighting_id(id)) {
      r.error = "Lighting ID must be 8 digits";
      return r;
    }
    copy(r.config.lighting_id, sizeof(r.config.lighting_id), id);
  }
  long warm = current.kelvin_warm, cool = current.kelvin_cool;  // blank keeps
  if ((!in["warm"].empty() && !text::parse_number(in["warm"], 1000, 20000, warm)) ||
      (!in["cool"].empty() && !text::parse_number(in["cool"], 1000, 20000, cool)) || warm >= cool) {
    r.error = "Check the colour range";
    return r;
  }
  r.config.kelvin_warm = warm;
  r.config.kelvin_cool = cool;
  r.error = apply_wifi(in, current, r);
  if (r.error.empty())
    r.error = apply_fixtures(in, current, r.config);
  return r;
}

inline std::string input(const std::string &label, const std::string &name, const std::string &value,
                         const char *type = "text", const char *extra = "") {
  return "<label>" + label + "<input type=\"" + type + "\" name=\"" + name + "\" value=\"" + text::html_escape(value) +
         "\" " + extra + "></label>";
}
// A plain eye; the slash is shown (by CSS) while the value is visible.
static const char *const EYE =
    "<svg class=\"eye\" viewBox=\"0 0 24 24\" aria-hidden=\"true\"><path d=\"M2 12q10-14 20 0-10 14-20 0z\"/>"
    "<circle cx=\"12\" cy=\"12\" r=\"3\"/><path class=\"slash\" d=\"M4 20 20 4\"/></svg>";

// Masked, with a button that reveals it. new-password stops the browser from filling in some other saved login.
inline std::string secret(const std::string &label, const std::string &name, const std::string &value,
                          const char *extra) {
  return "<label for=\"" + name + "\">" + label + "</label><div class=\"secret\"><input type=\"password\" id=\"" +
         name + "\" name=\"" + name + "\" value=\"" + text::html_escape(value) + "\" autocomplete=\"new-password\" " +
         extra + "><button type=\"button\" class=\"reveal\" data-for=\"" + name + "\" aria-label=\"Show\">" + EYE +
         "</button></div>";
}
inline std::string option(int value, int selected, const char *label) {
  return "<option value=\"" + std::to_string(value) + "\"" + (value == selected ? " selected" : "") + ">" + label +
         "</option>";
}
inline std::string fixture_row(const std::string &n, const FixtureConfig &f) {
  std::string p = "<fieldset class=\"fixture\"><legend>Fixture</legend>";
  p += input("Name", "name" + n, f.used ? f.name : "", "text", "maxlength=\"24\"");
  // Filled by the page script from the scan results; it has no name, so only the MAC field is submitted.
  p += "<label class=\"picker\" hidden>Discovered lights (or type the MAC below)<select "
       "class=\"pick\"></select></label>";
  p += input("Bluetooth MAC", "mac" + n, f.used ? text::format_mac(f.addr) : "", "text",
             f.used ? "readonly" : "placeholder=\"EC:C5:7F:00:00:00\" maxlength=\"17\"");  // saved: remove and re-add
  // Not user settings: the address type follows the selected scan result and is public for a typed address.
  p += "<input type=\"hidden\" name=\"type" + n + "\" value=\"" + (f.addr_random ? "1" : "0") + "\">";
  p += "<button type=\"button\" class=\"remove\">Remove</button></fieldset>";
  return p;
}

static const char *const STYLE =
    "body{font:16px system-ui;max-width:32rem;margin:auto;padding:1rem}label{display:block;margin:.5rem 0}"
    "input,select,textarea,button{display:block;width:100%;box-sizing:border-box;font:inherit;padding:.5rem}"
    "input[type=checkbox]{display:inline;width:auto}fieldset{margin:1rem 0;min-width:0}button{margin:.5rem 0}"
    "svg{display:block;width:100%;max-width:16rem;margin:1rem auto}[hidden]{display:none}"
    "input[readonly]{background:#eee;color:#555}"
    ".secret{display:flex;gap:.5rem;margin-bottom:.5rem}.secret input{flex:1;min-width:0}"
    ".secret button{width:3rem;flex:none;margin:0;display:flex;align-items:center;justify-content:center}"
    "svg.eye{width:1.4rem;height:1.4rem;margin:0;fill:none;stroke:currentColor;stroke-width:2}"
    "svg.eye .slash{display:none}.shown svg.eye .slash{display:inline}"
    ".code{font-size:1.5rem;text-align:center;letter-spacing:.1em}";

static const char *const SCRIPT = R"JS(
const $ = s => document.querySelector(s), list = $('#fixtures'), max = +list.dataset.max;
function wifiFields() {
  const v = +$('[name=security]').value;
  $('#pw').hidden = v == 0;
  $('#ent').hidden = v < 2;
}
for (const b of document.querySelectorAll('.reveal')) b.onclick = () => {
  const field = $('[name=' + b.dataset.for + ']'), show = field.type == 'password';
  field.type = show ? 'text' : 'password';
  b.classList.toggle('shown', show);
  b.setAttribute('aria-label', show ? 'Hide' : 'Show');
};
$('[name=security]').onchange = wifiFields;
wifiFields();
let devices = [], scanned = false;
const macOf = row => row.querySelector('input[name^=mac]');
const usedBy = (mac, row) => [...list.querySelectorAll('fieldset')]
  .some(other => other != row && macOf(other).value.trim().toUpperCase() == mac);
function refreshPickers() {
  for (const row of list.querySelectorAll('fieldset')) {
    const pick = row.querySelector('.pick'), current = macOf(row).value.trim().toUpperCase();
    row.querySelector('.picker').hidden = !scanned || macOf(row).readOnly;
    const options = devices.map(d => {
      const taken = usedBy(d.mac, row);
      const o = new Option(d.mac + ' ' + d.name + ' (' + d.rssi + ' dBm)' + (taken ? ' - already added' : ''), d.mac);
      o.disabled = taken;
      return o;
    });
    pick.replaceChildren(new Option(devices.length ? 'Not listed: type the MAC below' : 'None found: type the MAC below', ''),
                         ...options);
    pick.value = devices.some(d => d.mac == current) ? current : '';
  }
}
function addRow() {
  let n = 0;
  while (n < max && list.querySelector('[name=mac' + n + ']')) n++;
  if (n == max) { alert('At most ' + max + ' fixtures'); return; }
  const box = document.createElement('div');
  box.innerHTML = $('#row').innerHTML.replaceAll('__N__', n);
  list.append(box.firstElementChild);
  refreshPickers();
}
$('#add').onclick = addRow;
list.onclick = e => {
  if (!e.target.classList.contains('remove')) return;
  e.target.closest('fieldset').remove();
  refreshPickers();
};
list.onchange = e => {
  const row = e.target.closest('fieldset');
  if (e.target.name && e.target.name.startsWith('mac')) {
    const d = devices.find(d => d.mac == e.target.value.trim().toUpperCase());
    row.querySelector('input[name^=type]').value = d ? d.type : 0;
  }
  if (e.target.classList.contains('pick')) {
    const d = devices.find(d => d.mac == e.target.value);
    if (!d) { macOf(row).value = ''; macOf(row).focus(); }
    else {
      macOf(row).value = d.mac;
      const name = row.querySelector('input[name^=name]');
      if (!name.value) name.value = d.name.slice(0, 24);
      row.querySelector('input[name^=type]').value = d.type;
    }
  }
  refreshPickers();
};
const scan = $('#scan');
if (scan) scan.onclick = async () => {
  const status = $('#scanstatus');
  scan.disabled = true;
  try {
    let start = '1', data;
    do {
      const r = await fetch('/scan', {method: 'POST', body: new URLSearchParams({start})});
      if (!r.ok) throw new Error(await r.text());
      data = await r.json();
      start = '0';
      status.textContent = data.scanning ? 'Scanning...' : data.devices.length + ' Odelic device(s) found.';
      if (data.scanning) await new Promise(done => setTimeout(done, 1000));
    } while (data.scanning);
    // Update the dropdowns once, so an open one does not change under the finger.
    devices = data.devices;
    scanned = true;
    // Saved fixtures cannot take another address, so make sure there is a row to pick into.
    if (list.querySelectorAll('fieldset').length < max && !list.querySelector('input[name^=mac]:not([readonly])')) addRow();
    refreshPickers();
  } catch (e) { status.textContent = 'Scan failed: ' + e.message; }
  scan.disabled = false;
};
// Normal mode cannot scan: restart into setup mode, wait for that page, and start scanning there.
const rescan = $('#rescan');
if (rescan) rescan.onclick = async () => {
  const status = $('#rescanstatus'), pause = ms => new Promise(done => setTimeout(done, ms));
  rescan.disabled = true;
  try {
    const r = await fetch('/setup-mode', {method: 'POST', body: new URLSearchParams({restart: '1'})});
    if (!r.ok) throw new Error(await r.text());
    status.textContent = 'Restarting in setup mode, this takes up to a minute...';
    for (let i = 0; i < 30; i++) {
      await pause(3000);
      try {
        const page = await (await fetch('/', {cache: 'no-store', signal: AbortSignal.timeout(3000)})).text();
        if (new DOMParser().parseFromString(page, 'text/html').querySelector('#scan')) {
          location.href = '/?scan=1';
          return;
        }
      } catch (e) {}  // still restarting
    }
    status.textContent = 'No answer. Reload this page, or join the odelic-setup hotspot if your Wi-Fi was not reached.';
  } catch (e) { status.textContent = 'Could not restart: ' + e.message; }
  rescan.disabled = false;
};
if (scan && location.search == '?scan=1') {
  history.replaceState(null, '', '/');
  scan.click();
}
)JS";

inline std::string code_text(const std::string &manual, const std::string &qr) {
  // Grouped 4-3-4, the way hub apps and printed labels show it.
  const std::string grouped =
      manual.size() == 11 ? manual.substr(0, 4) + "-" + manual.substr(4, 3) + "-" + manual.substr(7) : manual;
  return "<p class=\"code\">" + text::html_escape(grouped) + "</p><p>" + text::html_escape(qr) + "</p>";
}

struct PageState {
  bool matter_running;  // false in setup mode, where Bluetooth scanning is available instead
  bool has_ca;
  std::string message;
  std::string pairing;  // pairing code, QR and status
};

inline std::string page(const AppConfig &c, const PageState &state) {
  std::string p = "<!doctype html><html><head><meta charset=\"utf-8\">"
                  "<meta name=\"viewport\" content=\"width=device-width\"><title>Odelic Matter bridge</title><style>";
  p += STYLE;
  p += "</style></head><body><h1>Odelic Matter bridge</h1>";
  if (!state.message.empty())
    p += "<p><strong>" + text::html_escape(state.message) + "</strong></p>";

  p += "<h2>Matter pairing</h2>" + state.pairing;
  if (state.matter_running)
    p += "<form method=\"post\" action=\"/pair\"><button name=\"action\" value=\"open\">Allow pairing for 15 minutes"
         "</button><p>Needed to add another hub, or if the first pairing timed out. Lights pause while it is open."
         "</p></form>";

  p += "<form id=\"settings\" method=\"post\" action=\"/save\" autocomplete=\"off\"><h2>Wi-Fi</h2>";
  p += input("Network name (blank = off)", "ssid", c.wifi_ssid, "text", "maxlength=\"32\"");
  const int security = c.wifi_ssid[0] ? static_cast<int>(c.wifi_security) : 1;
  p += "<label>Security<select name=\"security\">" + option(0, security, "Open") +
       option(1, security, "WPA2/WPA3 Personal") + option(2, security, "Enterprise (PEAP)") +
       option(3, security, "Enterprise (TTLS/MSCHAPv2)") + "</select></label>";
  p +=
      "<div id=\"ent\">" + input("Username", "user", c.wifi_user, "text", "maxlength=\"64\"") +
      input("Anonymous identity (optional)", "identity", c.wifi_identity, "text", "maxlength=\"64\"") +
      "<label>CA certificate, PEM (recommended; blank keeps saved)<textarea name=\"ca\" rows=\"4\"></textarea></label>";
  if (state.has_ca)
    p += "<label><input type=\"checkbox\" name=\"ca_remove\" value=\"1\"> Remove the saved certificate</label>";
  p += "</div><div id=\"pw\">" + secret("Password", "pass", c.wifi_pass, "maxlength=\"64\"") + "</div>";

  p += "<h2>Odelic lights</h2>";
  // Saved secrets are sent to the page on purpose, so they can be checked; the page has no password.
  p += secret("Lighting ID (8 digits)", "lighting_id", c.lighting_id, "inputmode=\"numeric\" maxlength=\"8\"");
  p += input("Warmest colour (K), all fixtures", "warm", std::to_string(c.kelvin_warm), "number");
  p += input("Coolest colour (K), all fixtures", "cool", std::to_string(c.kelvin_cool), "number");
  p += "<div id=\"fixtures\" data-max=\"" + std::to_string(MAX_FIXTURES) + "\">";
  for (size_t i = 0; i < MAX_FIXTURES; i++)
    if (c.fixtures[i].used)
      p += fixture_row(std::to_string(i), c.fixtures[i]);
  p += "</div><button type=\"button\" id=\"add\">Add fixture</button>";
  if (state.matter_running)
    p += "<fieldset><legend>Find new lights</legend><p>Scanning restarts the bridge in setup mode. Save other changes "
         "first.</p><button type=\"button\" id=\"rescan\">Scan for Odelic lights</button><p id=\"rescanstatus\"></p>"
         "</fieldset>";
  else
    p += "<button type=\"button\" id=\"scan\">Scan for Odelic lights</button><p id=\"scanstatus\"></p>";
  p += "<h2>Save</h2><button>Save and restart</button></form>";
  p += "<template id=\"row\">" + fixture_row("__N__", FixtureConfig{}) + "</template><script>";
  p += SCRIPT;
  p += "</script></body></html>";
  return p;
}
}  // namespace form

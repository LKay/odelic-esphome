# Odelic Matter-over-Thread bridge (ESP32-C5)

Separate ESP-IDF project; it does not use or change the ESPHome components in this repository.

Exposes up to 10 Odelic Bluetooth fixtures as Matter colour temperature lights (a Matter bridge).

**Status: first draft. Only the pure logic has host tests. The firmware has not been compiled or run on hardware.**

## Build (macOS/Linux)
Needs ESP-IDF v6.0.2 (recommended by esp-matter) and esp-matter at the commit this was written against.

    git clone -b v6.0.2 --recursive https://github.com/espressif/esp-idf.git
    ./esp-idf/install.sh esp32c5 && . ./esp-idf/export.sh
    git clone https://github.com/espressif/esp-matter.git && cd esp-matter
    git checkout da68a3c654132ddd7f394594d9e71bc18abe5094
    git submodule update --init --depth 1
    ./connectedhomeip/connectedhomeip/scripts/checkout_submodules.py --platform esp32 darwin --shallow   # use linux on Linux
    ./install.sh && . ./export.sh && cd ..
    git clone -b feature/matter-thread-bridge https://github.com/LKay/odelic-esphome.git
    cd odelic-esphome/matter-bridge
    idf.py set-target esp32c5
    idf.py build flash monitor

Assumes 4 MB flash or more. The BOOT button defaults to GPIO28; change it in menuconfig > Odelic bridge.
On boards that log over native USB, set the console to USB Serial/JTAG in menuconfig.

## Modes
| Mode | When | Radios |
|---|---|---|
| Setup hotspot | after first flash, or requested with the button | Wi-Fi access point only |
| Setup on your network | network saved, lighting ID or fixtures still missing | Wi-Fi station only |
| Normal | configuration complete | Matter over Thread + BLE + Wi-Fi station with the web page |

## First setup
1. After flashing, join the hotspot `odelic-setup-XXXX`. Its Wi-Fi password is `odeliclight`
   (change it in menuconfig > Odelic bridge).
2. Open http://192.168.1.100/ (hotspot gateway 192.168.1.1, clients get .101-.110) and enter your Wi-Fi. Fixtures
   and the 8-digit lighting ID (from the ConnectedLighting app) can be added now or later. The device restarts after saving.
3. It joins your network and prints the page address (hostname `odelic-XXXX`).
4. If the network cannot be joined while setup is incomplete, the hotspot returns after 20 seconds. In normal
   mode it keeps retrying instead; use the button to get the hotspot.

Saving always restarts the device. Leaving Wi-Fi blank disables the web page in normal mode.

## Web page
- **Matter pairing**: this device's pairing code and QR, always shown; in normal mode also a button that opens a
  pairing window for another hub.
- **Wi-Fi**: open, WPA2/WPA3 personal, or enterprise PEAP / TTLS-MSCHAPv2. The saved CA certificate is shown for
  PEAP and TTLS; empty the box to remove it. Without a CA certificate the enterprise
  server is not verified, so a fake access point could capture the credentials.
- **Odelic lights**: lighting ID, one colour temperature range for all fixtures, and up to 10 fixtures (name and
  MAC).
- **Add or remove fixtures** in either mode, then save; the device restarts and updates the Matter endpoints.
  A saved MAC address is read-only: remove the fixture and add it again to change it.
- **Scan** (runs in setup mode; the button in normal mode restarts into it first): fills a dropdown on each fixture with devices whose address starts with `EC:C5:7F`.
  A MAC can always be typed by hand. A light that is connected to
  something else (this bridge, ESPHome, the phone app) may not advertise.
- Matter has no list of networks to join: the hub adds the device using the pairing code and gives it the Thread
  network credentials.

The page is plain HTTP. Anything entered, including Wi-Fi passwords, is readable by others on an untrusted network.

## Preview the page without a board
Needs Python 3 and a C++17 compiler. From `matter-bridge/`:

```
python3 preview/serve.py                # setup mode, http://localhost:8080
python3 preview/serve.py --mode normal  # with the pairing window button
```
It runs the firmware's page and form checks. The scan results are made up, nothing is written to disk, and the
pairing code is a sample and no QR is drawn. After editing `main/form.h`, restart the script.

**The page asks for no password.** Anyone on your network (or on the hotspot) who can reach it can change settings,
see the pairing code and allow pairing, and so add their own hub. The saved Wi-Fi password, CA certificate and lighting ID are sent
to the page: they are masked on screen with an eye button to reveal them, but anyone who can open it can read them. Posts from other
websites are rejected; open the page by IP address or `odelic-XXXX`.

**Allow pairing for 15 minutes** opens Matter's commissioning window. A device accepts a new hub only while it is
open: automatically on first boot, afterwards only on request. Use it to add another hub or when the first attempt
timed out. Fixture control pauses while it is open.

## BOOT button (press after the device has started)
| Hold | Result |
|---|---|
| 3-8 s, release | open the setup hotspot, keeping all settings |
| 10-15 s, release | forget Wi-Fi, open the setup hotspot |
| 20 s | erase everything, including Matter pairing and Thread credentials |

Other durations do nothing. The serial console says when to release. Holding BOOT while pressing RESET enters the
ROM downloader, so start holding after the reset. With a complete configuration, an unused setup session returns to
normal mode after 10 minutes. After erasing everything, remove the old device from your hub.

The page is plain HTTP and NVS is not encrypted.

## Pairing
Add OpenThread Border Router and your hub on the same network. The bridge creates its own random pairing code on
first boot; the web page shows it with the QR code, in both modes. It is kept across restarts, reflashing without
erase and removal from the last hub. `idf.py erase-flash` or holding BOOT for 20 s creates a new one.
Device certificates and vendor/product ID are still Matter test values, so hubs treat it as uncertified: some warn,
and some need the test IDs registered in their developer console first.
To add a second hub, use "share device" from the first one.
Bluetooth connections to fixtures start only after commissioning finishes.
Close the ConnectedLighting app and stop the ESPHome bridge: a fixture may accept only one connection.

## Check these first on hardware
- It builds: Thread MTD together with the Wi-Fi stack, and binary size.
- RAM with Matter, Thread, BLE and Wi-Fi together is the biggest risk. Watch the "free heap" log, also during
  commissioning. If it runs out, disable "Keep Wi-Fi and the web page running" in menuconfig.
- Thread reliability with Wi-Fi connected. Espressif rates Wi-Fi station plus Thread end device as stable on the C5
  (router is unstable), which is why this build is an end device. The radio is still shared.
- After a reboot of a paired device, the log must not keep saying "waiting for the BLE host started by Matter".
  If it does, Matter did not start NimBLE and the firmware must initialise it.
- Free heap with fixtures connected. Ten is the configured ceiling, not a tested number: add them one at a time.
- Enterprise Wi-Fi, the scan and the pairing page.
- Pairing with the generated code: scan the QR from the page, then check it against the one on the serial console.
- Reconnection while Thread is active (connection setup relies on BLE scanning, the weak coexistence case).
- If a typed (not scanned) fixture never connects, scan for it: a typed address is assumed to be public.

## Tests
    g++ -std=gnu++17 test/host_test.cpp -o /tmp/t && /tmp/t

## Licence
Protocol, login and state machine are ported from LKay/odelic-esphome (fork of derrickhayashi/odelic-esphome),
MIT, see LICENSE.odelic-esphome.

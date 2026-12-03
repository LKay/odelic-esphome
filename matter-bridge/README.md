# Odelic Matter-over-Thread bridge (ESP32-C5)

Exposes up to 4 Odelic Bluetooth fixtures as Matter colour temperature lights (a Matter bridge).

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
    cd odelic-matter
    idf.py set-target esp32c5
    idf.py build flash monitor

Assumes 4 MB flash or more. The BOOT button defaults to GPIO28; change it in menuconfig > Odelic bridge.
On boards that log over native USB, set the console to USB Serial/JTAG in menuconfig.

## Setup
1. On first boot (or with incomplete config) the device enters setup mode and prints a setup code.
2. Join `odelic-setup-XXXX` with that code as password, open http://192.168.4.1/.
3. Enter the code, 8-digit lighting ID (from the ConnectedLighting app), fixture MACs, and optionally your Wi-Fi.
4. The device restarts into Matter mode. With Wi-Fi saved, later setup sessions join your network (IP is printed);
   if that fails, the access point comes back.

BOOT button while running: hold 3-10 s then release for setup mode; hold 15 s for Matter factory reset
(fixture config is kept). Setup mode returns to Matter after 10 idle minutes.
Setup is plain HTTP and NVS is not encrypted, so run it on a trusted network.

## Pairing
Add OpenThread Border Router and your hub on the same network. Uses Matter test credentials
(manual code 34970112332, QR printed on the console). Hubs treat it as uncertified: some warn,
and some need the test vendor/product ID registered in their developer console first.
To add a second hub, use "share device" from the first one.
Bluetooth connections to fixtures start only after commissioning finishes.
Close the ConnectedLighting app and stop the ESPHome bridge: a fixture may accept only one connection.

## Check these first on hardware
- It builds: Thread MTD with the setup Wi-Fi stack, and binary size.
- After a reboot of a paired device, the log must not keep saying "waiting for the BLE host started by Matter".
  If it does, Matter did not start NimBLE and the firmware must initialise it.
- Free heap with all fixtures connected. Start with one.
- Reconnection while Thread is active (connection setup relies on BLE scanning, the weak coexistence case).
- If a fixture never connects, try the "Random" address type.

## Tests
    g++ -std=gnu++17 test/host_test.cpp -o /tmp/t && /tmp/t

## Licence
Protocol, login and state machine are ported from LKay/odelic-esphome (fork of derrickhayashi/odelic-esphome),
MIT, see LICENSE.odelic-esphome.

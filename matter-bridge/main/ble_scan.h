// Discovery of nearby Odelic fixtures. Setup mode only: in normal operation Matter owns Bluetooth, and
// scanning next to Thread is unreliable.
#pragma once
#include <string>

bool ble_scan_start();        // starts Bluetooth on first use; false if it could not scan
std::string ble_scan_json();  // {"scanning":bool,"devices":[{"mac","name","rssi","type"}]}

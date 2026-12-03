#pragma once
#include <string>

// Starts the Matter bridge (Thread) and the Odelic BLE client.
void matter_bridge_run();
void matter_bridge_factory_reset();

// For the web page; safe from other tasks.
struct MatterStatus {
  bool running;  // false in setup mode
  unsigned fabrics;
  bool window_open;
  std::string qr_payload, manual_code;  // empty if they could not be generated
};
MatterStatus matter_bridge_status();
bool matter_bridge_open_pairing_window();

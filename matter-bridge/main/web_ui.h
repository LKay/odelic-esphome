#pragma once
#include <cstdint>

// Requires the TCP/IP stack; saving the form restarts the device. require_code asks for the setup code on every
// change; it is off in setup mode to keep first setup quick.
void web_ui_start(bool require_code);
int64_t web_ui_idle_us();  // time since the last request

#pragma once
#include <cstdint>

void web_ui_start();       // requires the TCP/IP stack; saving the form restarts the device
int64_t web_ui_idle_us();  // time since the last request

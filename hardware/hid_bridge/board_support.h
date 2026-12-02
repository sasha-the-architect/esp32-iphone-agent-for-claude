#pragma once
#include <stdint.h>

void board_begin();
uint8_t board_battery_percent();
const char *board_status_fields();
bool board_supports_usb_release();
extern const char firmware_target[16];
// The fleet link is on (fleet_link.cpp): the board tells the app it takes `ui` and `picks` (docs/fleet-server.md).
bool board_fleet_identity();

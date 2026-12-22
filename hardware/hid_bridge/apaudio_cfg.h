#pragma once
// AirPlay audio on or off, kept in NVS ("airplay"/"audio") and set with `apaudio` (USB console, the app, or the fleet
// server's console). Off, the board says it takes no sound (src/airplay/ap_internal.h, ap_features), so the phone
// should keep its sound to itself. Read once at boot: what the board advertises must not change under a session.
// Never set: on, or off in an image built with flash.sh --no-audio.
#include <Arduino.h>

bool apaudio_on();                          // this boot's setting; setup() asks first
String apaudio_command(const String &arg);  // `apaudio` shows it, `apaudio on|off` saves it for the next boot

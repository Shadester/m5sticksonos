#pragma once

// Copy this file to config.h and fill in real values.
// config.h is gitignored.

#define WIFI_SSID     "YourSSID"
#define WIFI_PASSWORD "YourPassword"

// IP address of the Sonos speaker (reserve a DHCP lease so this stays stable).
// The device must be the group coordinator — see README for details.
#define SONOS_IP      "192.168.1.x"
#define SONOS_PORT    1400

// Optional: static IP skips DHCP for a faster (cheaper) cold boot.
// Pick an address outside the DHCP pool, or reserve it. Define all four.
// #define WIFI_STATIC_IP "192.168.1.50"
// #define WIFI_GATEWAY   "192.168.1.1"
// #define WIFI_SUBNET    "255.255.255.0"
// #define WIFI_DNS       "192.168.1.1"

// Secrets: WiFi credentials and web password.
// Copy this file to secrets.h and fill in your values. NEVER commit secrets.h (it is in .gitignore).
#pragma once

#define WIFI_SSID "YOUR_SSID"
#define WIFI_PASS "YOUR_PASSWORD"

// Device name: used for mDNS (http://knx-ot-bridge.local) and as hostname in syslog and DHCP.
#define DEVICE_HOSTNAME "knx-ot-bridge"

// Password for the web page (user name: admin). Empty ("") = no login.
#define WEB_PASS ""

// The Prowl API key is set on the web page (Alerts).

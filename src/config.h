// Settings that are edited via the web page and stored in flash (NVS).
// Only the WiFi credentials and web password live in secrets.h.
#pragma once
#include <Arduino.h>
#include <Preferences.h>

#define FW_VERSION "0.2.1"

// Group address as a number. 0 = not used.
constexpr uint16_t GA(uint8_t m, uint8_t mid, uint8_t sub) {
  return (uint16_t(m) << 11) | (uint16_t(mid) << 8) | sub;
}

struct Config {
  // KNX
  String   gwIp;
  uint16_t gwPort, localPort;
  uint16_t gaCtrl, gaRoomTemp, gaRoomSet;                  // inbound (B.IQ -> ESP)
  uint16_t gaFlowSet, gaFlowAct, gaReturn, gaCh, gaFault;            // outbound (ESP -> KNX)
  // Control
  float    flowMin, flowMax, demandOn, demandOff;
  uint16_t ctrlTimeoutMin, roomTimeoutMin, roomResendS;
  // OpenTherm
  uint8_t  otIn, otOut;
  // Logging
  String   sysHost;
  uint16_t sysPort;
  String   ntp, tz;
  bool     logAllKnx, logOtAlways;
};

Config cfg;

void cfgDefaults(Config& c) {
  c.gwIp = "192.168.1.50";   c.gwPort = 3671; c.localPort = 3672;
  c.gaCtrl = GA(10, 0, 3);  c.gaRoomTemp = GA(10, 0, 0); c.gaRoomSet = GA(10, 0, 1);
  c.gaFlowSet = 0; c.gaFlowAct = 0; c.gaReturn = 0; c.gaCh = 0; c.gaFault = 0;   // outbound: disabled by default, fill in yourself
  c.flowMin = 25.0f; c.flowMax = 45.0f; c.demandOn = 5.0f; c.demandOff = 0.0f;
  c.ctrlTimeoutMin = 20; c.roomTimeoutMin = 30; c.roomResendS = 10;
  c.otIn = 10; c.otOut = 3;
  c.sysHost = ""; c.sysPort = 514;
  c.ntp = "pool.ntp.org"; c.tz = "CET-1CEST,M3.5.0,M10.5.0/3";
  c.logAllKnx = false; c.logOtAlways = false;
}

// ---- Field table: the same table builds the form, validates and stores ----
enum FType : uint8_t { F_STR, F_U16, F_U8, F_FLOAT, F_BOOL, F_GA };
struct Field {
  const char* key;    // NVS key (max 15 chars) and form field name
  const char* group;
  const char* label;
  const char* hint;
  FType       t;
  void*       p;
  float       lo, hi;
};
const int NFIELDS = 32;   // room in the array; the real count is returned by cfgFields()

int cfgFields(Config& c, Field* f) {
  int i = 0;
  const char* G1 = "KNX connection";
  const char* G2 = "Group addresses: inbound (B.IQ -> ESP)";
  const char* G3 = "Group addresses: outbound (ESP -> KNX, empty = off)";
  const char* G4 = "Control";
  const char* G5 = "OpenTherm (pins, restart required)";
  const char* G6 = "Logging";
  f[i++] = {"gwIp",    G1, "KNX IP interface (IP address)", "address of the KNX IP interface", F_STR, &c.gwIp, 0, 15};
  f[i++] = {"gwPort",  G1, "Interface port", "default 3671", F_U16, &c.gwPort, 1, 65535};
  f[i++] = {"locPort", G1, "Local UDP port", "default 3672", F_U16, &c.localPort, 1, 65535};
  f[i++] = {"gaCtrl",  G2, "Control value heating", "DPT 5.001, B.IQ object 42, e.g. 10/0/3", F_GA, &c.gaCtrl, 0, 0};
  f[i++] = {"gaRoomT", G2, "Actual room temperature", "DPT 9.001, B.IQ object 23", F_GA, &c.gaRoomTemp, 0, 0};
  f[i++] = {"gaRoomS", G2, "Desired room temperature", "DPT 9.001, B.IQ object 50", F_GA, &c.gaRoomSet, 0, 0};
  f[i++] = {"gaFlowS", G3, "Requested flow temperature", "DPT 9.001", F_GA, &c.gaFlowSet, 0, 0};
  f[i++] = {"gaFlowA", G3, "Measured flow temperature", "DPT 9.001", F_GA, &c.gaFlowAct, 0, 0};
  f[i++] = {"gaRet",   G3, "Measured return temperature", "DPT 9.001", F_GA, &c.gaReturn, 0, 0};
  f[i++] = {"gaCh",    G3, "Heating active", "DPT 1.001", F_GA, &c.gaCh, 0, 0};
  f[i++] = {"gaFault", G3, "Fault", "DPT 1.001", F_GA, &c.gaFault, 0, 0};
  f[i++] = {"flowMin", G4, "Flow temperature at 0 % control value (C)", "", F_FLOAT, &c.flowMin, 10, 80};
  f[i++] = {"flowMax", G4, "Flow temperature at 100 % control value (C)", "must be higher than the minimum", F_FLOAT, &c.flowMax, 10, 80};
  f[i++] = {"dOn",     G4, "Heat demand ON from (%)", "", F_FLOAT, &c.demandOn, 0, 100};
  f[i++] = {"dOff",    G4, "Heat demand OFF at or below (%)", "must be lower than 'ON from'", F_FLOAT, &c.demandOff, 0, 100};
  f[i++] = {"ctrlTo", G4, "Control value timeout (min)", "heating turns off afterwards (fail-safe)", F_U16, &c.ctrlTimeoutMin, 1, 1440};
  f[i++] = {"roomTo",  G4, "Room temperature timeout (min)", "older values are not forwarded", F_U16, &c.roomTimeoutMin, 1, 1440};
  f[i++] = {"roomRs",  G4, "Resend room values to OT (s)", "", F_U16, &c.roomResendS, 1, 600};
  f[i++] = {"otIn",    G5, "OT in pin (GPIO)", "ESP receives here (LEOTRO board: 10)", F_U8, &c.otIn, 0, 48};
  f[i++] = {"otOut",   G5, "OT out pin (GPIO)", "ESP transmits here (LEOTRO board: 3)", F_U8, &c.otOut, 0, 48};
  f[i++] = {"sysHost", G6, "Syslog server (IP/hostname)", "empty = off", F_STR, &c.sysHost, 0, 40};
  f[i++] = {"sysPort", G6, "Syslog port", "", F_U16, &c.sysPort, 1, 65535};
  f[i++] = {"ntp",     G6, "NTP server", "", F_STR, &c.ntp, 0, 40};
  f[i++] = {"tz",      G6, "Time zone (POSIX)", "e.g. CET-1CEST,M3.5.0,M10.5.0/3", F_STR, &c.tz, 0, 47};
  f[i++] = {"logAll",  G6, "Log all KNX telegrams", "useful while commissioning", F_BOOL, &c.logAllKnx, 0, 0};
  f[i++] = {"logOt",   G6, "Log every OT response", "otherwise only on change", F_BOOL, &c.logOtAlways, 0, 0};
  return i;
}

void cfgLoad() {
  Config d; cfgDefaults(d);
  Field f[NFIELDS], df[NFIELDS];
  int n = cfgFields(cfg, f); cfgFields(d, df);
  Preferences p;
  p.begin("knxot", false);   // read/write mode: avoids a NOT_FOUND message on first start
  for (int i = 0; i < n; i++) {
    switch (f[i].t) {
      case F_STR:   *(String*)f[i].p   = p.getString(f[i].key, *(String*)df[i].p); break;
      case F_U16:
      case F_GA:    *(uint16_t*)f[i].p = p.getUShort(f[i].key, *(uint16_t*)df[i].p); break;
      case F_U8:    *(uint8_t*)f[i].p  = p.getUChar(f[i].key, *(uint8_t*)df[i].p); break;
      case F_FLOAT: *(float*)f[i].p    = p.getFloat(f[i].key, *(float*)df[i].p); break;
      case F_BOOL:  *(bool*)f[i].p     = p.getBool(f[i].key, *(bool*)df[i].p); break;
    }
  }
  p.end();
}

void cfgSave(Config& c) {
  Field f[NFIELDS];
  int n = cfgFields(c, f);
  Preferences p;
  p.begin("knxot", false);
  for (int i = 0; i < n; i++) {
    switch (f[i].t) {
      case F_STR:   p.putString(f[i].key, *(String*)f[i].p); break;
      case F_U16:
      case F_GA:    p.putUShort(f[i].key, *(uint16_t*)f[i].p); break;
      case F_U8:    p.putUChar(f[i].key, *(uint8_t*)f[i].p); break;
      case F_FLOAT: p.putFloat(f[i].key, *(float*)f[i].p); break;
      case F_BOOL:  p.putBool(f[i].key, *(bool*)f[i].p); break;
    }
  }
  p.end();
}

void cfgErase() {
  Preferences p;
  p.begin("knxot", false);
  p.clear();
  p.end();
}

String gaToStr(uint16_t ga) {
  if (ga == 0) return "";
  char b[16];
  snprintf(b, sizeof b, "%u/%u/%u", ga >> 11, (ga >> 8) & 7, ga & 0xFF);
  return b;
}

// "main/middle/sub" or empty. Returns false on invalid input.
bool gaParse(const String& s, uint16_t& out) {
  String t = s; t.trim();
  if (t.length() == 0) { out = 0; return true; }
  int a = t.indexOf('/'), b = t.indexOf('/', a + 1);
  if (a < 1 || b < a + 2 || t.indexOf('/', b + 1) >= 0) return false;
  String sm = t.substring(0, a), sd = t.substring(a + 1, b), ss = t.substring(b + 1);
  const String* parts[3] = {&sm, &sd, &ss};
  for (const String* x : parts) {
    if (x->length() == 0 || x->length() > 3) return false;
    for (unsigned k = 0; k < x->length(); k++) if (!isdigit((*x)[k])) return false;
  }
  int m = sm.toInt(), mid = sd.toInt(), sub = ss.toInt();
  if (m > 31 || mid > 7 || sub > 255) return false;
  out = GA(m, mid, sub);
  return out != 0;
}

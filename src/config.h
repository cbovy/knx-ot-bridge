// Settings that are edited via the web page and stored in flash (NVS).
// Only the WiFi credentials and web password live in secrets.h.
#pragma once
#include <Arduino.h>
#include <Preferences.h>

#define FW_VERSION "0.4.4"

// Group address as a number. 0 = not used.
constexpr uint16_t GA(uint8_t m, uint8_t mid, uint8_t sub) {
  return (uint16_t(m) << 11) | (uint16_t(mid) << 8) | sub;
}

struct Config {
  // KNX
  String   gwIp;
  uint16_t gwPort, localPort;
  uint16_t knxPa;                                           // requested physical address of the tunnel (0 = interface chooses)
  uint16_t gaCtrl, gaRoomTemp, gaRoomSet;                  // inbound (B.IQ -> ESP)
  uint16_t gaOutdoor;                                       // inbound, optional: outdoor temperature (else OT ID 27)
  uint16_t gaFlowSet, gaFlowAct, gaReturn, gaCh, gaFault;            // outbound (ESP -> KNX)
  // Control
  float    flowMin, flowMax, demandOn, demandOff;
  uint8_t  minOnMin, minOffMin;                             // minimum time the heat demand stays on / off (minutes, 0 = off)
  uint16_t ctrlTimeoutMin, roomTimeoutMin, roomResendS;
  // Shadow controller (experimental: computes what an internal controller WOULD do, only logs)
  bool     shOn;
  float    shOutA, shFlowA, shOutB, shFlowB;                // heating curve: flow temperature at two outdoor temperatures
  float    shKp, shKiH, shTrimMax, shTsetMin, shTsetMax;    // room trim (K flow per K room error), limits
  float    shOnBand, shOffBand;                              // demand thresholds on the predicted room temperature (K)
  uint16_t shHorizonMin, shMinOnMin, shMinOffMin;
  // OpenTherm
  uint8_t  otIn, otOut;
  // Logging
  String   sysHost;
  uint16_t sysPort;
  String   ntp, tz;
  bool     logAllKnx, logOtAlways, otScan;
  uint8_t  alertDelayMin;                                   // how long a problem must last before a Prowl alert
  uint16_t knxRestartMin;                                   // restart when the KNX tunnel has been down this long (0 = never)
  String   prowlKey;                                        // Prowl API key (set on the web page)
  bool     notifyBoot;                                      // Prowl message after every restart
  bool     httpRedirect;                                    // port 80 redirects to HTTPS (when HTTPS is running)
};

Config cfg;

void cfgDefaults(Config& c) {
  c.knxPa = 0;
  c.gwIp = "192.168.1.50";   c.gwPort = 3671; c.localPort = 3672;
  c.gaCtrl = GA(10, 0, 3);  c.gaRoomTemp = GA(10, 0, 0); c.gaRoomSet = GA(10, 0, 1);
  c.gaOutdoor = 0;
  c.gaFlowSet = 0; c.gaFlowAct = 0; c.gaReturn = 0; c.gaCh = 0; c.gaFault = 0;   // outbound: disabled by default, fill in yourself
  c.flowMin = 25.0f; c.flowMax = 45.0f; c.demandOn = 5.0f; c.demandOff = 0.0f;
  c.minOnMin = 30; c.minOffMin = 20;
  c.ctrlTimeoutMin = 20; c.roomTimeoutMin = 30; c.roomResendS = 10;
  c.shOn = true;
  c.shOutA = 10.0f; c.shFlowA = 28.0f; c.shOutB = -5.0f; c.shFlowB = 38.0f;
  c.shKp = 3.0f; c.shKiH = 1.5f; c.shTrimMax = 4.0f; c.shTsetMin = 25.0f; c.shTsetMax = 40.0f;
  c.shOnBand = 0.15f; c.shOffBand = 0.0f;
  c.shHorizonMin = 60; c.shMinOnMin = 30; c.shMinOffMin = 20;
  c.otIn = 10; c.otOut = 3;
  c.sysHost = ""; c.sysPort = 514;
  c.ntp = "pool.ntp.org"; c.tz = "CET-1CEST,M3.5.0,M10.5.0/3";
  c.logAllKnx = false; c.logOtAlways = false; c.otScan = true; c.httpRedirect = true;
  c.alertDelayMin = 5; c.knxRestartMin = 10; c.notifyBoot = true;
}

// ---- Field table: the same table builds the form, validates and stores ----
enum FType : uint8_t { F_SECRET, F_STR, F_U16, F_U8, F_FLOAT, F_BOOL, F_GA, F_PA };
struct Field {
  const char* key;    // NVS key (max 15 chars) and form field name
  const char* group;
  const char* label;
  const char* hint;
  FType       t;
  void*       p;
  float       lo, hi;
};
const int NFIELDS = 56;   // room in the array; the real count is returned by cfgFields()

int cfgFields(Config& c, Field* f) {
  int i = 0;
  const char* G1 = "KNX connection";
  const char* G2 = "Group addresses: inbound (B.IQ -> ESP)";
  const char* G3 = "Group addresses: outbound (ESP -> KNX, empty = off)";
  const char* G4 = "Control";
  const char* G5 = "OpenTherm (pins, restart required)";
  const char* G6 = "Logging";
  const char* G8 = "Web interface";
  const char* G9 = "Alerts (Prowl)";
  const char* G7 = "Shadow controller (experimental: only logs what it would do, does not control)";
  f[i++] = {"gwIp",    G1, "KNX IP interface (IP address)", "address of the KNX IP interface", F_STR, &c.gwIp, 0, 15};
  f[i++] = {"knxPa",  G1, "Physical address of this tunnel (optional)", "e.g. 1.1.250: one of the tunnel addresses set in ETS on the interface, so that ETS/Gira keep theirs. Empty = the interface picks a free one. Needs an interface with tunnelling v2", F_PA, &c.knxPa, 0, 0};
  f[i++] = {"gwPort",  G1, "Interface port", "default 3671", F_U16, &c.gwPort, 1, 65535};
  f[i++] = {"locPort", G1, "Local UDP port", "default 3672", F_U16, &c.localPort, 1, 65535};
  f[i++] = {"gaCtrl",  G2, "Control value heating", "DPT 5.001, B.IQ object 42, e.g. 10/0/3", F_GA, &c.gaCtrl, 0, 0};
  f[i++] = {"gaRoomT", G2, "Actual room temperature", "DPT 9.001, B.IQ object 23", F_GA, &c.gaRoomTemp, 0, 0};
  f[i++] = {"gaRoomS", G2, "Desired room temperature", "DPT 9.001, B.IQ object 50", F_GA, &c.gaRoomSet, 0, 0};
  f[i++] = {"gaOut",   G2, "Outdoor temperature (optional)", "DPT 9.001; empty = read OT ID 27 from the heat pump", F_GA, &c.gaOutdoor, 0, 0};
  f[i++] = {"gaFlowS", G3, "Requested flow temperature", "DPT 9.001", F_GA, &c.gaFlowSet, 0, 0};
  f[i++] = {"gaFlowA", G3, "Measured flow temperature", "DPT 9.001", F_GA, &c.gaFlowAct, 0, 0};
  f[i++] = {"gaRet",   G3, "Measured return temperature", "DPT 9.001", F_GA, &c.gaReturn, 0, 0};
  f[i++] = {"gaCh",    G3, "Heating active", "DPT 1.001", F_GA, &c.gaCh, 0, 0};
  f[i++] = {"gaFault", G3, "Fault", "DPT 1.001", F_GA, &c.gaFault, 0, 0};
  f[i++] = {"flowMin", G4, "Flow temperature at 0 % control value (C)", "", F_FLOAT, &c.flowMin, 10, 80};
  f[i++] = {"flowMax", G4, "Flow temperature at 100 % control value (C)", "must be higher than the minimum", F_FLOAT, &c.flowMax, 10, 80};
  f[i++] = {"dOn",     G4, "Heat demand ON from (%)", "", F_FLOAT, &c.demandOn, 0, 100};
  f[i++] = {"dMinOn",  G4, "Minimum time demand stays ON (min)", "prevents short runs when the control value flickers; 0 = off", F_U8, &c.minOnMin, 0, 120};
  f[i++] = {"dMinOff", G4, "Minimum time demand stays OFF (min)", "delays a new start at most this long; 0 = off", F_U8, &c.minOffMin, 0, 120};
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
  f[i++] = {"otScan",  G6, "OT scan after boot", "reads standard OpenTherm IDs once and logs which ones the heat pump supports", F_BOOL, &c.otScan, 0, 0};
  f[i++] = {"shOn",    G7, "Shadow controller on", "logs 'SHADOW:' lines, never sends anything to the heat pump", F_BOOL, &c.shOn, 0, 0};
  f[i++] = {"shOutA",  G7, "Heating curve: outdoor temperature A (C)", "mild point", F_FLOAT, &c.shOutA, -30, 30};
  f[i++] = {"shFlowA", G7, "Heating curve: flow temperature at A (C)", "", F_FLOAT, &c.shFlowA, 15, 60};
  f[i++] = {"shOutB",  G7, "Heating curve: outdoor temperature B (C)", "cold point, must be lower than A", F_FLOAT, &c.shOutB, -30, 30};
  f[i++] = {"shFlowB", G7, "Heating curve: flow temperature at B (C)", "must be higher than at A", F_FLOAT, &c.shFlowB, 15, 60};
  f[i++] = {"shKp",    G7, "Room trim: proportional (K flow per K room error)", "", F_FLOAT, &c.shKp, 0, 20};
  f[i++] = {"shKiH",   G7, "Room trim: integral (K flow per K error per hour)", "only accumulates while demand is on", F_FLOAT, &c.shKiH, 0, 20};
  f[i++] = {"shTrim",  G7, "Room trim: maximum (K)", "", F_FLOAT, &c.shTrimMax, 0, 10};
  f[i++] = {"shTMin",  G7, "Flow temperature minimum (C)", "", F_FLOAT, &c.shTsetMin, 10, 60};
  f[i++] = {"shTMax",  G7, "Flow temperature maximum (C)", "", F_FLOAT, &c.shTsetMax, 10, 70};
  f[i++] = {"shHor",   G7, "Prediction horizon (min)", "room trend x horizon = predicted room temperature", F_U16, &c.shHorizonMin, 10, 240};
  f[i++] = {"shOnB",   G7, "Demand ON when predicted room is below setpoint by (K)", "", F_FLOAT, &c.shOnBand, 0, 2};
  f[i++] = {"shOffB",  G7, "Demand OFF when predicted room is above setpoint minus (K)", "0 = switch off when the setpoint is predicted to be reached", F_FLOAT, &c.shOffBand, -1, 2};
  f[i++] = {"shMinOn", G7, "Minimum on time (min)", "", F_U16, &c.shMinOnMin, 0, 240};
  f[i++] = {"shMinOf", G7, "Minimum off time (min)", "", F_U16, &c.shMinOffMin, 0, 240};
  f[i++] = {"prowlKey", G9, "Prowl API key", "leave empty to keep the stored key, enter - to remove it", F_SECRET, &c.prowlKey, 0, 64};
  f[i++] = {"alDly",   G9, "Alert after a problem lasted (min)", "KNX tunnel down, OpenTherm link lost, heat pump fault, control value missing", F_U8, &c.alertDelayMin, 1, 60};
  f[i++] = {"knxRst",  G9, "Restart when KNX tunnel is down for (min)", "0 = never; the restart is reported on Prowl", F_U16, &c.knxRestartMin, 0, 1440};
  f[i++] = {"ntfBoot", G9, "Message after every restart", "includes the reason of the restart", F_BOOL, &c.notifyBoot, 0, 0};
  f[i++] = {"httpRdr", G8, "Redirect HTTP (port 80) to HTTPS", "the page is served over HTTPS on port 443; untick to also serve it unencrypted on port 80", F_BOOL, &c.httpRedirect, 0, 0};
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
      case F_SECRET:
      case F_STR:   *(String*)f[i].p   = p.getString(f[i].key, *(String*)df[i].p); break;
      case F_U16:
      case F_PA:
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
      case F_SECRET:
      case F_STR:   p.putString(f[i].key, *(String*)f[i].p); break;
      case F_U16:
      case F_PA:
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

// Physical (individual) address "area.line.device", e.g. 1.1.250; empty = 0 (automatic).
String paToStr(uint16_t pa) {
  if (pa == 0) return "";
  char b[16];
  snprintf(b, sizeof b, "%u.%u.%u", pa >> 12, (pa >> 8) & 0xF, pa & 0xFF);
  return b;
}
bool paParse(const String& s, uint16_t& out) {
  String t = s; t.trim();
  if (t.length() == 0) { out = 0; return true; }
  int a = t.indexOf('.'), b = t.indexOf('.', a + 1);
  if (a < 1 || b < a + 2 || t.indexOf('.', b + 1) >= 0) return false;
  String parts[3] = {t.substring(0, a), t.substring(a + 1, b), t.substring(b + 1)};
  for (const String& x : parts) {
    if (x.length() == 0 || x.length() > 3) return false;
    for (unsigned k = 0; k < x.length(); k++) if (!isdigit(x[k])) return false;
  }
  int ar = parts[0].toInt(), ln = parts[1].toInt(), dv = parts[2].toInt();
  if (ar > 15 || ln > 15 || dv > 255) return false;
  out = (uint16_t)((ar << 12) | (ln << 8) | dv);
  return out != 0;
}

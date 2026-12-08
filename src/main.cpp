// KNX (Berker B.IQ RTR) -> OpenTherm heat pump bridge for ESP32.
// No Home Assistant, no OpenTherm gateway box.
//
// KNX side: minimal built-in KNXnet/IP tunneling client (UDP) towards a KNX IP interface.
// OT side : ihormelnyk/OpenTherm Library; the ESP32 acts as OpenTherm MASTER (thermostat).
// Settings: via the built-in web page (http://knx-ot-bridge.local/), stored in flash (NVS).
// WiFi credentials: secrets.h (copy secrets.example.h).

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiUdp.h>
#include <OpenTherm.h>
#include <ArduinoOTA.h>
#include <esp_system.h>
#include <stdarg.h>
#include <time.h>
#include "secrets.h"
#include "config.h"

// ---------- logging: Serial + syslog (UDP) ----------
WiFiUDP   syslogUdp;
IPAddress syslogIp;
bool      syslogOk = false;

void logMsg(uint8_t severity, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void logMsg(uint8_t severity, const char* fmt, ...) {
  char msg[240];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof msg, fmt, ap);
  va_end(ap);
  Serial.printf("[%8.1fs] %s\n", millis() / 1000.0, msg);

  if (!syslogOk || WiFi.status() != WL_CONNECTED) return;
  char ts[20] = "Jan  1 00:00:00";             // fallback until NTP has synced
  time_t now = time(nullptr);
  if (now > 1700000000) {
    struct tm t;
    localtime_r(&now, &t);
    strftime(ts, sizeof ts, "%b %e %H:%M:%S", &t);
  }
  char pkt[300];
  int n = snprintf(pkt, sizeof pkt, "<%d>%s %s %s: %s", 16 * 8 + severity, ts, DEVICE_HOSTNAME, "knx-ot", msg);
  if (n > (int)sizeof pkt - 1) n = sizeof pkt - 1;
  syslogUdp.beginPacket(syslogIp, cfg.sysPort);
  syslogUdp.write((const uint8_t*)pkt, n);
  syslogUdp.endPacket();
}
#define LOGI(...) logMsg(6, __VA_ARGS__)   // info
#define LOGW(...) logMsg(4, __VA_ARGS__)   // warning

// ---------- state ----------
float    ctrlVal = NAN;     uint32_t ctrlAt = 0;
float    roomTemp = NAN;  uint32_t roomTempAt = 0;  bool roomTempDirty = false;
float    roomSet = NAN;   uint32_t roomSetAt = 0;   bool roomSetDirty = false;
bool     demand = false;
float    flowSet = 35.0f;
float    boilerTemp = NAN, returnTemp = NAN;
bool     chActive = false, fault = false;
uint8_t  otFailures = 0;           // consecutive failed OT exchanges
uint32_t otOk = 0, otFailTotal = 0;
bool     otLinkUp = false, flame = false;

// ---------- OpenTherm ----------
OpenTherm* ot = nullptr;
void IRAM_ATTR otIsr() { if (ot) ot->handleInterrupt(); }

// ---------- KNXnet/IP tunneling ----------
WiFiUDP   udp;
IPAddress gwIp;
uint8_t   channel = 0, txSeq = 0;
bool      connected = false;
uint32_t  knxRxCount = 0;
// (knxRxCount: number of group telegrams received through the tunnel)
uint32_t  lastConnTry = 0, lastHb = 0, lastHbAck = 0;

void putHeader(uint8_t* b, uint16_t svc, uint16_t len) {
  b[0] = 0x06; b[1] = 0x10;
  b[2] = svc >> 8; b[3] = svc & 0xFF;
  b[4] = len >> 8; b[5] = len & 0xFF;
}

void putHpai(uint8_t* p) {
  IPAddress ip = WiFi.localIP();
  p[0] = 8; p[1] = 0x01;  // length, UDP
  p[2] = ip[0]; p[3] = ip[1]; p[4] = ip[2]; p[5] = ip[3];
  p[6] = cfg.localPort >> 8; p[7] = cfg.localPort & 0xFF;
}

void udpSend(const uint8_t* b, size_t n) {
  udp.beginPacket(gwIp, cfg.gwPort);
  udp.write(b, n);
  udp.endPacket();
}

void knxConnect() {
  uint8_t b[26];
  putHeader(b, 0x0205, 26);
  putHpai(b + 6);    // control endpoint
  putHpai(b + 14);   // data endpoint
  b[22] = 4; b[23] = 0x04; b[24] = 0x02; b[25] = 0x00;  // CRI: tunnel, link layer
  udpSend(b, sizeof b);
}

void knxHeartbeat() {
  uint8_t b[16];
  putHeader(b, 0x0207, 16);
  b[6] = channel; b[7] = 0;
  putHpai(b + 8);
  udpSend(b, sizeof b);
}

void knxDisconnect() {
  uint8_t b[16];
  putHeader(b, 0x0209, 16);
  b[6] = channel; b[7] = 0;
  putHpai(b + 8);
  udpSend(b, sizeof b);
}

// Close the tunnel cleanly (so the interface keeps no "ghost tunnel") and reconnect
void knxDrop(const char* why) {
  if (!connected) return;
  knxDisconnect();
  connected = false;
  LOGW("KNX: tunnel closed (%s)", why);
}

// ---- Send queue: the interface expects an ACK for each telegram before the next may be sent ----
struct KnxOut { uint16_t ga, apci; uint8_t d[2], n; };
const uint8_t KNX_OUTQ = 10;
KnxOut   knxOut[KNX_OUTQ];
uint8_t  knxOutHead = 0, knxOutTail = 0, knxSentSeq = 0;
bool     knxAwaitAck = false;
uint32_t knxSentAt = 0;

// apci: 0x0000 = GroupValueRead, 0x0080 = GroupValueWrite (a 6-bit value may sit in the low bits)
// d/n : extra data bytes after the APCI (n = 0 for 1-bit/6-bit values)
void knxSend(uint16_t ga, uint16_t apci, const uint8_t* d, uint8_t n) {
  if (!connected || ga == 0) return;
  uint8_t next = (knxOutTail + 1) % KNX_OUTQ;
  if (next == knxOutHead) { LOGW("KNX: send queue full, telegram skipped"); return; }
  KnxOut& o = knxOut[knxOutTail];
  o.ga = ga; o.apci = apci; o.n = n > 2 ? 2 : n;
  for (uint8_t k = 0; k < o.n; k++) o.d[k] = d[k];
  knxOutTail = next;
}

void knxTransmit(const KnxOut& o) {
  uint8_t b[32];
  uint8_t i = 0;
  uint8_t seq = txSeq++;
  knxSentSeq = seq;
  putHeader(b, 0x0420, 6 + 4 + 11 + o.n);
  i = 6;
  b[i++] = 0x04; b[i++] = channel; b[i++] = seq; b[i++] = 0x00;      // connection header
  b[i++] = 0x11; b[i++] = 0x00;                                      // L_Data.req, no additional info
  b[i++] = 0xBC; b[i++] = 0xE0;                                      // ctrl1, ctrl2 (group address)
  b[i++] = 0x00; b[i++] = 0x00;                                      // source address: filled in by the interface
  b[i++] = o.ga >> 8; b[i++] = o.ga & 0xFF;
  b[i++] = 1 + o.n;                                                  // NPDU length
  b[i++] = o.apci >> 8; b[i++] = o.apci & 0xFF;
  for (uint8_t k = 0; k < o.n; k++) b[i++] = o.d[k];
  udpSend(b, i);
}

void knxPump() {
  uint32_t now = millis();
  if (!connected) { knxOutHead = knxOutTail = 0; knxAwaitAck = false; return; }
  if (knxAwaitAck && now - knxSentAt > 1000) { knxAwaitAck = false; LOGW("KNX: no ACK from interface for sent telegram"); }
  if (!knxAwaitAck && knxOutHead != knxOutTail) {
    knxTransmit(knxOut[knxOutHead]);
    knxOutHead = (knxOutHead + 1) % KNX_OUTQ;
    knxAwaitAck = true; knxSentAt = now;
  }
}

void knxWriteBit(uint16_t ga, bool v) { knxSend(ga, 0x0080 | (v ? 1 : 0), nullptr, 0); }

void putDpt9(float v, uint8_t* o) {
  long m = lroundf(v * 100.0f);
  int e = 0;
  while (m < -2048 || m > 2047) { m >>= 1; e++; }
  uint16_t r = (m < 0 ? 0x8000 : 0) | (e << 11) | (m & 0x07FF);
  o[0] = r >> 8; o[1] = r & 0xFF;
}
float getDpt9(const uint8_t* d) {
  uint16_t r = (d[0] << 8) | d[1];
  int e = (r >> 11) & 0x0F;
  int m = r & 0x07FF;
  if (r & 0x8000) m -= 2048;
  return 0.01f * m * (1 << e);
}
void knxWriteTemp(uint16_t ga, float v) {
  uint8_t d[2]; putDpt9(v, d);
  knxSend(ga, 0x0080, d, 2);
}

void handleGroupTelegram(uint16_t src, uint16_t dst, uint16_t cmd, uint8_t small6,
                         const uint8_t* data, uint8_t len, uint8_t avail) {
  const char* cs = cmd == 0x080 ? "write" : cmd == 0x040 ? "response" : cmd == 0x000 ? "read" : "other";
  uint8_t nd = len > 1 ? len - 1 : 0;          // number of data bytes after the APCI
  if (nd > avail) nd = avail;
  char raw[32];
  if (nd == 0) {
    snprintf(raw, sizeof raw, "6bit=0x%02X", small6);
  } else {
    char* q = raw;
    for (uint8_t i = 0; i < nd && i < 6; i++) q += snprintf(q, raw + sizeof raw - q, "%02X ", data[i]);
    *q = '\0';
  }
  if (dst != cfg.gaCtrl && dst != cfg.gaRoomTemp && dst != cfg.gaRoomSet) {
    if (cfg.logAllKnx)
      LOGI("KNX RX (other): %u.%u.%u -> %u/%u/%u %s raw=[%s]", src >> 12, (src >> 8) & 0xF, src & 0xFF,
           dst >> 11, (dst >> 8) & 7, dst & 0xFF, cs, raw);
    return;
  }
  if (cmd != 0x080 && cmd != 0x040) {          // read request etc. on one of our GAs
    LOGI("KNX RX: %s on %u/%u/%u from %u.%u.%u ignored", cs, dst >> 11, (dst >> 8) & 7, dst & 0xFF,
         src >> 12, (src >> 8) & 0xF, src & 0xFF);
    return;
  }
  if (dst == cfg.gaRoomTemp || dst == cfg.gaRoomSet) {          // DPT 9.001 (2 bytes)
    const char* nm = dst == cfg.gaRoomTemp ? "Room temperature" : "Room setpoint";
    if (nd != 2) { LOGW("KNX RX: %s with unexpected length (len=%u, raw=[%s]) - expected DPT 9.001", nm, len, raw); return; }
    float v = getDpt9(data);
    if (v < -50.0f || v > 100.0f) { LOGW("KNX RX: %s %.2f C out of range, ignored", nm, v); return; }
    if (dst == cfg.gaRoomTemp) { roomTemp = v; roomTempAt = millis(); roomTempDirty = true; }
    else                     { roomSet = v;  roomSetAt = millis();  roomSetDirty = true; }
    LOGI("KNX RX: %u.%u.%u -> %u/%u/%u %s raw=[%s] => %s %.2f C",
         src >> 12, (src >> 8) & 0xF, src & 0xFF, dst >> 11, (dst >> 8) & 7, dst & 0xFF, cs, raw, nm, v);
    return;
  }
  if (nd != 1) {
    LOGW("KNX RX: control value with unexpected length (len=%u, raw=[%s]) - expected DPT 5.001", len, raw);
    return;
  }
  ctrlVal = data[0] * 100.0f / 255.0f; ctrlAt = millis();
  LOGI("KNX RX: %u.%u.%u -> %u/%u/%u %s raw=[%s] => control value %.1f %%",
       src >> 12, (src >> 8) & 0xF, src & 0xFF, dst >> 11, (dst >> 8) & 7, dst & 0xFF, cs, raw, ctrlVal);
}

bool knxPoll() {
  int plen = udp.parsePacket();
  if (plen <= 0) return false;
  uint8_t b[64];
  int n = udp.read(b, min(plen, (int)sizeof b));
  if (n < 8 || b[0] != 0x06) return true;
  uint16_t svc = (b[2] << 8) | b[3];

  switch (svc) {
    case 0x0206:  // CONNECT_RESPONSE
      if (b[7] == 0x00) {
        channel = b[6]; connected = true; txSeq = 0;
        knxOutHead = knxOutTail = 0; knxAwaitAck = false;
        lastHb = lastHbAck = millis();
        LOGI("KNX: tunnel open, channel %u", channel);
        knxSend(cfg.gaCtrl, 0x0000, nullptr, 0);   // request current values (the queue spaces them out)
        knxSend(cfg.gaRoomTemp, 0x0000, nullptr, 0);
        knxSend(cfg.gaRoomSet, 0x0000, nullptr, 0);
      } else {
        LOGW("KNX: connect refused, status 0x%02X (no free tunnel?)", b[7]);
      }
      break;
    case 0x0208:  // CONNECTIONSTATE_RESPONSE
      if (b[7] == 0x00) lastHbAck = millis();
      else { char why[40]; snprintf(why, sizeof why, "heartbeat status 0x%02X", b[7]); knxDrop(why); }
      break;
    case 0x0209: {  // DISCONNECT_REQUEST from the interface
      uint8_t ch = b[6];
      uint8_t rsp[8] = {0x06, 0x10, 0x02, 0x0A, 0x00, 0x08, ch, 0x00};   // DISCONNECT_RESPONSE
      udpSend(rsp, sizeof rsp);
      if (connected && ch == channel) { connected = false; LOGW("KNX: interface closed the tunnel (disconnect, channel %u)", ch); }
      else LOGI("KNX: disconnect for other channel (%u) ignored", ch);
      break;
    }
    case 0x0421:  // TUNNELING_ACK for our telegram
      if (n >= 10 && connected && b[7] == channel && b[8] == knxSentSeq) {
        knxAwaitAck = false;
        if (b[9] != 0x00) LOGW("KNX: interface rejected telegram, status 0x%02X", b[9]);
      }
      break;
    case 0x0420: {  // TUNNELING_REQUEST
      if (!connected || n < 21 || b[7] != channel) break;
      uint8_t ack[10] = {0x06, 0x10, 0x04, 0x21, 0x00, 0x0A, 0x04, channel, b[8], 0x00};
      udpSend(ack, sizeof ack);
      uint8_t ai = b[11];
      if (b[10] == 0x2E) {                      // L_Data.con: confirmation of our own telegram
        if (n >= 13 + ai && (b[12 + ai] & 0x01)) LOGW("KNX: interface reports an ERROR for a sent telegram");
        break;
      }
      if (b[10] != 0x29) break;                 // otherwise only L_Data.ind
      if (n < 12 + ai + 9) break;
      const uint8_t* c = &b[12 + ai];           // c[0]=ctrl1 c[1]=ctrl2 c[2,3]=src c[4,5]=dst c[6]=len
      if (!(c[1] & 0x80)) break;                // not a group address
      knxRxCount++;
      uint16_t dst  = (c[4] << 8) | c[5];
      uint16_t apci = ((c[7] & 0x03) << 8) | c[8];
      uint16_t src = (c[2] << 8) | c[3];
      int avail = n - (12 + ai + 9);                // data bytes available in the packet
      handleGroupTelegram(src, dst, apci & 0x3C0, c[8] & 0x3F, &c[9], c[6], avail > 0 ? avail : 0);
      break;
    }
    default: break;
  }
  return true;
}

void knxLoop() {
  for (uint8_t i = 0; i < 16 && knxPoll(); i++) {}   // process all waiting packets
  uint32_t now = millis();                           // AFTER processing, otherwise 'now' may be < lastHbAck
  knxPump();
  if (!connected) {
    static uint8_t tries = 0;
    if (now - lastConnTry > 10000) {
      lastConnTry = now; knxConnect();
      if (tries++ % 6 == 0) LOGI("KNX: connecting to %s:%u ...", cfg.gwIp.c_str(), cfg.gwPort);
    }
    return;
  }
  if (now - lastHb > 55000) { lastHb = now; knxHeartbeat(); }
  if ((int32_t)(now - lastHbAck) > 180000) knxDrop("no heartbeat response");
}

// ---------- control ----------
void computeControl() {
  static bool prevDemand = false, prevStale = true;
  static float prevFlow = NAN;
  uint32_t now = millis();
  bool ctrlFresh = !isnan(ctrlVal) && (now - ctrlAt < (uint32_t)cfg.ctrlTimeoutMin * 60000UL);
  if (ctrlFresh == prevStale) {   // prevStale = "was stale"; log changes
    if (!ctrlFresh) LOGW("CTRL: control value stale/missing -> heating OFF (fail-safe)");
    else LOGI("CTRL: control value fresh again");
    prevStale = !ctrlFresh;
  }
  if (!ctrlFresh) { demand = false; }
  else {
    if (ctrlVal >= cfg.demandOn) demand = true;
    else if (ctrlVal <= cfg.demandOff) demand = false;
    flowSet = cfg.flowMin + (cfg.flowMax - cfg.flowMin) * constrain(ctrlVal, 0.0f, 100.0f) / 100.0f;
  }
  if (demand != prevDemand) {
    LOGI("CTRL: heat demand %s (control value %.1f %%)", demand ? "ON" : "OFF", ctrlVal);
    prevDemand = demand;
  }
  if (isnan(prevFlow) || fabsf(flowSet - prevFlow) >= 0.5f) {
    LOGI("CTRL: requested flow temperature %.1f C", flowSet);
    prevFlow = flowSet;
  }
}

// ---------- OpenTherm cycle (>= once per second, otherwise the slave falls back) ----------
// Raw OpenTherm transaction. We build the frame ourselves (type/id/data + even parity);
// the library only handles the Manchester timing and reception.
const uint8_t OT_READ = 0, OT_WRITE = 1;

static float f88(uint16_t v) { return (int16_t)v / 256.0f; }
static uint16_t toF88(float t) { return (uint16_t)(int16_t)lroundf(t * 256.0f); }
static const char* otTypeName(uint8_t t) {
  static const char* n[8] = {"READ_DATA", "WRITE_DATA", "INVALID_DATA", "RESERVED",
                             "READ_ACK", "WRITE_ACK", "DATA_INVALID", "UNKNOWN_DATAID"};
  return n[t & 7];
}

unsigned long otFrame(uint8_t type, uint8_t id, uint16_t data) {
  unsigned long f = ((unsigned long)type << 28) | ((unsigned long)id << 16) | data;
  if (__builtin_parityl(f)) f |= 0x80000000UL;   // even parity
  return f;
}

// Only log on change or every 10 s, unless cfg.logOtAlways
bool otShouldLog(uint8_t id, unsigned long raw) {
  static uint8_t ids[12]; static unsigned long raws[12]; static uint32_t at[12]; static uint8_t used = 0;
  for (uint8_t i = 0; i < used; i++) {
    if (ids[i] != id) continue;
    bool go = cfg.logOtAlways || raws[i] != raw || millis() - at[i] > 10000;
    if (go) { raws[i] = raw; at[i] = millis(); }
    return go;
  }
  if (used < 12) { ids[used] = id; raws[used] = raw; at[used] = millis(); used++; }
  return true;
}

void otRx(uint8_t id, const char* label, unsigned long r) {
  if (!otShouldLog(id, r)) return;
  uint16_t v = r & 0xFFFF;
  uint8_t type = (r >> 28) & 7;
  char d[96] = "";
  if (!ot->isValidResponse(r)) {
    snprintf(d, sizeof d, "INVALID or unsupported");
  } else {
    switch (id) {
      case 0:  snprintf(d, sizeof d, "master=0x%02X slave=0x%02X [fault=%d CH=%d DHW=%d flame=%d cooling=%d]",
                        v >> 8, v & 0xFF, v & 1, (v >> 1) & 1, (v >> 2) & 1, (v >> 3) & 1, (v >> 4) & 1); break;
      case 3:  snprintf(d, sizeof d, "config=0x%02X member-id=%u", v >> 8, v & 0xFF); break;
      case 25: snprintf(d, sizeof d, "flow=%.2f C", f88(v)); break;
      case 28: snprintf(d, sizeof d, "return=%.2f C", f88(v)); break;
      default: break;
    }
  }
  LOGI("OT RX: %-12s id=%u type=%s raw=0x%08lX data=0x%04X %s", label, id, otTypeName(type), r, v, d);
}

// ---------- OpenTherm: non-blocking ----------
// Transactions are queued and handled from loop(). The loop therefore keeps running fast enough
// to acknowledge KNX telegrams within 1 s, even without an OT slave.
struct OtReq { uint8_t type, id; uint16_t data; const char* label; };
const uint8_t OT_QN = 12;
OtReq    otQueue[OT_QN];
uint8_t  otQHead = 0, otQTail = 0;
OtReq    otCur;
bool     otPending = false, otCfgRead = false;
uint32_t otSentAt = 0, otLastEnd = 0, otLastStatusReq = 0, otLastSlow = 0, otLastRoomT = 0, otLastRoomS = 0;

volatile bool otRespReady = false;
unsigned long otRespRaw = 0;
int           otRespStatus = 0;   // 0=NONE 1=SUCCESS 2=INVALID 3=TIMEOUT
void otProcessResponse(unsigned long response, OpenThermResponseStatus status) {
  otRespRaw = response; otRespStatus = (int)status; otRespReady = true;
}

void otEnqueue(uint8_t type, uint8_t id, uint16_t data, const char* label) {
  uint8_t next = (otQTail + 1) % OT_QN;
  if (next == otQHead) return;                  // queue full: skip
  otQueue[otQTail] = {type, id, data, label};
  otQTail = next;
}

// WRITE_ACK: the slave only confirms that the value was accepted; the echo in the data is optional
// (some slaves return 0) and is therefore not logged as a value. We log what WE sent.
void otWriteAck(const OtReq& rq, unsigned long r, bool valid) {
  uint16_t echo = r & 0xFFFF;
  if (!valid) {
    otFailTotal++;
    LOGW("OT: %s %.2f C NOT accepted (type=%s, raw=0x%08lX)", rq.label, f88(rq.data), otTypeName((r >> 28) & 7), r);
    return;
  }
  static uint32_t lastAt[3]; static uint16_t lastData[3]; static bool seen[3];
  uint8_t k = rq.id == 1 ? 0 : rq.id == 16 ? 1 : 2;
  uint32_t now = millis();
  if (!cfg.logOtAlways && seen[k] && lastData[k] == rq.data && now - lastAt[k] < 60000) return;
  seen[k] = true; lastData[k] = rq.data; lastAt[k] = now;
  if (echo != 0 && echo != rq.data)
    LOGI("OT: %s %.2f C accepted (WRITE_ACK, slave echoes %.2f C)", rq.label, f88(rq.data), f88(echo));
  else
    LOGI("OT: %s %.2f C accepted (WRITE_ACK)", rq.label, f88(rq.data));
}

void otHandleResponse(const OtReq& rq, unsigned long r, int st) {
  bool valid = ot->isValidResponse(r);
  // Stricter check: a read must be answered with READ_ACK (4) carrying the same data ID.
  // Corrupted frames can pass the parity check, so reject anything that does not match.
  if (valid && rq.type == OT_READ &&
      (((r >> 28) & 7) != 4 || ((r >> 16) & 0xFF) != rq.id)) valid = false;

  if (rq.id == 0) {                             // Status = heartbeat + CH enable
    if (!valid) {
      otFailTotal++;
      if (otFailures < 255) otFailures++;
      if (otFailures == 1 || otFailures % 30 == 0)
        LOGW("OT: no valid response (status=%d, raw=0x%08lX, type=%s, consecutive=%u, total=%lu)",
             st, r, otTypeName((r >> 28) & 7), otFailures, (unsigned long)otFailTotal);
      if (otFailures == 5) {
        otLinkUp = false; otCfgRead = false; boilerTemp = NAN; returnTemp = NAN;   // do not forward stale values
        LOGW("OT: NO CONNECTION to heat pump (check wiring/pins)");
      }
      return;
    }
    if (!otLinkUp) { otLinkUp = true; otCfgRead = false; LOGI("OT: connection OK (after %u failed attempts)", otFailures); }
    otFailures = 0; otOk++;
    otRx(0, "Status", r);

    uint8_t slave = r & 0xFF;
    bool nFault = slave & 0x01, nCh = slave & 0x02, nFlame = slave & 0x08;
    if (nCh != chActive)   { LOGI("OT: CH active -> %d", nCh); }
    if (nFault != fault)   { LOGW("OT: FAULT -> %d", nFault); }
    if (nFlame != flame)   { LOGI("OT: flame -> %d", nFlame); }
    chActive = nCh; fault = nFault; flame = nFlame;

    if (demand) otEnqueue(OT_WRITE, 1, toF88(flowSet), "TSet");
    uint32_t nowMs = millis();
    bool tFresh = !isnan(roomTemp) && (nowMs - roomTempAt < (uint32_t)cfg.roomTimeoutMin * 60000UL);
    if (tFresh && (roomTempDirty || nowMs - otLastRoomT >= (uint32_t)cfg.roomResendS * 1000UL)) {
      roomTempDirty = false; otLastRoomT = nowMs;
      otEnqueue(OT_WRITE, 24, toF88(roomTemp), "RoomTemp");          // ID 24 Tr
    }
    if (!isnan(roomSet) && (roomSetDirty || nowMs - otLastRoomS >= (uint32_t)cfg.roomResendS * 1000UL)) {
      roomSetDirty = false; otLastRoomS = nowMs;
      otEnqueue(OT_WRITE, 16, toF88(roomSet), "RoomSetpoint");      // ID 16 TrSet
    }
    if (!otCfgRead) { otCfgRead = true; otEnqueue(OT_READ, 3, 0, "SlaveConfig"); }
    if (millis() - otLastSlow > 10000) {
      otLastSlow = millis();
      otEnqueue(OT_READ, 25, 0, "Flow");
      otEnqueue(OT_READ, 28, 0, "Return");
    }
    return;
  }

  if (rq.type == OT_WRITE) { otWriteAck(rq, r, valid); return; }

  otRx(rq.id, rq.label, r);
  // Plausibility limits (0..100 C) so line noise never reaches the logs or KNX
  auto plausible = [](float t) { return !isnan(t) && t >= 0.0f && t <= 100.0f; };
  if (valid && rq.id == 25) { float t = f88(r & 0xFFFF); if (plausible(t)) boilerTemp = t; else LOGW("OT: implausible flow %.1f C ignored", t); }
  if (valid && rq.id == 28) { float t = f88(r & 0xFFFF); if (plausible(t)) returnTemp = t; else LOGW("OT: implausible return %.1f C ignored", t); }
  if (rq.id == 28)                              // last of the slow reads: summary
    LOGI("OT: demand=%d flow requested=%.1f measured=%.1f return=%.1f CH=%d flame=%d fault=%d",
         demand, flowSet, boilerTemp, returnTemp, chActive, flame, fault);
}

// Call on every loop iteration
void otPoll() {
  ot->process();
  uint32_t now = millis();

  if (otPending && !otRespReady && now - otSentAt > 2000) {   // safety net: callback never arrived
    otRespRaw = 0; otRespStatus = 3; otRespReady = true;
  }
  if (otPending && otRespReady) {
    otRespReady = false; otPending = false; otLastEnd = now;
    otHandleResponse(otCur, otRespRaw, otRespStatus);
  }

  // Heartbeat: every second while the link works, otherwise retry every 5 s
  uint32_t period = otLinkUp ? 1000 : 5000;
  if (!otPending && otQHead == otQTail && now - otLastStatusReq >= period) {
    otLastStatusReq = now;
    otEnqueue(OT_READ, 0, (uint16_t)(demand ? 0x01 : 0x00) << 8, "Status");
  }

  // Send next transaction (OT spec: >= 100 ms between transactions)
  if (!otPending && otQHead != otQTail && now - otLastEnd >= 110) {
    otCur = otQueue[otQHead];
    otQHead = (otQHead + 1) % OT_QN;
    otRespReady = false;
    if (ot->sendRequestAync(otFrame(otCur.type, otCur.id, otCur.data))) { otPending = true; otSentAt = now; }
    else otLastEnd = now;
  }
}

void logSummary() {
  static uint32_t last = 0;
  if (millis() - last < 60000) return;
  last = millis();
  LOGI("STATUS: wifi=%ddBm knx=%s knxrx=%lu ctrl=%.1f%%(%lus) room=%.1f/%.1f demand=%d TSet=%.1f OT=%s ok=%lu fail=%lu heap=%u",
       WiFi.RSSI(), connected ? "ok" : "OFF", (unsigned long)knxRxCount,
       isnan(ctrlVal) ? -1.0f : ctrlVal, isnan(ctrlVal) ? 0UL : (unsigned long)((millis() - ctrlAt) / 1000),
       isnan(roomTemp) ? -99.0f : roomTemp, isnan(roomSet) ? -99.0f : roomSet,
       demand, flowSet,
       otLinkUp ? "ok" : "OFF", (unsigned long)otOk, (unsigned long)otFailTotal, ESP.getFreeHeap());
}

void publishStatus() {
  static uint32_t last = 0;
  if (!connected || millis() - last < 60000) return;
  last = millis();
  if (cfg.gaFlowSet) knxWriteTemp(cfg.gaFlowSet, flowSet);          // value computed by the ESP: always send
  if (otLinkUp) {                                   // feedback from the heat pump: only while the OT link works
    if (cfg.gaFlowAct && !isnan(boilerTemp)) knxWriteTemp(cfg.gaFlowAct, boilerTemp);
    if (cfg.gaReturn && !isnan(returnTemp)) knxWriteTemp(cfg.gaReturn, returnTemp);
    if (cfg.gaCh) knxWriteBit(cfg.gaCh, chActive);
    if (cfg.gaFault) knxWriteBit(cfg.gaFault, fault);
  }
}

#include "webui.h"

volatile int wifiDiscReason = -1;
void onWifiEvent(WiFiEvent_t ev, WiFiEventInfo_t info) {
  if (ev == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) wifiDiscReason = info.wifi_sta_disconnected.reason;
}

void setup() {
  Serial.begin(115200);
  cfgLoad();
  gwIp.fromString(cfg.gwIp);
  WiFi.setHostname(DEVICE_HOSTNAME);          // MUST be called before WiFi.mode(), otherwise the old name is sent in the DHCP request
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);                       // no WiFi power save: more stable connection
  WiFi.setAutoReconnect(true);
  WiFi.onEvent(onWifiEvent);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  LOGI("Start: OT in=GPIO%d out=GPIO%d, KNX interface %s", cfg.otIn, cfg.otOut, cfg.gwIp.c_str());
  while (WiFi.status() != WL_CONNECTED) { delay(250); }
  LOGI("WiFi OK, IP %s, %ddBm", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  configTzTime(cfg.tz.c_str(), cfg.ntp.c_str());
  if (cfg.sysHost.length()) {
    syslogOk = syslogIp.fromString(cfg.sysHost) || (WiFi.hostByName(cfg.sysHost.c_str(), syslogIp) == 1);
    if (syslogOk) LOGI("Syslog active to %s:%u", cfg.sysHost.c_str(), cfg.sysPort);
    else Serial.println("Syslog: hostname cannot be resolved, Serial only");
  }
  LOGI("Reset reason: %d (1=power-on, 3=software, 4=panic, 5-7=watchdog, 8=deep sleep, 9=brown-out)", (int)esp_reset_reason());
  udp.begin(cfg.localPort);
  ot = new OpenTherm(cfg.otIn, cfg.otOut);
  ot->begin(otIsr, otProcessResponse);
  webSetup();

  // Network OTA for PlatformIO (upload_protocol = espota). mDNS is already started by webSetup().
  ArduinoOTA.setHostname(DEVICE_HOSTNAME);
  ArduinoOTA.setMdnsEnabled(false);
  if (WEB_PASS[0] != '\0') ArduinoOTA.setPassword(WEB_PASS);
  ArduinoOTA.onStart([]() { LOGI("OTA: start"); });
  ArduinoOTA.onEnd([]() { LOGI("OTA: done, restarting"); });
  ArduinoOTA.onError([](ota_error_t e) { LOGW("OTA: error %u", (unsigned)e); });
  ArduinoOTA.begin();
  MDNS.enableArduino(3232, WEB_PASS[0] != '\0');
  LOGI("Firmware %s, built %s %s", FW_VERSION, __DATE__, __TIME__);
}

void loop() {
  static bool wasWifi = true;
  bool nowWifi = WiFi.status() == WL_CONNECTED;
  if (nowWifi != wasWifi) {
    if (nowWifi) LOGI("WiFi: connected, %ddBm", WiFi.RSSI());
    else LOGW("WiFi: CONNECTION LOST (reason %d)", (int)wifiDiscReason);
    wasWifi = nowWifi;
  }
  ArduinoOTA.handle();
  webLoop();
  knxLoop();
  computeControl();
  otPoll();
  publishStatus();
  logSummary();
  delay(1);
}

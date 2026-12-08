// Built-in web server: live status + all settings. Included in main.cpp after the global state.
#pragma once
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Update.h>

WebServer web(80);
uint32_t  webRestartAt = 0;

static bool webAuth() {
  if (WEB_PASS[0] == '\0') return true;
  if (web.authenticate("admin", WEB_PASS)) return true;
  web.requestAuthentication();
  return false;
}

// Like webAuth(), but without sending a challenge (used inside the upload callback).
static bool webAuthOk() { return WEB_PASS[0] == '\0' || web.authenticate("admin", WEB_PASS); }

static String esc(const String& s) {
  String o;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') o += "&amp;"; else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;"; else if (c == '"') o += "&quot;"; else o += c;
  }
  return o;
}

static const char PAGE_HEAD[] PROGMEM =
  "<!doctype html><html lang=en><head><meta charset=utf-8>"
  "<meta name=viewport content='width=device-width,initial-scale=1'><title>KNX-OpenTherm bridge</title>"
  "<style>body{font-family:system-ui,sans-serif;max-width:720px;margin:0 auto;padding:12px;background:#f4f5f7;color:#222}"
  "h1{font-size:1.3em}h2{font-size:1.05em;margin:18px 0 6px;border-bottom:1px solid #ccc}"
  ".card{background:#fff;border-radius:8px;padding:10px 14px;margin:10px 0;box-shadow:0 1px 3px #0002}"
  "label{display:block;margin:8px 0 2px;font-size:.9em}small{color:#777;display:block}"
  "input[type=text]{width:100%;box-sizing:border-box;padding:6px;border:1px solid #bbb;border-radius:4px}"
  "button{padding:8px 16px;margin:6px 6px 0 0;border:0;border-radius:4px;background:#1769aa;color:#fff;font-size:1em}"
  "button.r{background:#b33}td{padding:2px 10px 2px 0}.err{color:#b00;font-weight:bold}</style></head><body>"
  "<h1>KNX &harr; OpenTherm bridge</h1>";

static void webStatus() {
  if (!webAuth()) return;
  char b[560];
  snprintf(b, sizeof b,
    "{\"up\":%lu,\"wifi\":%d,\"knx\":%d,\"knxrx\":%lu,\"ctrlVal\":%.1f,\"room\":%.1f,\"roomSet\":%.1f,"
    "\"demand\":%d,\"tset\":%.1f,\"ot\":%d,\"flow\":%.1f,\"ret\":%.1f,\"ch\":%d,\"flame\":%d,\"fault\":%d,"
    "\"ok\":%lu,\"fail\":%lu,\"heap\":%u}",
    (unsigned long)(millis() / 1000), WiFi.RSSI(), connected ? 1 : 0, (unsigned long)knxRxCount,
    isnan(ctrlVal) ? -1.0f : ctrlVal, isnan(roomTemp) ? -99.0f : roomTemp, isnan(roomSet) ? -99.0f : roomSet,
    demand ? 1 : 0, flowSet, otLinkUp ? 1 : 0, isnan(boilerTemp) ? -99.0f : boilerTemp, isnan(returnTemp) ? -99.0f : returnTemp,
    chActive ? 1 : 0, flame ? 1 : 0, fault ? 1 : 0,
    (unsigned long)otOk, (unsigned long)otFailTotal, ESP.getFreeHeap());
  web.send(200, "application/json", b);
}

static void webForm(const String& errors, Config& c) {
  Field f[NFIELDS];
  int n = cfgFields(c, f);
  String h;
  h.reserve(9000);
  h += FPSTR(PAGE_HEAD);
  if (errors.length()) h += "<div class='card err'>" + errors + "</div>";
  h += "<div class=card><table>"
       "<tr><td>Uptime</td><td><span id=up></span> s</td></tr>"
       "<tr><td>WiFi</td><td><span id=wifi></span> dBm</td></tr>"
       "<tr><td>KNX tunnel</td><td><span id=knx></span> (<span id=knxrx></span> telegrams)</td></tr>"
       "<tr><td>Control value</td><td><span id=ctrlVal></span> %</td></tr>"
       "<tr><td>Room / setpoint</td><td><span id=room></span> / <span id=roomSet></span> &deg;C</td></tr>"
       "<tr><td>Heat demand</td><td><span id=demand></span></td></tr>"
       "<tr><td>Flow requested (TSet)</td><td><span id=tset></span> &deg;C</td></tr>"
       "<tr><td>OpenTherm</td><td><span id=ot></span> (ok <span id=ok></span>, failed <span id=fail></span>)</td></tr>"
       "<tr><td>Flow measured</td><td><span id=flow></span> &deg;C</td></tr>"
       "<tr><td>Return measured</td><td><span id=ret></span> &deg;C</td></tr>"
       "<tr><td>CH active / flame / fault</td><td><span id=ch></span> / <span id=flame></span> / <span id=fault></span></td></tr>"
       "</table></div>"
       "<form method=post action=/save>";
  const char* grp = "";
  for (int i = 0; i < n; i++) {
    if (strcmp(grp, f[i].group) != 0) { grp = f[i].group; h += "<h2>"; h += grp; h += "</h2>"; }
    String val;
    switch (f[i].t) {
      case F_STR:   val = *(String*)f[i].p; break;
      case F_U16:   val = String(*(uint16_t*)f[i].p); break;
      case F_U8:    val = String(*(uint8_t*)f[i].p); break;
      case F_FLOAT: val = String(*(float*)f[i].p, 1); break;
      case F_GA:    val = gaToStr(*(uint16_t*)f[i].p); break;
      default: break;
    }
    if (f[i].t == F_BOOL) {
      h += "<label><input type=checkbox name="; h += f[i].key;
      if (*(bool*)f[i].p) h += " checked";
      h += "> "; h += f[i].label; h += "</label>";
    } else {
      h += "<label>"; h += f[i].label; h += "</label><input type=text name="; h += f[i].key;
      h += " value=\""; h += esc(val); h += "\">";
    }
    if (f[i].hint[0]) { h += "<small>"; h += f[i].hint; h += "</small>"; }
  }
  h += "<p><button>Save and restart</button></p></form>"
       "<form method=post action=/reboot style=display:inline><button class=r>Restart only</button></form>"
       "<form method=post action=/reset style=display:inline onsubmit=\"return confirm('Reset all settings to defaults?')\">"
       "<button class=r>Defaults</button></form>"
       "<p><small>WiFi credentials are in secrets.h and cannot be changed here.</small></p>"
       "<h2>Firmware update</h2>"
       "<form method=post action=/update enctype=multipart/form-data>"
       "<input type=file name=firmware accept=.bin required> <button class=r>Upload and restart</button></form>"
       "<small>Heating pauses during the update. Firmware " FW_VERSION " (built " __DATE__ " " __TIME__ ")</small>"
       "<script>function u(){fetch('/status').then(r=>r.json()).then(d=>{"
       "const s=(i,v)=>{const e=document.getElementById(i);if(e)e.textContent=v};"
       "const yn=v=>v?'yes':'no',ok=v=>v?'connected':'NONE';"
       "s('up',d.up);s('wifi',d.wifi);s('knx',ok(d.knx));s('knxrx',d.knxrx);"
       "s('ctrlVal',d.ctrlVal<0?'-':d.ctrlVal);s('room',d.room<-90?'-':d.room);s('roomSet',d.roomSet<-90?'-':d.roomSet);"
       "s('demand',yn(d.demand));s('tset',d.tset);s('ot',ok(d.ot));s('ok',d.ok);s('fail',d.fail);"
       "s('flow',d.flow<-90?'-':d.flow);s('ret',d.ret<-90?'-':d.ret);s('ch',yn(d.ch));s('flame',yn(d.flame));s('fault',yn(d.fault));"
       "}).catch(()=>{})}u();setInterval(u,3000)</script></body></html>";
  web.send(200, "text/html; charset=utf-8", h);
}

static void webSave() {
  if (!webAuth()) return;
  Config t = cfg;
  Field f[NFIELDS];
  int n = cfgFields(t, f);
  String err;
  for (int i = 0; i < n; i++) {
    String a = web.arg(f[i].key); a.trim();
    String bad = String("<div>Invalid: ") + f[i].label + "</div>";
    switch (f[i].t) {
      case F_STR:
        if (a.length() > f[i].hi) err += bad; else *(String*)f[i].p = a;
        break;
      case F_BOOL: *(bool*)f[i].p = web.hasArg(f[i].key); break;
      case F_GA: {
        uint16_t g; if (!gaParse(a, g)) err += bad; else *(uint16_t*)f[i].p = g;
        break;
      }
      default: {
        a.replace(',', '.');
        char* end = nullptr;
        double v = strtod(a.c_str(), &end);
        if (a.length() == 0 || *end != '\0' || v < f[i].lo || v > f[i].hi) { err += bad; break; }
        if (f[i].t == F_FLOAT) *(float*)f[i].p = (float)v;
        else if (f[i].t == F_U8) *(uint8_t*)f[i].p = (uint8_t)v;
        else *(uint16_t*)f[i].p = (uint16_t)v;
      }
    }
  }
  if (t.gwIp.length() == 0) err += "<div>KNX interface must not be empty</div>";
  if (t.gaCtrl == 0) err += "<div>Control value group address is required</div>";
  if (t.flowMin >= t.flowMax) err += "<div>Flow at 0 % must be lower than flow at 100 %</div>";
  if (t.demandOff >= t.demandOn) err += "<div>'OFF at or below' must be lower than 'ON from'</div>";
  if (t.otIn == t.otOut) err += "<div>OT in and out pins must not be equal</div>";
  if (err.length()) { webForm(err, t); return; }   // show the entered values; the active config stays unchanged
  cfg = t;
  cfgSave(cfg);
  LOGI("WEB: settings saved, restarting");
  web.send(200, "text/html; charset=utf-8",
    "<!doctype html><meta charset=utf-8><meta http-equiv=refresh content='12;url=/'>"
    "<body style='font-family:sans-serif'><h2>Saved</h2><p>The device is restarting; this page will reload shortly.</p>");
  webRestartAt = millis() + 1500;
}

static void webRestartPage(const char* msg) {
  web.send(200, "text/html; charset=utf-8",
    String("<!doctype html><meta charset=utf-8><meta http-equiv=refresh content='12;url=/'><body style='font-family:sans-serif'><h2>") +
    msg + "</h2><p>Please wait...</p>");
  webRestartAt = millis() + 1500;
}

// ---- Firmware update through the browser (multipart upload of firmware.bin) ----
static bool updAuthed = false;

static void webUpdateUpload() {
  HTTPUpload& up = web.upload();
  if (up.status == UPLOAD_FILE_START) {
    updAuthed = webAuthOk();
    if (!updAuthed) return;
    LOGI("OTA(web): start, file %s", up.filename.c_str());
    if (!Update.begin(UPDATE_SIZE_UNKNOWN)) LOGW("OTA(web): begin failed: %s", Update.errorString());
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (updAuthed && Update.write(up.buf, up.currentSize) != up.currentSize)
      LOGW("OTA(web): write failed: %s", Update.errorString());
  } else if (up.status == UPLOAD_FILE_END) {
    if (!updAuthed) return;
    if (Update.end(true)) LOGI("OTA(web): done, %u bytes", (unsigned)up.totalSize);
    else LOGW("OTA(web): end failed: %s", Update.errorString());
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    if (updAuthed) Update.abort();
    LOGW("OTA(web): aborted");
  }
}

static void webUpdateDone() {
  if (!webAuth()) return;
  bool ok = updAuthed && !Update.hasError();
  web.sendHeader("Connection", "close");
  if (ok) {
    web.send(200, "text/html; charset=utf-8",
      "<!doctype html><meta charset=utf-8><meta http-equiv=refresh content='15;url=/'>"
      "<body style='font-family:sans-serif'><h2>Update OK</h2><p>The device is restarting...</p>");
    webRestartAt = millis() + 1500;
  } else {
    web.send(500, "text/html; charset=utf-8",
      "<!doctype html><meta charset=utf-8><body style='font-family:sans-serif'>"
      "<h2>Update failed</h2><p>The old firmware keeps running. Check that you selected firmware.bin for this board.</p>"
      "<p><a href=/>Back</a></p>");
  }
}

void webSetup() {
  if (MDNS.begin(DEVICE_HOSTNAME)) MDNS.addService("http", "tcp", 80);
  web.on("/", HTTP_GET, []() { if (webAuth()) webForm("", cfg); });
  web.on("/status", HTTP_GET, webStatus);
  web.on("/save", HTTP_POST, webSave);
  web.on("/update", HTTP_POST, webUpdateDone, webUpdateUpload);
  web.on("/reboot", HTTP_POST, []() { if (!webAuth()) return; LOGI("WEB: restart requested"); webRestartPage("Restarting"); });
  web.on("/reset", HTTP_POST, []() {
    if (!webAuth()) return;
    cfgErase(); LOGW("WEB: settings erased, defaults after restart"); webRestartPage("Defaults restored");
  });
  web.begin();
  LOGI("WEB: http://%s/  (or http://%s.local/)", WiFi.localIP().toString().c_str(), DEVICE_HOSTNAME);
}

void webLoop() {
  web.handleClient();
  if (webRestartAt && (int32_t)(millis() - webRestartAt) >= 0) { delay(100); ESP.restart(); }
}

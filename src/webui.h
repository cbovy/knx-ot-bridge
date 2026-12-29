// Built-in web server: live status + all settings.
// Built on esp_http_server / esp_https_server (the ESP-IDF HTTPS server, which runs on esp-tls). Both are part of the
// Arduino-ESP32 core, so no extra library and no specific platform version is needed.
//   - HTTPS on port 443 with a self-signed certificate (EC P-256) that the device generates once and keeps in NVS,
//     or your own certificate pasted on the page. Port 80 redirects to HTTPS.
//   - If this core has no esp_https_server, or the certificate is rejected, the page is served on port 80 instead.
// The handlers run in the server tasks, parallel to loop(). Included in main.cpp after the global state.
#pragma once
#include <ESPmDNS.h>
#include <Update.h>
#include <Preferences.h>
#include <vector>
#include <utility>
#include <esp_http_server.h>
#include <esp_idf_version.h>
#if __has_include(<esp_https_server.h>)
#include <esp_https_server.h>
#define HAVE_HTTPS 1
#else
#define HAVE_HTTPS 0
#endif
#include <mbedtls/version.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/pk.h>
#include <mbedtls/md.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/base64.h>

enum TlsState : uint8_t { TLS_OFF, TLS_READY, TLS_FAILED };

static httpd_handle_t httpH  = nullptr;          // port 80
static httpd_handle_t httpsH = nullptr;          // port 443
static TlsState tlsState = TLS_OFF;
static String   tlsCertPem, tlsKeyPem;           // must stay allocated while the HTTPS server runs
static String   tlsInfo;                         // subject, validity and fingerprint of the active certificate
static String   tlsProblem;                      // why HTTPS is not running
volatile uint32_t webRestartAt = 0;

static const char* SECURE = "s";                 // user_ctx of handlers registered on the HTTPS server
static inline bool isSecure(httpd_req_t* r) { return r->user_ctx == (void*)SECURE; }

// ---------------------------------------------------------------------------------------------
// Responses and helpers
// ---------------------------------------------------------------------------------------------
static esp_err_t sendBody(httpd_req_t* r, const char* status, const char* type, const char* body, size_t len) {
  httpd_resp_set_status(r, status);
  httpd_resp_set_type(r, type);
  httpd_resp_set_hdr(r, "Cache-Control", "no-store");
  httpd_resp_set_hdr(r, "X-Content-Type-Options", "nosniff");
  return httpd_resp_send(r, body, len);
}
static esp_err_t sendHtml(httpd_req_t* r, const char* status, const String& body) {
  return sendBody(r, status, "text/html; charset=utf-8", body.c_str(), body.length());
}
static esp_err_t sendText(httpd_req_t* r, const char* status, const char* body) {
  return sendBody(r, status, "text/plain", body, strlen(body));
}

// Plain HTTP request while HTTPS runs: send the browser to HTTPS. Returns true when the request has been answered.
static bool webGate(httpd_req_t* r) {
  if (isSecure(r) || !cfg.httpRedirect || !httpsH) return false;
  char host[80] = "";
  if (httpd_req_get_hdr_value_str(r, "Host", host, sizeof host) != ESP_OK || !host[0]) strlcpy(host, WiFi.localIP().toString().c_str(), sizeof host);
  char* colon = strchr(host, ':');
  if (colon) *colon = 0;
  String loc = String("https://") + host + r->uri;
  bool get = r->method == HTTP_GET;
  httpd_resp_set_status(r, get ? "302 Found" : "307 Temporary Redirect");
  httpd_resp_set_hdr(r, "Location", loc.c_str());
  httpd_resp_send(r, "", 0);
  return true;
}

static bool authOk(httpd_req_t* r) {
  if (WEB_PASS[0] == '\0') return true;
  size_t n = httpd_req_get_hdr_value_len(r, "Authorization");
  if (n == 0 || n > 200) return false;
  char hdr[208];
  if (httpd_req_get_hdr_value_str(r, "Authorization", hdr, sizeof hdr) != ESP_OK || strncmp(hdr, "Basic ", 6)) return false;
  unsigned char dec[160];
  size_t olen = 0;
  if (mbedtls_base64_decode(dec, sizeof dec - 1, &olen, (const unsigned char*)hdr + 6, strlen(hdr + 6)) != 0) return false;
  dec[olen] = 0;
  String expect = String("admin:") + WEB_PASS;
  return expect == (const char*)dec;
}

// true = continue handling the request
static bool webAuth(httpd_req_t* r) {
  if (webGate(r)) return false;
  if (authOk(r)) return true;
  httpd_resp_set_status(r, "401 Unauthorized");
  httpd_resp_set_hdr(r, "WWW-Authenticate", "Basic realm=\"knx-ot-bridge\"");
  httpd_resp_send(r, "Login required", HTTPD_RESP_USE_STRLEN);
  return false;
}

static String esc(const String& s) {
  String o;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '&') o += "&amp;"; else if (c == '<') o += "&lt;";
    else if (c == '>') o += "&gt;"; else if (c == '"') o += "&quot;"; else o += c;
  }
  return o;
}

// ---------------------------------------------------------------------------------------------
// Form parsing (application/x-www-form-urlencoded)
// ---------------------------------------------------------------------------------------------
typedef std::vector<std::pair<String, String>> FormData;

static bool readBody(httpd_req_t* r, String& out, size_t maxLen) {
  size_t total = r->content_len, got = 0;
  if (total > maxLen) return false;
  out.reserve(total + 1);
  char buf[256];
  int idle = 0;
  while (got < total) {
    size_t want = total - got < sizeof buf ? total - got : sizeof buf;
    int n = httpd_req_recv(r, buf, want);
    if (n == HTTPD_SOCK_ERR_TIMEOUT) { if (++idle > 3) return false; continue; }
    if (n <= 0) return false;
    idle = 0;
    out.concat(buf, n);
    got += n;
  }
  return true;
}

static String urlDecode(const String& s) {
  String o;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '+') o += ' ';
    else if (c == '%' && i + 2 < s.length() && isxdigit(s[i + 1]) && isxdigit(s[i + 2])) {
      char h[3] = {s[i + 1], s[i + 2], 0};
      o += (char)strtol(h, nullptr, 16);
      i += 2;
    } else o += c;
  }
  return o;
}

static bool readForm(httpd_req_t* r, FormData& out) {
  String body;
  if (!readBody(r, body, 16384)) return false;
  int pos = 0, len = body.length();
  while (len > 0 && pos <= len) {
    int amp = body.indexOf('&', pos);
    if (amp < 0) amp = len;
    String pair = body.substring(pos, amp);
    int eq = pair.indexOf('=');
    String k = eq < 0 ? pair : pair.substring(0, eq);
    String v = eq < 0 ? String("") : pair.substring(eq + 1);
    if (k.length()) out.push_back(std::make_pair(urlDecode(k), urlDecode(v)));
    pos = amp + 1;
  }
  return true;
}

static bool formHas(const FormData& f, const char* key) {
  for (auto& kv : f) if (kv.first == key) return true;
  return false;
}
static String formGet(const FormData& f, const char* key) {
  for (auto& kv : f) if (kv.first == key) return kv.second;
  return String();
}

// ---------------------------------------------------------------------------------------------
// Certificate handling (mbedtls; the code below handles mbedtls 2.x and 3.x)
// ---------------------------------------------------------------------------------------------
#if MBEDTLS_VERSION_NUMBER >= 0x03000000
static int tlsRng(void*, unsigned char* o, size_t n) { esp_fill_random(o, n); return 0; }
#endif

static void tlsDescribe(const String& pem) {
  tlsInfo = "";
  mbedtls_x509_crt crt;
  mbedtls_x509_crt_init(&crt);
  if (mbedtls_x509_crt_parse(&crt, (const unsigned char*)pem.c_str(), pem.length() + 1) == 0) {
    char subj[160];
    mbedtls_x509_dn_gets(subj, sizeof subj, &crt.subject);
    unsigned char h[32];
    mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), crt.raw.p, crt.raw.len, h);
    char fp[100];
    for (int i = 0; i < 32; i++) snprintf(fp + 3 * i, sizeof fp - 3 * i, "%02X%s", h[i], i < 31 ? ":" : "");
    char until[16];
    snprintf(until, sizeof until, "%04d-%02d-%02d", crt.valid_to.year, crt.valid_to.mon, crt.valid_to.day);
    tlsInfo = String(subj) + ", valid until " + until + "\nSHA-256 fingerprint: " + fp;
  }
  mbedtls_x509_crt_free(&crt);
}

static bool tlsSave(const String& crt, const String& key) {
  Preferences p;
  if (!p.begin("tls", false)) return false;
  bool ok = p.putBytes("crtpem", crt.c_str(), crt.length()) == crt.length() &&
            p.putBytes("keypem", key.c_str(), key.length()) == key.length();
  p.end();
  return ok;
}

static void tlsErase() {
  Preferences p;
  if (p.begin("tls", false)) { p.remove("crtpem"); p.remove("keypem"); p.remove("crt"); p.remove("key"); p.end(); }
}

static bool tlsLoad() {
  Preferences p;
  if (!p.begin("tls", false)) return false;
  size_t cl = p.getBytesLength("crtpem"), kl = p.getBytesLength("keypem");
  bool ok = cl > 100 && kl > 100 && cl < 8192 && kl < 8192;
  if (ok) {
    char* b = (char*)malloc((cl > kl ? cl : kl) + 1);
    if (!b) ok = false;
    else {
      p.getBytes("crtpem", b, cl); b[cl] = 0; tlsCertPem = b;
      p.getBytes("keypem", b, kl); b[kl] = 0; tlsKeyPem = b;
      memset(b, 0, kl); free(b);
    }
  }
  p.end();
  return ok;
}

// New self-signed certificate: EC P-256 (generated in well under a second), SHA-256, valid 20 years.
static bool tlsGenerate(String& crtPem, String& keyPem) {
  mbedtls_entropy_context ent;  mbedtls_entropy_init(&ent);
  mbedtls_ctr_drbg_context drbg; mbedtls_ctr_drbg_init(&drbg);
  mbedtls_pk_context key;       mbedtls_pk_init(&key);
  mbedtls_x509write_cert crt;   mbedtls_x509write_crt_init(&crt);
  unsigned char* buf = (unsigned char*)malloc(2048);
  bool ok = false;
  do {
    if (!buf) break;
    const char* pers = "knx-ot-bridge";
    if (mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const unsigned char*)pers, strlen(pers)) != 0) break;
    if (mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) break;
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), mbedtls_ctr_drbg_random, &drbg) != 0) break;
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &key);
    String dn = String("CN=") + DEVICE_HOSTNAME + ".local,O=knx-ot-bridge";
    if (mbedtls_x509write_crt_set_subject_name(&crt, dn.c_str()) != 0) break;
    if (mbedtls_x509write_crt_set_issuer_name(&crt, dn.c_str()) != 0) break;
    unsigned char serial[8];
    esp_fill_random(serial, sizeof serial);
    serial[0] = (serial[0] & 0x7F) | 0x01;                       // positive, not zero
#if MBEDTLS_VERSION_NUMBER >= 0x03040000
    if (mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof serial) != 0) break;
#else
    mbedtls_mpi sn; mbedtls_mpi_init(&sn);
    int rs = mbedtls_mpi_read_binary(&sn, serial, sizeof serial);
    if (rs == 0) rs = mbedtls_x509write_crt_set_serial(&crt, &sn);
    mbedtls_mpi_free(&sn);
    if (rs != 0) break;
#endif
    if (mbedtls_x509write_crt_set_validity(&crt, "20240101000000", "20441231235959") != 0) break;
    if (mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1) != 0) break;
    if (mbedtls_x509write_crt_pem(&crt, buf, 2048, mbedtls_ctr_drbg_random, &drbg) != 0) break;
    crtPem = (const char*)buf;
    if (mbedtls_pk_write_key_pem(&key, buf, 2048) != 0) break;
    keyPem = (const char*)buf;
    ok = true;
  } while (0);
  if (buf) { memset(buf, 0, 2048); free(buf); }
  mbedtls_x509write_crt_free(&crt);
  mbedtls_pk_free(&key);
  mbedtls_ctr_drbg_free(&drbg);
  mbedtls_entropy_free(&ent);
  return ok;
}

// Checks a pasted certificate + private key (PEM) and stores them. A restart applies them.
static bool tlsInstallPem(const String& certPem, const String& keyPem, String& err) {
  mbedtls_x509_crt crt; mbedtls_x509_crt_init(&crt);
  mbedtls_pk_context pk; mbedtls_pk_init(&pk);
  bool ok = false;
  do {
    if (certPem.length() < 100 || keyPem.length() < 100) { err = "Paste both the certificate and the private key (PEM)"; break; }
    if (certPem.length() > 7000 || keyPem.length() > 7000) { err = "The certificate or key is too large"; break; }
    if (mbedtls_x509_crt_parse(&crt, (const unsigned char*)certPem.c_str(), certPem.length() + 1) != 0) { err = "The certificate is not valid PEM"; break; }
#if MBEDTLS_VERSION_NUMBER >= 0x03000000
    int rc = mbedtls_pk_parse_key(&pk, (const unsigned char*)keyPem.c_str(), keyPem.length() + 1, nullptr, 0, tlsRng, nullptr);
#else
    int rc = mbedtls_pk_parse_key(&pk, (const unsigned char*)keyPem.c_str(), keyPem.length() + 1, nullptr, 0);
#endif
    if (rc != 0) { err = "The private key is not valid PEM (an unencrypted RSA or EC key is required)"; break; }
#if MBEDTLS_VERSION_NUMBER >= 0x03000000
    rc = mbedtls_pk_check_pair(&crt.pk, &pk, tlsRng, nullptr);
#else
    rc = mbedtls_pk_check_pair(&crt.pk, &pk);
#endif
    if (rc != 0) { err = "The private key does not belong to this certificate"; break; }
    if (!tlsSave(certPem, keyPem)) { err = "Could not store the certificate"; break; }
    ok = true;
  } while (0);
  mbedtls_pk_free(&pk);
  mbedtls_x509_crt_free(&crt);
  return ok;
}

// ---------------------------------------------------------------------------------------------
// Pages
// ---------------------------------------------------------------------------------------------
static const char PAGE_HEAD[] PROGMEM =
  "<!doctype html><html lang=en><head><meta charset=utf-8>"
  "<meta name=viewport content='width=device-width,initial-scale=1'><title>KNX-OpenTherm bridge</title>"
  "<style>body{font-family:system-ui,sans-serif;max-width:720px;margin:0 auto;padding:12px;background:#f4f5f7;color:#222}"
  "h1{font-size:1.3em}h2{font-size:1.05em;margin:18px 0 6px;border-bottom:1px solid #ccc}"
  ".card{background:#fff;border-radius:8px;padding:10px 14px;margin:10px 0;box-shadow:0 1px 3px #0002}"
  "label{display:block;margin:8px 0 2px;font-size:.9em}small{color:#777;display:block}"
  "input[type=text],input[type=password],textarea{width:100%;box-sizing:border-box;padding:6px;border:1px solid #bbb;border-radius:4px}"
  "textarea{font-family:monospace;font-size:.8em}"
  "button{padding:8px 16px;margin:6px 6px 0 0;border:0;border-radius:4px;background:#1769aa;color:#fff;font-size:1em}"
  "button.r{background:#b33}td{padding:2px 10px 2px 0}.err{color:#b00;font-weight:bold}pre{white-space:pre-wrap;word-break:break-all;font-size:.8em}"
  "</style></head><body>"
  "<h1>KNX &harr; OpenTherm bridge</h1>";

static esp_err_t hStatus(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  char b[800];
  int n = snprintf(b, sizeof b,
    "{\"up\":%lu,\"wifi\":%d,\"knx\":%d,\"knxrx\":%lu,\"ctrlVal\":%.1f,\"room\":%.1f,\"roomSet\":%.1f,"
    "\"demand\":%d,\"tset\":%.1f,\"ot\":%d,\"flow\":%.1f,\"ret\":%.1f,\"ch\":%d,\"flame\":%d,\"fault\":%d,"
    "\"ok\":%lu,\"fail\":%lu,\"heap\":%u,\"out\":%.1f,\"shd\":%d,\"sht\":%.1f,\"shp\":%.2f,\"tia\":\"%s\"}",
    (unsigned long)(millis() / 1000), WiFi.RSSI(), connected ? 1 : 0, (unsigned long)knxRxCount,
    isnan(ctrlVal) ? -1.0f : ctrlVal, isnan(roomTemp) ? -99.0f : roomTemp, isnan(roomSet) ? -99.0f : roomSet,
    demand ? 1 : 0, tsetSent(), otLinkUp ? 1 : 0, isnan(boilerTemp) ? -99.0f : boilerTemp, isnan(returnTemp) ? -99.0f : returnTemp,
    chActive ? 1 : 0, flame ? 1 : 0, fault ? 1 : 0,
    (unsigned long)otOk, (unsigned long)otFailTotal, ESP.getFreeHeap(),
    outdoorFresh() ? outdoorTemp : -99.0f, shValid ? (shDemand ? 1 : 0) : -1, shTset, isnan(shPred) ? -99.0f : shPred, connected ? knxIaStr : "-");
  return sendBody(r, "200 OK", "application/json", b, n);
}

static esp_err_t webForm(httpd_req_t* r, const String& errors, Config& c) {
  Field f[NFIELDS];
  int n = cfgFields(c, f);
  String h;
  h.reserve(12000);
  h += FPSTR(PAGE_HEAD);
  if (!isSecure(r)) h += "<div class='card err'>This connection is not encrypted. Do not use a password you use elsewhere.</div>";
  if (errors.length()) h += "<div class='card err'>" + errors + "</div>";
  h += "<div class=card><table>"
       "<tr><td>Uptime</td><td><span id=up></span> s</td></tr>"
       "<tr><td>WiFi</td><td><span id=wifi></span> dBm</td></tr>"
       "<tr><td>KNX tunnel</td><td><span id=knx></span>, address <span id=tia></span> (<span id=knxrx></span> telegrams)</td></tr>"
       "<tr><td>Control value</td><td><span id=ctrlVal></span> %</td></tr>"
       "<tr><td>Room / setpoint</td><td><span id=room></span> / <span id=roomSet></span> &deg;C</td></tr>"
       "<tr><td>Heat demand</td><td><span id=demand></span></td></tr>"
       "<tr><td>Flow requested (TSet)</td><td><span id=tset></span> &deg;C</td></tr>"
       "<tr><td>OpenTherm</td><td><span id=ot></span> (ok <span id=ok></span>, failed <span id=fail></span>)</td></tr>"
       "<tr><td>Flow measured</td><td><span id=flow></span> &deg;C</td></tr>"
       "<tr><td>Return measured</td><td><span id=ret></span> &deg;C</td></tr>"
       "<tr><td>Outdoor temperature</td><td><span id=out></span> &deg;C</td></tr>"
       "<tr><td>Shadow controller: demand / TSet / predicted room</td><td><span id=shd></span> / <span id=sht></span> &deg;C / <span id=shp></span> &deg;C</td></tr>"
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
      case F_PA:    val = paToStr(*(uint16_t*)f[i].p); break;
      default: break;
    }
    if (f[i].t == F_SECRET) {
      h += "<label>"; h += f[i].label; h += "</label><input type=password autocomplete=off name="; h += f[i].key;
      h += " placeholder=\""; h += ((String*)f[i].p)->length() ? "(a key is stored)" : "(none)"; h += "\">";
    } else if (f[i].t == F_BOOL) {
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
       "<h2>HTTPS certificate</h2><div class=card>";
  if (tlsState == TLS_READY) {
    h += "<pre>"; h += esc(tlsInfo); h += "</pre>"
         "<small>Self-signed certificates make the browser show a warning once. Install your own certificate below to avoid that.</small>";
  } else if (!HAVE_HTTPS) {
    h += "<p class=err>This Arduino core has no HTTPS server component, the page is served over plain HTTP.</p>";
  } else {
    h += "<p class=err>HTTPS is not running"; if (tlsProblem.length()) { h += ": "; h += esc(tlsProblem); }
    h += ". Generate a new certificate or install your own.</p>";
  }
  h += "<form method=post action=/cert/regen onsubmit=\"return confirm('Generate a new certificate and restart?')\">"
       "<button class=r>Generate new certificate</button></form>"
       "<form method=post action=/cert/upload><label>Your own certificate (PEM)</label>"
       "<textarea name=cert rows=5 placeholder='-----BEGIN CERTIFICATE-----'></textarea>"
       "<label>Private key (PEM, unencrypted)</label>"
       "<textarea name=key rows=5 placeholder='-----BEGIN PRIVATE KEY-----'></textarea>"
       "<button class=r>Install and restart</button></form></div>"
       "<h2>Alerts</h2><form method=post action=/notify/test><button>Send test alert (Prowl)</button> "
       "<small>Set the API key under Alerts above</small></form>"
       "<h2>Firmware update</h2>"
       "<input type=file id=fw accept=.bin> <button type=button class=r onclick=upl()>Upload and restart</button> <span id=pg></span>"
       "<small>Heating pauses during the update, which can take a minute. Firmware " FW_VERSION " (built " __DATE__ " " __TIME__ ")</small>"
       "<script>function upl(){const f=document.getElementById('fw').files[0],p=document.getElementById('pg');if(!f){p.textContent='choose firmware.bin first';return}"
       "const x=new XMLHttpRequest();x.open('POST','/update');"
       "x.upload.onprogress=e=>{p.textContent=Math.round(e.loaded*100/e.total)+' %'};"
       "x.onload=()=>{if(x.status==200){p.textContent='Update OK, restarting...';setTimeout(()=>location.href='/',15000)}else p.textContent='Failed: '+x.responseText};"
       "x.onerror=()=>{p.textContent='Connection error'};x.send(f)}"
       "function u(){fetch('/status').then(r=>r.json()).then(d=>{"
       "const s=(i,v)=>{const e=document.getElementById(i);if(e)e.textContent=v};"
       "const yn=v=>v?'yes':'no',ok=v=>v?'connected':'NONE';"
       "s('up',d.up);s('wifi',d.wifi);s('knx',ok(d.knx));s('knxrx',d.knxrx);s('tia',d.tia);"
       "s('ctrlVal',d.ctrlVal<0?'-':d.ctrlVal);s('room',d.room<-90?'-':d.room);s('roomSet',d.roomSet<-90?'-':d.roomSet);"
       "s('demand',yn(d.demand));s('tset',d.tset);s('ot',ok(d.ot));s('ok',d.ok);s('fail',d.fail);"
       "s('out',d.out<-90?'-':d.out);s('shd',d.shd<0?'-':yn(d.shd));s('sht',d.shd<0?'-':d.sht);s('shp',d.shp<-90?'-':d.shp);"
       "s('flow',d.flow<-90?'-':d.flow);s('ret',d.ret<-90?'-':d.ret);s('ch',yn(d.ch));s('flame',yn(d.flame));s('fault',yn(d.fault));"
       "}).catch(()=>{})}u();setInterval(u,3000)</script></body></html>";
  return sendHtml(r, "200 OK", h);
}

static esp_err_t restartPage(httpd_req_t* r, const char* msg, int seconds = 12) {
  String b = String("<!doctype html><meta charset=utf-8><meta http-equiv=refresh content='") + seconds + ";url=/'>"
             "<body style='font-family:sans-serif'><h2>" + msg + "</h2><p>Please wait, this page reloads by itself.</p>";
  esp_err_t e = sendHtml(r, "200 OK", b);
  webRestartAt = millis() + 1500;
  return e;
}

// ---------------------------------------------------------------------------------------------
// Handlers
// ---------------------------------------------------------------------------------------------
static esp_err_t hIndex(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  return webForm(r, "", cfg);
}

static esp_err_t hNotFound(httpd_req_t* r, httpd_err_code_t) {
  if (webGate(r)) return ESP_OK;
  return sendText(r, "404 Not Found", "Not found");
}
static esp_err_t hNotFoundSecure(httpd_req_t* r, httpd_err_code_t e) { r->user_ctx = (void*)SECURE; return hNotFound(r, e); }

static esp_err_t hSave(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  FormData form;
  if (!readForm(r, form)) return sendText(r, "400 Bad Request", "Request too large");
  Config t = cfg;
  Field f[NFIELDS];
  int n = cfgFields(t, f);
  String err;
  for (int i = 0; i < n; i++) {
    String a = formGet(form, f[i].key); a.trim();
    String bad = String("<div>Invalid: ") + f[i].label + "</div>";
    switch (f[i].t) {
      case F_STR:
        if (a.length() > f[i].hi) err += bad; else *(String*)f[i].p = a;
        break;
      case F_SECRET:
        if (a == "-") *(String*)f[i].p = "";
        else if (a.length() > f[i].hi || a.indexOf(' ') >= 0) err += bad;
        else if (a.length()) *(String*)f[i].p = a;          // empty = keep the stored key
        break;
      case F_BOOL: *(bool*)f[i].p = formHas(form, f[i].key); break;
      case F_GA: {
        uint16_t g; if (!gaParse(a, g)) err += bad; else *(uint16_t*)f[i].p = g;
        break;
      }
      case F_PA: {
        uint16_t g; if (!paParse(a, g)) err += bad; else *(uint16_t*)f[i].p = g;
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
  if (t.shOutA <= t.shOutB) err += "<div>Heating curve: outdoor temperature A must be higher than B</div>";
  if (t.shFlowA >= t.shFlowB) err += "<div>Heating curve: flow at A must be lower than flow at B</div>";
  if (t.shTsetMin >= t.shTsetMax) err += "<div>Shadow controller: flow minimum must be lower than the maximum</div>";
  if (t.otIn == t.otOut) err += "<div>OT in and out pins must not be equal</div>";
  if (err.length()) return webForm(r, err, t);        // show the entered values; the active config stays unchanged
  cfg = t;
  cfgSave(cfg);
  LOGI("WEB: settings saved, restarting");
  return restartPage(r, "Saved, restarting");
}

static esp_err_t hReboot(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  LOGI("WEB: restart requested");
  return restartPage(r, "Restarting");
}

static esp_err_t hReset(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  cfgErase();
  LOGW("WEB: settings erased, defaults after restart");
  return restartPage(r, "Defaults restored");
}

static esp_err_t hNotifyTest(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  if (prowlEnabled()) notify(0, "Test", "Test alert from the web page. Firmware %s.", FW_VERSION);
  LOGI("WEB: test alert %s", prowlEnabled() ? "queued" : "not sent: no Prowl API key set");
  return sendHtml(r, "200 OK", String("<!doctype html><meta charset=utf-8><meta http-equiv=refresh content='4;url=/'><body style='font-family:sans-serif'><h2>") +
                  (prowlEnabled() ? "Test alert sent, check your phone" : "No Prowl API key set (see Alerts in the settings)") + "</h2>");
}

static esp_err_t hCertRegen(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  tlsErase();
  LOGW("WEB: certificate removed, a new one is generated after the restart");
  return restartPage(r, "Restarting, a new certificate is generated", 15);
}

static esp_err_t hCertUpload(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  FormData form;
  if (!readForm(r, form)) return sendText(r, "400 Bad Request", "Request too large");
  String err;
  if (!tlsInstallPem(formGet(form, "cert"), formGet(form, "key"), err)) {
    LOGW("WEB: certificate upload rejected: %s", err.c_str());
    return webForm(r, "<div>" + esc(err) + "</div>", cfg);
  }
  LOGI("WEB: own certificate installed, restarting");
  return restartPage(r, "Certificate installed, restarting", 15);
}

// Firmware update: the browser sends the raw .bin file as the request body.
static esp_err_t hUpdate(httpd_req_t* r) {
  if (!webAuth(r)) return ESP_OK;
  static volatile bool busy = false;
  size_t total = r->content_len;
  if (total < 100000 || total > 3000000 || busy) return sendText(r, "400 Bad Request", "Not a valid firmware file");
  busy = true;
  LOGI("OTA(web): start, %u bytes", (unsigned)total);
  bool failed = !Update.begin(total);
  if (failed) LOGW("OTA(web): begin failed: %s", Update.errorString());
  static uint8_t buf[1024];
  size_t got = 0;
  int idle = 0;
  while (!failed && got < total) {
    size_t want = total - got < sizeof buf ? total - got : sizeof buf;
    int n = httpd_req_recv(r, (char*)buf, want);
    if (n == HTTPD_SOCK_ERR_TIMEOUT) { if (++idle > 3) { LOGW("OTA(web): upload stalled"); failed = true; } continue; }
    if (n <= 0) { LOGW("OTA(web): connection lost"); failed = true; break; }
    idle = 0;
    if (Update.write(buf, n) != (size_t)n) { LOGW("OTA(web): write failed: %s", Update.errorString()); failed = true; break; }
    got += n;
  }
  bool ok = false;
  if (failed) Update.abort();
  else {
    ok = Update.end(true) && !Update.hasError();
    if (ok) LOGI("OTA(web): done, %u bytes", (unsigned)got); else LOGW("OTA(web): end failed: %s", Update.errorString());
  }
  busy = false;
  if (!ok) return sendText(r, "500 Internal Server Error", "Update failed, the old firmware keeps running. Check that you selected firmware.bin for this board.");
  esp_err_t e = sendText(r, "200 OK", "OK");
  webRestartAt = millis() + 1500;
  return e;
}

// ---------------------------------------------------------------------------------------------
// Servers
// ---------------------------------------------------------------------------------------------
static void addRoutes(httpd_handle_t h, bool secure) {
  struct R { const char* uri; httpd_method_t m; esp_err_t (*fn)(httpd_req_t*); };
  static const R routes[] = {
    {"/", HTTP_GET, hIndex}, {"/status", HTTP_GET, hStatus},
    {"/save", HTTP_POST, hSave}, {"/update", HTTP_POST, hUpdate},
    {"/reboot", HTTP_POST, hReboot}, {"/reset", HTTP_POST, hReset},
    {"/notify/test", HTTP_POST, hNotifyTest},
    {"/cert/regen", HTTP_POST, hCertRegen}, {"/cert/upload", HTTP_POST, hCertUpload},
  };
  for (const R& x : routes) {
    httpd_uri_t u = {};
    u.uri = x.uri; u.method = x.m; u.handler = x.fn; u.user_ctx = secure ? (void*)SECURE : nullptr;
    httpd_register_uri_handler(h, &u);
  }
  httpd_register_err_handler(h, HTTPD_404_NOT_FOUND, secure ? hNotFoundSecure : hNotFound);
}

#if HAVE_HTTPS
static void startHttps() {
  httpd_ssl_config_t c = HTTPD_SSL_CONFIG_DEFAULT();
  c.httpd.max_open_sockets = 3;               // each TLS connection needs about 40 kB of heap
  c.httpd.max_uri_handlers = 16;
  c.httpd.stack_size = 12288;
  c.httpd.ctrl_port = 32770;
  c.httpd.lru_purge_enable = true;
#if ESP_IDF_VERSION_MAJOR >= 5
  c.servercert = (const uint8_t*)tlsCertPem.c_str();
  c.servercert_len = tlsCertPem.length() + 1;
#else
  c.cacert_pem = (const uint8_t*)tlsCertPem.c_str();     // (named "cacert" in IDF 4.x, but it is the server certificate)
  c.cacert_len = tlsCertPem.length() + 1;
#endif
  c.prvtkey_pem = (const uint8_t*)tlsKeyPem.c_str();
  c.prvtkey_len = tlsKeyPem.length() + 1;
  esp_err_t e = httpd_ssl_start(&httpsH, &c);
  if (e == ESP_OK) {
    addRoutes(httpsH, true);
    tlsState = TLS_READY;
    LOGI("WEB: HTTPS up on port 443");
  } else {
    httpsH = nullptr;
    tlsState = TLS_FAILED;
    char pb[40];
    snprintf(pb, sizeof pb, "server start failed (0x%X)", (unsigned)e);
    tlsProblem = pb;
    LOGW("WEB: HTTPS could not start (error 0x%X, certificate or key rejected?), serving plain HTTP. Use 'Generate new certificate' on the page.", (unsigned)e);
  }
}
#endif

void webSetup() {
#if HAVE_HTTPS
  bool https = true;
  if (!tlsLoad()) {
    LOGI("WEB: no certificate yet, generating one (EC P-256)");
    if (tlsGenerate(tlsCertPem, tlsKeyPem) && tlsSave(tlsCertPem, tlsKeyPem)) LOGI("WEB: certificate created and stored");
    else { https = false; tlsState = TLS_FAILED; tlsProblem = "certificate generation failed"; LOGW("WEB: certificate generation failed, serving plain HTTP"); }
  }
  if (https) { tlsDescribe(tlsCertPem); startHttps(); }
#else
  LOGW("WEB: this Arduino core has no esp_https_server, serving plain HTTP");
#endif
  if (MDNS.begin(DEVICE_HOSTNAME)) {
    MDNS.addService("http", "tcp", 80);
    if (httpsH) MDNS.addService("https", "tcp", 443);
  }
  httpd_config_t hc = HTTPD_DEFAULT_CONFIG();
  hc.server_port = 80;
  hc.ctrl_port = 32769;
  hc.max_open_sockets = 4;
  hc.max_uri_handlers = 16;
  hc.stack_size = 10240;
  hc.lru_purge_enable = true;
  if (httpd_start(&httpH, &hc) == ESP_OK) addRoutes(httpH, false);
  else LOGW("WEB: HTTP server could not start on port 80");
  if (WEB_PASS[0] != '\0') LOGI("WEB: login enabled (user admin)");
  else LOGW("WEB: NO password set in secrets.h - page and firmware update are open to the whole LAN");
  if (httpsH) LOGI("WEB: https://%s/  (or https://%s.local/), http:// redirects", WiFi.localIP().toString().c_str(), DEVICE_HOSTNAME);
  else LOGI("WEB: http://%s/  (or http://%s.local/)", WiFi.localIP().toString().c_str(), DEVICE_HOSTNAME);
}

void webLoop() {
  if (webRestartAt && (int32_t)(millis() - webRestartAt) >= 0) { delay(100); ESP.restart(); }
}

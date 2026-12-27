// Push notifications through Prowl (https://www.prowlapp.com).
// The API key is set on the web page (stored in NVS). PROWL_API_KEY in secrets.h is only a fallback for older setups.
// No key = disabled.
// Sending happens in its own task (a TLS connection takes a second or more), so the control loop never waits for it.
#pragma once
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

#ifndef PROWL_API_KEY
#define PROWL_API_KEY ""
#endif

struct Note { char event[48]; char desc[200]; int8_t prio; };
static QueueHandle_t noteQ = nullptr;
static volatile int  noteRes = 0;          // result of the last send, picked up by the main loop for logging
static volatile bool noteResNew = false;
static char noteResText[64];

// A restart reason survives a software restart in RTC memory (not after power loss).
RTC_NOINIT_ATTR static uint32_t rstMagic;
RTC_NOINIT_ATTR static char     rstReason[80];
static const uint32_t RST_MAGIC = 0x4B4E5854;

static String prowlKey() { return cfg.prowlKey.length() ? cfg.prowlKey : String(PROWL_API_KEY); }
static bool prowlEnabled() { return prowlKey().length() > 0; }

static String prowlEnc(const char* s) {
  String o;
  const char* hex = "0123456789ABCDEF";
  for (; *s; s++) {
    unsigned char c = *s;
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') o += (char)c;
    else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
  }
  return o;
}

// Result: 0 = could not connect (worth retrying), 1 = delivered (HTTP 200),
//         2 = request sent but not accepted or no readable answer (NOT retried: a retry could send the message twice)
static int prowlSend(const Note& n) {
  WiFiClientSecure c;
  c.setInsecure();                          // no certificate check: the message holds no secrets, only the API key
  c.setTimeout(8);
  if (!c.connect("api.prowlapp.com", 443)) { snprintf(noteResText, sizeof noteResText, "connect failed"); return 0; }
  String body = String("apikey=") + prowlEnc(prowlKey().c_str()) + "&application=" + prowlEnc(DEVICE_HOSTNAME) +
                "&event=" + prowlEnc(n.event) + "&description=" + prowlEnc(n.desc) + "&priority=" + String((int)n.prio);
  String req = String("POST /publicapi/add HTTP/1.1\r\nHost: api.prowlapp.com\r\nContent-Type: application/x-www-form-urlencoded\r\n"
                      "Connection: close\r\nContent-Length: ") + body.length() + "\r\n\r\n" + body;
  if (c.write((const uint8_t*)req.c_str(), req.length()) != req.length()) { c.stop(); snprintf(noteResText, sizeof noteResText, "write failed"); return 0; }
  // Read the status line ourselves with an explicit deadline (independent of the Stream timeout semantics of the core)
  char line[32]; size_t len = 0;
  uint32_t t0 = millis();
  while (millis() - t0 < 10000 && len < sizeof line - 1) {
    if (c.available()) {
      int ch = c.read();
      if (ch < 0 || ch == '\n') break;
      line[len++] = (char)ch;
    } else if (!c.connected()) break;
    else vTaskDelay(20 / portTICK_PERIOD_MS);
  }
  line[len] = 0;
  c.stop();
  if (strncmp(line, "HTTP/", 5) != 0) { snprintf(noteResText, sizeof noteResText, "no answer read"); return 2; }
  int code = atoi(line + 9);
  snprintf(noteResText, sizeof noteResText, "HTTP %d", code);
  return code == 200 ? 1 : 2;
}

static void notifyTask(void*) {
  Note n;
  for (;;) {
    if (xQueueReceive(noteQ, &n, portMAX_DELAY) != pdTRUE) continue;
    int res = 0;
    for (int t = 0; t < 4 && res == 0; t++) {     // retry only when nothing could be sent (WiFi or internet briefly gone)
      if (WiFi.status() == WL_CONNECTED) res = prowlSend(n);
      else snprintf(noteResText, sizeof noteResText, "no WiFi");
      if (res == 0) vTaskDelay(15000 / portTICK_PERIOD_MS);
    }
    noteRes = res == 1 ? 1 : -1;
    noteResNew = true;
    vTaskDelay(1500 / portTICK_PERIOD_MS);   // stay well below the Prowl rate limit
  }
}

// priority: -2 silent ... 0 normal ... 2 emergency
static void notify(int8_t prio, const char* event, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
static void notify(int8_t prio, const char* event, const char* fmt, ...) {
  if (!prowlEnabled()) return;
  if (!noteQ) {
    noteQ = xQueueCreate(6, sizeof(Note));
    if (!noteQ || xTaskCreate(notifyTask, "prowl", 10240, nullptr, 1, nullptr) != pdPASS) return;
  }
  Note n;
  n.prio = prio;
  strlcpy(n.event, event, sizeof n.event);
  va_list ap; va_start(ap, fmt); vsnprintf(n.desc, sizeof n.desc, fmt, ap); va_end(ap);
  static Note last; static uint32_t lastAt = 0;      // drop an identical message repeated within 30 s
  if (lastAt && millis() - lastAt < 30000 && !strcmp(last.event, n.event) && !strcmp(last.desc, n.desc)) return;
  last = n; lastAt = millis() ? millis() : 1;
  if (xQueueSend(noteQ, &n, 0) != pdTRUE) Serial.println("PROWL: queue full, message dropped");
}


static void restartWithReason(const char* why) {
  rstMagic = RST_MAGIC;
  strlcpy(rstReason, why, sizeof rstReason);
  delay(200);
  ESP.restart();
}

// Reason of the previous restart if it was ours, otherwise a description of the reset cause.
static String bootReason() {
  if (rstMagic == RST_MAGIC) { rstMagic = 0; return String(rstReason); }
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON: return "power on";
    case ESP_RST_SW:      return "software restart (web page or firmware update)";
    case ESP_RST_PANIC:   return "CRASH (panic)";
    case ESP_RST_INT_WDT: case ESP_RST_TASK_WDT: case ESP_RST_WDT: return "WATCHDOG (program hung)";
    case ESP_RST_BROWNOUT: return "BROWN-OUT (supply voltage dropped)";
    default: return "other reset";
  }
}

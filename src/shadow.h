// Outdoor temperature + shadow controller.
// The shadow controller computes what an internal room controller WOULD request (demand and TSet)
// from the room temperature, the setpoint and the outdoor temperature. It only logs and shows these
// values; it never sends anything to the heat pump. Included in main.cpp after the global state.
#pragma once

// ---- outdoor temperature (OpenTherm ID 27 or an optional KNX group address) ----
float    outdoorTemp = NAN;
uint32_t outdoorAt = 0;
bool     otOutdoorUnsupported = false;      // the slave does not provide ID 27

static bool outdoorFresh() {
  return !isnan(outdoorTemp) && millis() - outdoorAt < 90UL * 60000UL;
}

// ---- shadow controller state (read by the web page) ----
bool  shDemand = false;
float shTset = 0.0f;                         // what it would send as TSet (0 = no demand)
float shBase = NAN, shTrim = 0.0f, shPred = NAN, shSlope = NAN;
bool  shValid = false;

static float shIntegral = 0.0f;
static uint32_t shChangeAt = (uint32_t)-3600000;   // so that the minimum times do not block right after boot

// ---- room temperature history for the trend (one sample per 5 min, 2 hours) ----
static const uint8_t SH_N = 24;
static float    shT[SH_N];
static uint32_t shAt[SH_N];
static uint8_t  shCount = 0, shHead = 0;

static void shAddSample(float t) {
  shT[shHead] = t; shAt[shHead] = millis();
  shHead = (shHead + 1) % SH_N;
  if (shCount < SH_N) shCount++;
}

// Least-squares slope (K/h) over the samples of the last 90 minutes; NAN if too little data.
static float shTrend() {
  uint32_t now = millis();
  int n = 0; double sx = 0, sy = 0, sxx = 0, sxy = 0;
  uint32_t oldest = now, newest = 0;
  for (uint8_t k = 0; k < shCount; k++) {
    uint32_t age = now - shAt[k];
    if (age > 90UL * 60000UL) continue;
    double x = -(double)age / 3600000.0;     // hours relative to now
    sx += x; sy += shT[k]; sxx += x * x; sxy += x * shT[k]; n++;
    if (shAt[k] < oldest) oldest = shAt[k];
    if (shAt[k] > newest) newest = shAt[k];
  }
  if (n < 6 || newest - oldest < 30UL * 60000UL) return NAN;
  double den = n * sxx - sx * sx;
  if (fabs(den) < 1e-9) return NAN;
  return (float)((n * sxy - sx * sy) / den);
}

// Heating curve: linear between the two points, clamped outside them.
static float shCurve(float out) {
  float oa = cfg.shOutA, ob = cfg.shOutB, fa = cfg.shFlowA, fb = cfg.shFlowB;
  if (oa <= ob) return (fa + fb) / 2;        // invalid configuration: use the middle
  if (out >= oa) return fa;
  if (out <= ob) return fb;
  return fa + (fb - fa) * (oa - out) / (oa - ob);
}

void shadowStep() {
  static uint32_t lastStep = 0, lastSample = 0, lastLog = 0;
  uint32_t now = millis();
  if (!cfg.shOn || now - lastStep < 30000) return;
  float dtH = lastStep ? (now - lastStep) / 3600000.0f : 0.0f;
  lastStep = now;

  bool roomFresh = !isnan(roomTemp) && now - roomTempAt < (uint32_t)cfg.roomTimeoutMin * 60000UL;
  if (!roomFresh || isnan(roomSet)) {
    if (shValid) LOGW("SHADOW: no fresh room temperature/setpoint, shadow demand off");
    shValid = false; shDemand = false; shTset = 0.0f;
    return;
  }
  if (!lastSample || now - lastSample >= 300000UL) { lastSample = now; shAddSample(roomTemp); }

  float err = roomSet - roomTemp;            // > 0: too cold
  shSlope = shTrend();
  float slope = isnan(shSlope) ? 0.0f : constrain(shSlope, -0.5f, 0.5f);
  shPred = roomTemp + slope * (cfg.shHorizonMin / 60.0f);

  // demand with prediction and minimum on/off times
  bool forceOn = err > 0.5f, forceOff = err < -0.3f;
  bool minOnOk = (now - shChangeAt) >= (uint32_t)cfg.shMinOnMin * 60000UL;
  bool minOffOk = (now - shChangeAt) >= (uint32_t)cfg.shMinOffMin * 60000UL;
  bool prev = shDemand;
  if (!shDemand) {
    if ((shPred < roomSet - cfg.shOnBand && minOffOk) || forceOn) shDemand = true;
  } else {
    if ((shPred >= roomSet - cfg.shOffBand && minOnOk) || forceOff) shDemand = false;
  }
  if (shDemand != prev) {
    shChangeAt = now;
    char tr[16];
    if (isnan(shSlope)) snprintf(tr, sizeof tr, "n/a"); else snprintf(tr, sizeof tr, "%+.2f", shSlope);
    LOGI("SHADOW: demand %s (room %.2f, setpoint %.2f, trend %s K/h, predicted %.2f)",
         shDemand ? "ON" : "OFF", roomTemp, roomSet, tr, shPred);
  }
  shValid = true;

  // flow temperature: heating curve + room trim (P + I, the integral only accumulates while demand is on)
  bool haveOut = outdoorFresh();
  shBase = shCurve(haveOut ? outdoorTemp : (cfg.shOutA + cfg.shOutB) / 2);
  if (shDemand) shIntegral = constrain(shIntegral + cfg.shKiH * err * dtH, -cfg.shTrimMax, cfg.shTrimMax);
  shTrim = constrain(cfg.shKp * err + shIntegral, -cfg.shTrimMax, cfg.shTrimMax);
  shTset = shDemand ? constrain(shBase + shTrim, cfg.shTsetMin, cfg.shTsetMax) : 0.0f;

  if (!lastLog || now - lastLog >= 300000UL) {
    lastLog = now;
    LOGI("SHADOW: out=%s%.1f base=%.1f trim=%+.1f TSet=%.1f demand=%d pred=%.2f | actual: ctrl=%.1f%% demand=%d TSet=%.1f",
         haveOut ? "" : "(none) ", haveOut ? outdoorTemp : 0.0f, shBase, shTrim, shTset, shDemand ? 1 : 0, shPred,
         isnan(ctrlVal) ? -1.0f : ctrlVal, demand ? 1 : 0, tsetSent());
  }
}

// platform/esp32/src/main.cpp
// Lop ket noi phan cung (NGOAI pham vi MISRA). Logic bao ve/dieu khien nam o lib/irr_core.
// Lop nay lam: doc cam bien, loc, tinh VPD, nguong thich nghi, hoc do loi bom,
// dieu khien PWM bom, MQTT, OTA, log. Phan "may trang thai + an toan" do loi C dam nhiem.

#include <Arduino.h>
#include <WiFi.h>
#include <ArduinoOTA.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <Wire.h>
#include <algorithm>
#include <time.h>
#include <esp_timer.h>
#include <freertos/semphr.h>
#include <esp_arduino_version.h>
#include <Adafruit_ADS1X15.h>
#include <Adafruit_INA219.h>
#include <Adafruit_SHT4x.h>
#include <BH1750.h>
#include "irr_ctrl.h"
#include "secrets.h"

// ================= Phan cung =================
constexpr int  PIN_PUMP  = 26;           // -> cong MOSFET qua 220R
constexpr int  PIN_LEVEL = 27;           // phao muc nuoc (noi xuong GND)
constexpr bool USE_LEVEL = false;        // true khi da lap phao
constexpr bool LEVEL_LOW_IS_HIGH = true; // phao ho (HIGH) = het nuoc; dao neu phao nguoc
constexpr int  PIN_SDA = 21;
constexpr int  PIN_SCL = 22;

#if ESP_ARDUINO_VERSION_MAJOR >= 3
  #define PWM_ATTACH()  ledcAttach(PIN_PUMP, 1000, 8)
  #define PWM_WRITE(d)  ledcWrite(PIN_PUMP, d)
#else
  #define PWM_ATTACH()  do { ledcSetup(0, 1000, 8); ledcAttachPin(PIN_PUMP, 0); } while (0)
  #define PWM_WRITE(d)  ledcWrite(0, d)
#endif

Adafruit_ADS1115 ads;
Adafruit_INA219  ina;
Adafruit_SHT4x   sht;
BH1750           luxSensor;
bool okADS = false, okINA = false, okSHT = false, okLUX = false;

// ================= Cau hinh luu NVS =================
struct PCfg {
  uint32_t magic = 0xC0FFEE03;
  float    lowPct = 35.0f, highPct = 60.0f, kVpd = 3.0f;
  uint16_t iNomMa = 300;                 // dong bom dinh muc (cal_pump)
  uint8_t  startH = 5, endH = 9;         // khung gio tuoi uu tien
  uint8_t  maxPulses = 6;
  uint16_t soakS = 90, cooldownS = 600, maxDailySec = 240;
} pc;
struct Cal { int16_t dry = 22000, wet = 10000; } cal[2];
Preferences prefs;

bool validCal(const Cal& points) {
  return points.wet > 1000 && points.wet < 30000 &&
         points.dry > 1000 && points.dry < 30000 &&
         abs(points.dry - points.wet) >= 500;
}

bool validCfg(const PCfg& cfg) {
  return cfg.magic == pc.magic && isfinite(cfg.lowPct) && isfinite(cfg.highPct) &&
         isfinite(cfg.kVpd) && cfg.lowPct >= 5.f && cfg.lowPct <= 90.f &&
         cfg.highPct >= cfg.lowPct + 5.f && cfg.highPct <= 100.f &&
         fabsf(cfg.kVpd) <= 20.f && cfg.iNomMa >= 10 && cfg.iNomMa <= 5000 &&
         cfg.startH < cfg.endH && cfg.endH <= 24 && cfg.maxPulses > 0 &&
         cfg.soakS > 0 && cfg.cooldownS > 0 && cfg.maxDailySec > 0;
}

void loadCfg() {
  if (!prefs.begin("irr", true)) return;
  PCfg c;
  if (prefs.getBytes("cfg", &c, sizeof(c)) == sizeof(c) && validCfg(c)) pc = c;
  Cal saved[2];
  if (prefs.getBytes("cal", saved, sizeof(saved)) == sizeof(saved)) {
    for (int ch = 0; ch < 2; ++ch) {
      if (validCal(saved[ch])) cal[ch] = saved[ch];
    }
  }
  prefs.end();
}
void saveCfg() {
  if (!prefs.begin("irr", false)) return;
  prefs.putBytes("cfg", &pc, sizeof(pc));
  prefs.putBytes("cal", cal, sizeof(cal));
  prefs.end();
}

// ================= Loi dieu khien (C, MISRA) =================
irr_cfg_t g_cfg;
irr_ctx_t g_ctx;
irr_out_t g_out = {IRR_ST_IDLE, IRR_FAULT_NONE, false};
const char* ST_NAME[]    = {"IDLE", "PULSE", "SOAK", "COOLDOWN", "FAULT"};
const char* FAULT_NAME[] = {"none", "soil_sensor", "dry_run", "stall", "config", "internal"};

float   gain = 0.5f;          // %am tang tren moi giay bom (tu hoc)
float   effLowNow = 35.0f;
bool    manualReq = false;
bool    calibrationRequested = false;
bool    calibrating = false;
uint32_t budgetDay = 0;
bool    budgetWritable = false;
uint32_t usedBeforePulse = 0;
uint32_t reservedThrough = 0;
bool    outputStarted = false;

// ================= Du lieu do =================
struct Soil { float pct[2] = {0, 0}; bool good[2] = {false, false};
              float avg = NAN; bool ok = false; bool disagree = false;
              uint8_t mask = 0; } soil;
struct Env  { float t = NAN, rh = NAN, lux = NAN, vpd = 1.0f; bool ok = false; } env;
int16_t rawLast[2] = {0, 0};
bool filterReady[2] = {false, false};
float lastPumpCurrentMa = NAN;

int16_t readAdsMedian(uint8_t ch) {
  constexpr uint16_t mux[] = {ADS1X15_REG_CONFIG_MUX_SINGLE_0, ADS1X15_REG_CONFIG_MUX_SINGLE_1};
  int16_t v[5];
  for (int i = 0; i < 5; ++i) {
    ads.startADCReading(mux[ch], false);
    const uint32_t started = millis();
    while (!ads.conversionComplete()) {
      if (millis() - started >= 25U) return 0;
      delay(1);
    }
    v[i] = ads.getLastConversionResults();
  }
  std::sort(v, v + 5);
  return v[2];
}

void readSoil() {
  float sum = 0; int n = 0;
  soil.mask = 0;
  for (int c = 0; c < 2; c++) {
    int16_t r = okADS ? readAdsMedian(c) : 0;
    rawLast[c] = r;
    bool good = okADS && r > 1000 && r < 30000 && validCal(cal[c]);
    soil.good[c] = good;
    if (!good) { filterReady[c] = false; continue; }
    float p = (float)(r - cal[c].dry) / (float)(cal[c].wet - cal[c].dry) * 100.f;
    p = constrain(p, 0.f, 100.f);
    soil.pct[c] = filterReady[c] ? 0.3f * p + 0.7f * soil.pct[c] : p;
    filterReady[c] = true;
    soil.mask |= static_cast<uint8_t>(1U << c);
    sum += soil.pct[c]; n++;
  }
  soil.disagree = (n == 2 && fabsf(soil.pct[0] - soil.pct[1]) > 25.f);
  soil.ok = n > 0 && !soil.disagree;
  soil.avg = soil.ok ? sum / n : NAN;
}

void readEnv() {
  env.ok = false;
  if (okSHT) {
    sensors_event_t h, t;
    if (sht.getEvent(&h, &t)) {
      env.t = t.temperature; env.rh = h.relative_humidity;
      const float es = 0.6108f * expf(17.27f * env.t / (env.t + 237.3f)); // kPa
      env.vpd = es * (1.f - env.rh / 100.f);
      env.ok = isfinite(env.vpd) && env.rh >= 0.f && env.rh <= 100.f;
    }
  }
  if (okLUX) env.lux = luxSensor.readLightLevel();
}

bool levelLow() {
  return USE_LEVEL && ((digitalRead(PIN_LEVEL) == HIGH) == LEVEL_LOW_IS_HIGH);
}

// ================= Bom (PWM khoi dong mem) =================
SemaphoreHandle_t pumpLock;
esp_timer_handle_t pumpTimer;
int64_t pumpStartedUs = 0, pumpDeadlineUs = 0;
uint32_t pumpElapsedMs = 0;
bool pumpOn = false;

// Caller holds pumpLock. The ESP timer callback runs in its own task.
void stopPumpLocked(int64_t now) {
  if (!pumpOn) return;
  PWM_WRITE(0);
  pumpElapsedMs = static_cast<uint32_t>((now - pumpStartedUs + 999) / 1000);
  pumpOn = false;
  esp_timer_stop(pumpTimer);
}

void pumpDeadline(void*) {
  xSemaphoreTake(pumpLock, portMAX_DELAY);
  const int64_t now = esp_timer_get_time();
  if (now >= pumpDeadlineUs) stopPumpLocked(now);
  xSemaphoreGive(pumpLock);
}

bool initPumpTimer() {
  pumpLock = xSemaphoreCreateMutex();
  if (!pumpLock) return false;
  esp_timer_create_args_t args = {};
  args.callback = pumpDeadline;
  args.name = "pump_limit";
  return esp_timer_create(&args, &pumpTimer) == ESP_OK;
}

bool startPump(uint32_t limitMs) {
  if (!pumpTimer || !limitMs || levelLow()) return false;
  xSemaphoreTake(pumpLock, portMAX_DELAY);
  pumpElapsedMs = 0;
  pumpStartedUs = esp_timer_get_time();
  const uint64_t limitUs = static_cast<uint64_t>(limitMs) * 1000U;
  pumpDeadlineUs = pumpStartedUs + static_cast<int64_t>(limitUs);
  pumpOn = esp_timer_start_once(pumpTimer, limitUs) == ESP_OK;
  if (pumpOn) PWM_WRITE(100);
  const bool started = pumpOn;
  xSemaphoreGive(pumpLock);
  return started;
}

struct PumpReading { bool on; uint32_t elapsed; };

PumpReading servicePump(bool stop = false) {
  if (!pumpTimer) return {false, 0};
  xSemaphoreTake(pumpLock, portMAX_DELAY);
  const int64_t now = esp_timer_get_time();
  if (stop || now >= pumpDeadlineUs) stopPumpLocked(now);
  if (pumpOn) {
    const uint32_t elapsed = static_cast<uint32_t>((now - pumpStartedUs) / 1000);
    const uint8_t duty = elapsed < 1000U ? (100U + 155U * elapsed / 1000U) : 255U;
    PWM_WRITE(duty);
  }
  const PumpReading reading = {pumpOn, pumpElapsedMs};
  xSemaphoreGive(pumpLock);
  return reading;
}

// ================= Tham so thich nghi (tinh o lop nay, dua vao loi qua g_cfg) =================
float effLow() {
  const float v = env.ok ? env.vpd : 1.0f;
  return constrain(pc.lowPct + pc.kVpd * (v - 1.0f), pc.lowPct - 8.f, pc.lowPct + 8.f);
}

bool localClock(struct tm& local) {
  const time_t now = time(nullptr);
  return localtime_r(&now, &local) && local.tm_year >= 120;
}

void applyCoreCfg(float lowPct, float pulseSec) {
  long hi = constrain(lroundf(pc.highPct * 10.f), 100L, 1000L);
  long lo = constrain(lroundf(lowPct * 10.f), 0L, hi - 50L);
  g_cfg.low_x10         = (uint16_t)lo;
  g_cfg.high_x10        = (uint16_t)hi;
  g_cfg.pulse_ms        = (uint32_t)(pulseSec * 1000.f);
  g_cfg.soak_ms         = (uint32_t)pc.soakS * 1000U;
  g_cfg.cooldown_ms     = (uint32_t)pc.cooldownS * 1000U;
  g_cfg.daily_budget_ms = (uint32_t)pc.maxDailySec * 1000U;
  g_cfg.i_nom_ma        = pc.iNomMa;
  g_cfg.max_pulses      = pc.maxPulses;
}

void loadBudget() {
  if (!prefs.begin("irr", false)) return;
  const uint64_t saved = prefs.isKey("budget") ? prefs.getULong64("budget", UINT64_MAX) : 0;
  prefs.end();
  if (saved == UINT64_MAX) return;
  budgetDay = static_cast<uint32_t>(saved >> 32);
  g_ctx.pumped_today_ms = static_cast<uint32_t>(saved);
  budgetWritable = true;
}

bool saveBudget(uint32_t day, uint32_t used) {
  if (!budgetWritable || !prefs.begin("irr", false)) {
    budgetWritable = false;
    return false;
  }
  const uint64_t record = (static_cast<uint64_t>(day) << 32) | used;
  budgetWritable = prefs.putULong64("budget", record) == sizeof(record);
  prefs.end();
  return budgetWritable;
}

void rolloverDay(uint32_t day) {
  if (day <= budgetDay || g_ctx.state == IRR_ST_PULSE) return;
  // First sync assigns undated usage to today. Clock rollback never refills.
  const uint32_t used = budgetDay == 0 ? g_ctx.pumped_today_ms : 0;
  if (saveBudget(day, used)) {
    budgetDay = day;
    g_ctx.pumped_today_ms = used;
  }
}

void controlTick() {
  const irr_state_t prev = g_ctx.state;
  const bool requestCalibration = calibrationRequested && prev == IRR_ST_IDLE && okINA;
  if (prev != IRR_ST_PULSE) {
    struct tm local;
    const bool hasClock = localClock(local);
    if (hasClock) {
      const uint32_t day = static_cast<uint32_t>(local.tm_year) * 366U +
                           static_cast<uint32_t>(local.tm_yday) + 1U;
      rolloverDay(day);
    }
    effLowNow = effLow();
    const bool inWindow = !hasClock || (local.tm_hour >= pc.startH && local.tm_hour < pc.endH);
    float low = inWindow ? effLowNow : max(0.f, effLowNow - 10.f);
    float need = soil.ok ? max(pc.highPct - soil.avg, 1.0f) : 1.0f;
    float pulseSec = requestCalibration ? 3.f : constrain(need / gain, 2.0f, 8.0f);
    applyCoreCfg(low, pulseSec);
  }

  static float pctAtStart = 0, pulseSecDone = 0, calibrationSum = 0;
  static uint8_t startProbes = 0;
  static unsigned calibrationSamples = 0;
  if ((prev == IRR_ST_PULSE || prev == IRR_ST_SOAK) && soil.mask != startProbes) {
    startProbes = 0;
  }
  irr_in_t in = {};
  in.soil_ok   = soil.ok;
  in.soil_x10  = soil.ok ? (uint16_t)constrain(lroundf(soil.avg * 10.f), 0L, 1000L) : 0U;
  in.manual_req = manualReq || requestCalibration;
  in.start_inhibited = !pumpTimer || !budgetWritable || !okINA ||
                       (prev != IRR_ST_PULSE && irr_available_pulse_ms(&g_ctx) < 2000U) ||
                       (requestCalibration && irr_available_pulse_ms(&g_ctx) < 3000U);
  if (prev == IRR_ST_PULSE) {
    PumpReading output = servicePump();
    if (outputStarted && output.on && okINA) {
      const float current = ina.getCurrent_mA();
      output = servicePump();
      in.pump_ma_valid = output.on && isfinite(current);
      if (in.pump_ma_valid) {
        lastPumpCurrentMa = current;
        in.pump_ma = static_cast<uint16_t>(lroundf(constrain(current, 0.f, 65000.f)));
        if (calibrating && millis() - g_ctx.t_state_ms >= 1500U) {
          calibrationSum += current;
          ++calibrationSamples;
        }
      } else if (output.on) {
        lastPumpCurrentMa = NAN;
        in.start_inhibited = true;
      }
    }
    in.pulse_stopped = !outputStarted || !output.on;
    in.pulse_elapsed_ms = outputStarted ? output.elapsed : 0;
  }
  in.now_ms = millis();
  in.level_low = levelLow();

  irr_step(&g_ctx, &in, &g_out);
  manualReq = false;
  calibrationRequested = false;

  if (prev == IRR_ST_PULSE && !g_out.pump_on) {
    const PumpReading output = servicePump(true);
    const uint32_t elapsed = outputStarted ? output.elapsed : 0;
    g_ctx.pumped_today_ms = usedBeforePulse + elapsed;
    if (g_ctx.pumped_today_ms != reservedThrough) saveBudget(budgetDay, g_ctx.pumped_today_ms);
    if (calibrating && g_out.state == IRR_ST_SOAK && calibrationSamples >= 3) {
      const float average = calibrationSum / calibrationSamples;
      if (average >= 10.f && average <= 5000.f) {
        pc.iNomMa = static_cast<uint16_t>(lroundf(average));
        saveCfg();
      }
    }
    pulseSecDone = !calibrating && g_out.state == IRR_ST_SOAK ? elapsed / 1000.f : 0.f;
    calibrating = false;
    outputStarted = false;
  }

  if (prev == IRR_ST_SOAK && g_out.state != IRR_ST_SOAK) {
    if (soil.ok && soil.mask == startProbes && pulseSecDone >= 1.f &&
        g_out.state != IRR_ST_FAULT && !in.level_low) {
      const float observed = (soil.avg - pctAtStart) / pulseSecDone;
      if (observed > 0.05f && observed <= 5.f) gain = 0.7f * gain + 0.3f * observed;
    }
    pulseSecDone = 0;
  }

  if (prev != IRR_ST_PULSE && g_out.pump_on) {
    const uint32_t limit = irr_available_pulse_ms(&g_ctx);
    usedBeforePulse = g_ctx.pumped_today_ms;
    pctAtStart = soil.avg;
    startProbes = soil.mask;
    calibrating = requestCalibration;
    calibrationSamples = 0;
    calibrationSum = 0;
    // Reserve before switching on so a reboot cannot give this pulse back.
    reservedThrough = usedBeforePulse + limit;
    outputStarted = saveBudget(budgetDay, reservedThrough) && startPump(limit);
    if (outputStarted) g_ctx.t_state_ms = millis();
    else {
      in.start_inhibited = true;
      in.pulse_stopped = true;
      in.pulse_elapsed_ms = 0;
      irr_step(&g_ctx, &in, &g_out);
      saveBudget(budgetDay, usedBeforePulse);
      calibrating = false;
    }
  }
}

// ================= Mang =================
WiFiClient wifi; PubSubClient mqtt(wifi);
String tTele = String("irr/") + DEVICE_ID + "/telemetry";
String tStat = String("irr/") + DEVICE_ID + "/status";
String tCmd  = String("irr/") + DEVICE_ID + "/cmd";
uint32_t tMqtt = 0;

void onMqtt(char*, byte* p, unsigned int n) {
  JsonDocument d;
  if (deserializeJson(d, p, n)) return;
  const char* c = d["cmd"] | "";
  if (!strcmp(c, "water")) {
    if (g_ctx.state == IRR_ST_IDLE) manualReq = true;
  } else if (!strcmp(c, "clear")) {
    irr_clear_fault(&g_ctx, millis());
  } else if (!strcmp(c, "cal_pump")) {
    calibrationRequested = g_ctx.state == IRR_ST_IDLE;
  } else if (!strcmp(c, "cal")) {
    const int ch = d["ch"] | -1;
    const char* point = d["point"] | "";
    if (ch < 0 || ch >= 2 || !soil.good[ch]) return;
    Cal candidate = cal[ch];
    if (!strcmp(point, "dry")) candidate.dry = rawLast[ch];
    else if (!strcmp(point, "wet")) candidate.wet = rawLast[ch];
    else return;
    if (!validCal(candidate)) return;
    cal[ch] = candidate;
    filterReady[ch] = false;
    readSoil();
    saveCfg();
  } else if (!strcmp(c, "set")) {
    PCfg candidate = pc;
    if (d["low"].is<float>()) candidate.lowPct = d["low"];
    if (d["high"].is<float>()) candidate.highPct = d["high"];
    if (d["kvpd"].is<float>()) candidate.kVpd = d["kvpd"];
    if (validCfg(candidate)) {
      pc = candidate;
      saveCfg();
    }
  }
}

void mqttLoop() {
  if (WiFi.status() != WL_CONNECTED) return;
  if (!mqtt.connected()) {
    if (millis() - tMqtt < 5000) return;
    tMqtt = millis();
    if (mqtt.connect(DEVICE_ID, nullptr, nullptr, tStat.c_str(), 1, true, "offline")) {
      mqtt.publish(tStat.c_str(), "online", true);
      mqtt.subscribe(tCmd.c_str());
    }
    return;
  }
  mqtt.loop();
}

void publishTelemetry() {
  if (!mqtt.connected()) return;
  JsonDocument d;
  d["state"] = ST_NAME[g_out.state];
  if (soil.ok) d["soil"] = soil.avg;
  if (soil.good[0]) d["soil1"] = soil.pct[0];
  if (soil.good[1]) d["soil2"] = soil.pct[1];
  d["disagree"] = soil.disagree;
  if (env.ok) { d["t"] = env.t; d["rh"] = env.rh; d["vpd"] = env.vpd; }
  if (okLUX && !isnan(env.lux)) d["lux"] = env.lux;
  d["lowEff"] = effLowNow; d["gain"] = gain;
  d["pumpSec"] = g_ctx.pumped_today_ms / 1000.f; d["pulses"] = g_ctx.pulses;
  d["budgetStoreOk"] = budgetWritable;
  d["pumpTimerOk"] = pumpTimer != nullptr;
  d["currentSensorOk"] = okINA;
  if (okINA) {
    const float current = ina.getCurrent_mA();
    if (isfinite(current)) d["i_mA"] = current;
  }
  if (isfinite(lastPumpCurrentMa)) d["lastPulse_mA"] = lastPumpCurrentMa;
  if (g_out.state == IRR_ST_FAULT) d["fault"] = FAULT_NAME[g_out.fault];
  char buf[512]; serializeJson(d, buf, sizeof(buf));
  mqtt.publish(tTele.c_str(), buf);
}

// ================= Log vao LittleFS =================
void logRow() {
  File f = LittleFS.open("/log.csv", "a");
  if (!f) return;
  f.printf("%lu,%ld,%.1f,%.1f,%.1f,%.1f,%.2f,%s,%.0f\n",
           millis() / 1000, (long)time(nullptr), soil.avg, env.t, env.rh,
           env.lux, gain, ST_NAME[g_out.state], g_ctx.pumped_today_ms / 1000.f);
  size_t sz = f.size(); f.close();
  if (sz > 300000) {
    LittleFS.remove("/log.old.csv");
    LittleFS.rename("/log.csv", "/log.old.csv");
  }
}

// ================= setup / loop =================
void setup() {
  PWM_ATTACH(); PWM_WRITE(0);                   // tat bom ngay tu dau
  if (USE_LEVEL) pinMode(PIN_LEVEL, INPUT_PULLUP);
  Serial.begin(115200);
  if (!initPumpTimer()) Serial.println("Pump timer unavailable; watering disabled");
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setTimeOut(25);
  loadCfg();
  LittleFS.begin(true);

  okADS = ads.begin(0x48);
  if (okADS) { ads.setGain(GAIN_ONE); ads.setDataRate(RATE_ADS1115_128SPS); }
  okINA = ina.begin();
  okSHT = sht.begin(); if (okSHT) sht.setPrecision(SHT4X_HIGH_PRECISION);
  okLUX = luxSensor.begin(BH1750::CONTINUOUS_HIGH_RES_MODE);
  Serial.printf("# ADS=%d INA=%d SHT=%d BH1750=%d\n", okADS, okINA, okSHT, okLUX);

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  configTzTime("ICT-7", "pool.ntp.org", "time.google.com");

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(512);
  mqtt.setSocketTimeout(1);
  mqtt.setCallback(onMqtt);

  ArduinoOTA.setHostname(DEVICE_ID);
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.begin();

  readSoil(); readEnv();
  applyCoreCfg(pc.lowPct, 4.0f);
  irr_init(&g_ctx, &g_cfg, millis());
  loadBudget();
  Serial.printf("# core state=%s fault=%s\n", ST_NAME[g_ctx.state], FAULT_NAME[g_ctx.fault]);
}

void loop() {
  static uint32_t tControl = 0, tSoil = 0, tEnv = 0, tPublish = 0, tLog = 0;
  const uint32_t now = millis();
  servicePump(levelLow());
  if (now - tSoil >= 1000U) { tSoil = now; readSoil(); }
  if (now - tControl >= 100U) { tControl = now; controlTick(); }
  // Keep potentially blocking network and filesystem calls outside pulses.
  if (g_ctx.state != IRR_ST_PULSE) {
    ArduinoOTA.handle();
    mqttLoop();
    if (now - tEnv >= 5000U) { tEnv = now; readEnv(); }
    if (now - tPublish >= 10000U) { tPublish = now; publishTelemetry(); }
    if (now - tLog >= 60000U) { tLog = now; logRow(); }
  }
  delay(1);
}

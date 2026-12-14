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

void loadCfg() {
  prefs.begin("irr", true);
  PCfg c;
  if (prefs.getBytes("cfg", &c, sizeof(c)) == sizeof(c) && c.magic == pc.magic) pc = c;
  prefs.getBytes("cal", cal, sizeof(cal));
  prefs.end();
}
void saveCfg() {
  prefs.begin("irr", false);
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
int     lastYday = -1;
float   pumpSecApprox = 0;    // chi de hien thi

// ================= Du lieu do =================
struct Soil { float pct[2] = {0, 0}; bool good[2] = {false, false};
              float avg = NAN; bool ok = false; bool disagree = false; } soil;
struct Env  { float t = NAN, rh = NAN, lux = NAN, vpd = 1.0f; bool ok = false; } env;
int16_t rawLast[2] = {0, 0};

int16_t readAdsMedian(uint8_t ch) {
  int16_t v[5];
  for (int i = 0; i < 5; i++) v[i] = ads.readADC_SingleEnded(ch);
  std::sort(v, v + 5);
  return v[2];
}

void readSoil() {
  static bool init[2] = {false, false};
  float sum = 0; int n = 0;
  for (int c = 0; c < 2; c++) {
    int16_t r = okADS ? readAdsMedian(c) : 0;
    rawLast[c] = r;
    bool good = okADS && r > 1000 && r < 30000;   // dut day hoac cham nguon
    soil.good[c] = good;
    if (!good) continue;
    float p = (float)(r - cal[c].dry) / (float)(cal[c].wet - cal[c].dry) * 100.f;
    p = constrain(p, 0.f, 100.f);
    soil.pct[c] = init[c] ? 0.3f * p + 0.7f * soil.pct[c] : p;   // EMA
    init[c] = true;
    sum += soil.pct[c]; n++;
  }
  soil.ok = n > 0;
  soil.avg = n ? sum / n : NAN;
  soil.disagree = (n == 2 && fabsf(soil.pct[0] - soil.pct[1]) > 25.f);
}

void readEnv() {
  env.ok = false;
  if (okSHT) {
    sensors_event_t h, t;
    sht.getEvent(&h, &t);
    env.t = t.temperature; env.rh = h.relative_humidity;
    float es = 0.6108f * expf(17.27f * env.t / (env.t + 237.3f));   // kPa
    env.vpd = es * (1.f - env.rh / 100.f);
    env.ok = true;
  }
  if (okLUX) env.lux = luxSensor.readLightLevel();
}

bool levelLow() {
  return USE_LEVEL && ((digitalRead(PIN_LEVEL) == HIGH) == LEVEL_LOW_IS_HIGH);
}

// ================= Bom (PWM khoi dong mem) =================
bool pumpCmd = false, pumpWasOn = false;
uint32_t tPumpOn = 0;

void pumpService(uint32_t now) {      // goi moi vong loop() de khoi dong bom muot
  if (pumpCmd) {
    if (!pumpWasOn) { tPumpOn = now; pumpWasOn = true; }
    uint32_t dt = now - tPumpOn;
    uint8_t duty = (dt < 1000U) ? (uint8_t)(100U + (155U * dt) / 1000U) : 255U;
    PWM_WRITE(duty);
  } else {
    PWM_WRITE(0);
    pumpWasOn = false;
  }
}

// ================= Tham so thich nghi (tinh o lop nay, dua vao loi qua g_cfg) =================
float effLow() {
  const float v = env.ok ? env.vpd : 1.0f;
  return constrain(pc.lowPct + pc.kVpd * (v - 1.0f), pc.lowPct - 8.f, pc.lowPct + 8.f);
}

bool inWindowNow() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return true;           // chua co NTP thi khong chan
  return (t.tm_hour >= pc.startH && t.tm_hour < pc.endH);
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

void rolloverDay() {
  struct tm t;
  if (getLocalTime(&t, 0) && t.tm_yday != lastYday) {
    lastYday = t.tm_yday;
    irr_new_day(&g_ctx);
    pumpSecApprox = 0;
  }
}

void controlTick() {
  const uint32_t now = millis();
  rolloverDay();

  // 1) Cap nhat tham so thich nghi (khong doi tham so giua luc dang bom)
  if (g_ctx.state != IRR_ST_PULSE) {
    effLowNow = effLow();
    float low = inWindowNow() ? effLowNow : max(0.f, effLowNow - 10.f);  // ngoai khung gio: chi tuoi khi rat kho
    float need = soil.ok ? max(pc.highPct - soil.avg, 1.0f) : 1.0f;
    float pulseSec = constrain(need / gain, 2.0f, 8.0f);
    applyCoreCfg(low, pulseSec);
  }

  // 2) Dau vao cho loi
  irr_in_t in = {};
  in.now_ms    = now;
  in.soil_ok   = soil.ok;
  in.soil_x10  = soil.ok ? (uint16_t)constrain(lroundf(soil.avg * 10.f), 0L, 1000L) : 0U;
  in.level_low = levelLow();
  in.manual_req = manualReq;
  if (g_ctx.state == IRR_ST_PULSE && okINA) {
    in.pump_ma = (uint16_t)constrain(lroundf(ina.getCurrent_mA()), 0L, 65000L);
    in.pump_ma_valid = true;
  }

  // 3) Chay loi
  static irr_state_t prev = IRR_ST_IDLE;
  static float pctAtStart = 0, pulseSecDone = 0;
  irr_step(&g_ctx, &in, &g_out);
  manualReq = false;                               // lenh thu cong chi co hieu luc mot lan

  // 4) Hoc do loi bom sau moi xung (chi khi xung chay tron ven va khong loi)
  if (g_out.state != prev) {
    if (prev == IRR_ST_PULSE && g_out.state == IRR_ST_SOAK) {
      pulseSecDone = (float)g_cfg.pulse_ms / 1000.f;
      pumpSecApprox += pulseSecDone;
    }
    if (prev == IRR_ST_SOAK) {
      if (soil.ok && pulseSecDone >= 1.f && g_out.state != IRR_ST_FAULT) {
        float g = (soil.avg - pctAtStart) / pulseSecDone;
        if (g > 0.05f) gain = 0.7f * gain + 0.3f * g;
      }
      pulseSecDone = 0;
    }
    if (g_out.state == IRR_ST_PULSE) pctAtStart = soil.ok ? soil.avg : 0.f;
    prev = g_out.state;
  }

  pumpCmd = g_out.pump_on;
}

// ================= Mang =================
WiFiClient wifi; PubSubClient mqtt(wifi);
String tTele = String("irr/") + DEVICE_ID + "/telemetry";
String tStat = String("irr/") + DEVICE_ID + "/status";
String tCmd  = String("irr/") + DEVICE_ID + "/cmd";
uint32_t tMqtt = 0;

void calPump() {                          // BOM PHAI DANG TRONG NUOC
  if (g_ctx.state != IRR_ST_IDLE || !okINA) return;
  PWM_WRITE(255); delay(1500);
  float s = 0; for (int i = 0; i < 10; i++) { s += ina.getCurrent_mA(); delay(100); }
  PWM_WRITE(0);
  pc.iNomMa = (uint16_t)constrain(lroundf(s / 10.f), 10L, 5000L);
  saveCfg();
}

void onMqtt(char*, byte* p, unsigned int n) {
  JsonDocument d;
  if (deserializeJson(d, p, n)) return;
  const char* c = d["cmd"] | "";
  if (!strcmp(c, "water")) {
    if (g_ctx.state == IRR_ST_IDLE) manualReq = true;
  } else if (!strcmp(c, "clear")) {
    irr_clear_fault(&g_ctx, millis());
  } else if (!strcmp(c, "cal_pump")) {
    calPump();
  } else if (!strcmp(c, "cal")) {            // {"cmd":"cal","ch":0,"point":"dry"}
    int ch = d["ch"] | 0; const char* pt = d["point"] | "";
    if (ch >= 0 && ch < 2) {
      if (!strcmp(pt, "dry")) cal[ch].dry = rawLast[ch];
      if (!strcmp(pt, "wet")) cal[ch].wet = rawLast[ch];
      saveCfg();
    }
  } else if (!strcmp(c, "set")) {            // {"cmd":"set","low":35,"high":60,"kvpd":3}
    if (d["low"].is<float>())  pc.lowPct  = d["low"];
    if (d["high"].is<float>()) pc.highPct = d["high"];
    if (d["kvpd"].is<float>()) pc.kVpd    = d["kvpd"];
    pc.lowPct  = constrain(pc.lowPct, 5.f, 90.f);
    pc.highPct = constrain(pc.highPct, pc.lowPct + 5.f, 100.f);
    saveCfg();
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
  d["pumpSec"] = pumpSecApprox; d["pulses"] = g_ctx.pulses;
  if (okINA) d["i_mA"] = ina.getCurrent_mA();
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
           env.lux, gain, ST_NAME[g_out.state], pumpSecApprox);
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
  Wire.begin(PIN_SDA, PIN_SCL);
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
  mqtt.setCallback(onMqtt);

  ArduinoOTA.setHostname(DEVICE_ID);
  ArduinoOTA.setPassword(OTA_PASS);
  ArduinoOTA.onStart([]() { PWM_WRITE(0); pumpCmd = false; });
  ArduinoOTA.begin();

  readSoil(); readEnv();
  applyCoreCfg(pc.lowPct, 4.0f);
  irr_init(&g_ctx, &g_cfg, millis());
  Serial.printf("# core state=%s fault=%s\n", ST_NAME[g_ctx.state], FAULT_NAME[g_ctx.fault]);
}

void loop() {
  static uint32_t t1 = 0, t5 = 0, t10 = 0, t60 = 0;
  uint32_t now = millis();
  ArduinoOTA.handle();
  mqttLoop();
  pumpService(now);
  if (now - t1  >= 1000)  { t1  = now; readSoil(); controlTick(); }
  if (now - t5  >= 5000)  { t5  = now; readEnv(); }
  if (now - t10 >= 10000) { t10 = now; publishTelemetry(); }
  if (now - t60 >= 60000) { t60 = now; logRow(); }
}

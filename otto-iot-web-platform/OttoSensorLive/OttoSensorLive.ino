/*
  OttoSensorLive — หุ่น Otto ใช้ค่าเซนเซอร์จริงจาก MQTT
  บอร์ด Waveshare ESP32-S3-Touch-LCD-1.9 + ลำโพง MAX98357A (เสียงกด/เสียงเตือน) + servo 6 ตัว

  หน้าหลัก: แถบบนแสดง เวลา · วันที่ · สถานะ WiFi / MQTT · ข้อมูลล่าสุดกี่วินาทีก่อน
            ใต้แถบเป็นหน้า emoji ที่เปลี่ยนตามค่าจริง + หุ่นทำท่าประกอบ
    ปกติ        ตากลมยิ้ม แก้มชมพู          ท่า: ยืดตัวดีใจเบาๆ (ทุก 3 นาที)
    ร้อน        ตาหยีสีส้ม เหงื่อหยด         ท่า: ยกแขนพัดลม
    หนาว        ตาฟ้าเข้ม ตัวสั่น ฟันกระทบ    ท่า: กอดแขน เท้าสั่น
    อากาศแย่    ใส่หน้ากาก (CO2/PM2.5 สูง)   ท่า: ยกแขนปิดหน้า ส่ายตัว
    ยังไม่มีข้อมูล  ตากลมกลอกไปมา มี "..."   ไม่ขยับ (รอข้อมูล)
    (ท่าเตือนเล่นทันทีที่สีหน้าเปลี่ยน แล้วเล่นซ้ำทุก 60 วินาทีถ้ายังไม่หาย)

  แตะ 1 ครั้ง   -> หน้าแสดงค่า 4 ตัว (สีเขียว/ส้ม/แดงตามเกณฑ์) แตะอีกครั้งกลับ
  กดค้าง 1 วิ   -> หุ่นเต้น

  Arduino IDE → Tools:
    Board: ESP32S3 Dev Module · USB CDC On Boot: Enabled · Flash Size: 16MB · PSRAM: OPI PSRAM
    Partition Scheme: Huge APP (3MB No OTA/1MB SPIFFS)
  ไลบรารี: GFX Library for Arduino 1.5.x · ArduinoJson 7.x · PubSubClient   (arduino-esp32 core 3.x)
*/
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <time.h>
#include <ESP_I2S.h>
#include <Arduino_GFX_Library.h>

// ================= WiFi / MQTT =================
#if __has_include("secrets.h")
#include "secrets.h"
#else
const char* WIFI_SSID     = "PPP15";
const char* WIFI_PASSWORD = "ใส่รหัส WiFi ตรงนี้";
#endif
const char* MQTT_HOST  = "test.mosquitto.org";
const int   MQTT_PORT  = 1883;
const char* MQTT_TOPIC = "fibo-iot-ppp15/env/node01/data";   // ต้องตรงกับที่กล่องเซนเซอร์ publish

// ================= ตั้งค่า =================
#define USE_SPEAKER 1
#define USE_SERVO   1
#define DEMO_MODE   0                   // 1 = ใช้ค่าตัวอย่าง (ไว้โชว์ตอนไม่มีกล่องเซนเซอร์)
const uint32_t STALE_MS     = 120000;   // ไม่มีข้อมูลใหม่เกิน 2 นาที = ถือว่าขาดการติดต่อ
const uint32_t REPEAT_MS    = 60000;    // ท่าเตือนเล่นซ้ำทุกกี่ ms ถ้ายังผิดปกติ
const uint32_t HAPPY_MS     = 180000;   // ตอนปกติ ขยับดีใจทุกกี่ ms
const float    VOLUME       = 0.35;     // ความดังเสียงกด 0..1

// ================= เกณฑ์ =================
const float HOT_C   = 33.0;
const float COLD_C  = 20.0;
const float CO2_BAD = 1000.0;  // ppm
const float PM_BAD  = 37.5;    // ug/m3

// ================= ขา =================
#define PIN_SPK_BCLK  16
#define PIN_SPK_LRC   2
#define PIN_SPK_DIN   15
//                        ขาซ้าย ขาขวา เท้าซ้าย เท้าขวา แขนซ้าย แขนขวา
const int SERVO_PIN[6]  = {17,   39,    18,     38,     21,     41};
const int SERVO_HOME[6] = {90,   90,    90,     90,     135,    45};
const int SERVO_DIR[6]  = {1,    1,     1,      1,      -1,     1};   // แขนซ้าย GPIO21 กลับทิศ
#define TOUCH_SWAP_XY  1
#define TOUCH_FLIP_X   0
#define TOUCH_FLIP_Y   1

#define PIN_LCD_SCLK 10
#define PIN_LCD_MOSI 13
#define PIN_LCD_CS   12
#define PIN_LCD_DC   11
#define PIN_LCD_RST   9
#define PIN_LCD_BL   14
#define PIN_TP_SDA   47
#define PIN_TP_SCL   48
#define TP_ADDR    0x15

// ================= ชนิดข้อมูล =================
enum Screen { SC_FACE, SC_SENSOR };
enum Mood   { M_WAIT, M_OK, M_HOT, M_COLD, M_BAD };
struct Pose { int8_t a[6]; uint16_t ms; };
struct Env  { float temp, rh, co2, pm25; };

// ================= จอ =================
Arduino_DataBus *bus = new Arduino_ESP32SPI(PIN_LCD_DC, PIN_LCD_CS, PIN_LCD_SCLK, PIN_LCD_MOSI, GFX_NOT_DEFINED);
Arduino_GFX *panel   = new Arduino_ST7789(bus, PIN_LCD_RST, 1, true, 170, 320, 35, 0, 35, 0);
Arduino_GFX *gfx     = new Arduino_Canvas(320, 170, panel);
const int W = 320, H = 170, BAR = 22;
#define C565(r, g, b) (uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))
const uint16_t COL_BG    = C565(0, 0, 0);
const uint16_t COL_EYE   = C565(150, 225, 255);
const uint16_t COL_COLD  = C565(90, 150, 255);
const uint16_t COL_HOT   = C565(255, 150, 90);
const uint16_t COL_INK   = C565(236, 235, 255);
const uint16_t COL_DIM   = C565(120, 130, 150);
const uint16_t COL_PANEL = C565(18, 28, 40);
const uint16_t COL_PINK  = C565(255, 130, 165);
const uint16_t COL_OK    = C565(80, 220, 130);
const uint16_t COL_WARN  = C565(255, 180, 60);
const uint16_t COL_BADC  = C565(255, 80, 90);
const uint16_t COL_MASK  = C565(230, 240, 250);

// ================= ท่า servo (องศาจากตำแหน่งยืน, + = ยกแขนขึ้น) =================
const Pose MV_HAPPY[] = {{{0, 0, 12, -12, 40, 40}, 200}, {{0, 0, 0, 0, 0, 0}, 200},
                         {{0, 0, 12, -12, 40, 40}, 200}, {{0, 0, 0, 0, 0, 0}, 300}};
const Pose MV_HELLO[] = {{{0, 0, 0, 0, 0, 100}, 350}, {{0, 0, 0, 0, 0, 70}, 200}, {{0, 0, 0, 0, 0, 110}, 200},
                         {{0, 0, 0, 0, 0, 70}, 200}, {{0, 0, 0, 0, 0, 110}, 200}, {{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_FAN[]   = {{{0, 0, 0, 0, 0, 90}, 300},                                   // ยกแขนขวาพัด
                         {{0, 0, 0, 0, 0, 65}, 120}, {{0, 0, 0, 0, 0, 110}, 120}, {{0, 0, 0, 0, 0, 65}, 120},
                         {{0, 0, 0, 0, 0, 110}, 120}, {{0, 0, 0, 0, 0, 65}, 120}, {{0, 0, 0, 0, 0, 110}, 120},
                         {{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_SHIVER[] = {{{0, 0, 0, 0, 25, 25}, 300},                                // กอดแขน + เท้าสั่น
                         {{0, 0, 6, -6, 25, 25}, 70}, {{0, 0, -6, 6, 25, 25}, 70}, {{0, 0, 6, -6, 25, 25}, 70},
                         {{0, 0, -6, 6, 25, 25}, 70}, {{0, 0, 6, -6, 25, 25}, 70}, {{0, 0, -6, 6, 25, 25}, 70},
                         {{0, 0, 6, -6, 25, 25}, 70}, {{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_MASK[]  = {{{0, 0, 0, 0, 120, 120}, 400}, {{0, 0, 0, 0, 120, 120}, 500},  // ปิดหน้า
                         {{15, 15, 0, 0, 120, 120}, 300}, {{-15, -15, 0, 0, 120, 120}, 300},
                         {{15, 15, 0, 0, 120, 120}, 300}, {{0, 0, 0, 0, 0, 0}, 500}};
const Pose MV_DANCE[] = {{{0, 0, 20, 20, 60, 60}, 250}, {{15, 15, 0, 0, 0, 0}, 250}, {{-15, -15, 20, 20, 60, 60}, 250},
                         {{15, 15, 0, 0, 0, 0}, 250}, {{-15, -15, 20, 20, 60, 60}, 250}, {{0, 0, 0, 0, 0, 0}, 400}};
#define MOVE(m) m, (int)(sizeof(m) / sizeof(m[0]))

// ================= สถานะ =================
Screen   screen = SC_FACE;
uint32_t screenAt = 0;
Env      env = {NAN, NAN, NAN, NAN};
uint32_t envAt = 0;                  // millis ที่ได้ข้อมูลล่าสุด (0 = ยังไม่เคย)
Mood     mood = M_WAIT;
uint32_t lastGesture = 0;
I2SClass spk;
WiFiClient net;
PubSubClient mqtt(net);
float curPos[6] = {0}, fromPos[6] = {0};
int   lastWritten[6] = {-999, -999, -999, -999, -999, -999};
const Pose *curMove = nullptr;
int   curLen = 0, curIdx = 0;
uint32_t segStart = 0;

// ================= เสียง =================
const int SR = 16000;
void tone_(float f0, float f1, int ms) {
  if (!USE_SPEAKER) return;
  static int16_t buf[256];
  int n = SR * ms / 1000, k = 0;
  float ph = 0;
  for (int i = 0; i < n; i++) {
    float f = f0 + (f1 - f0) * i / n;
    ph += 2 * PI * f / SR;
    float amp = min(1.0f, min(i / 40.0f, (n - i) / 160.0f));
    buf[k++] = (int16_t)(sinf(ph) * 12000 * VOLUME * amp);
    if (k == 256) { spk.write((uint8_t *)buf, sizeof buf); k = 0; }
  }
  if (k) spk.write((uint8_t *)buf, k * 2);
}
void sndTap()   { tone_(1800, 2200, 22); }
void sndBack()  { tone_(1400, 900, 30); }
void sndAlert() { tone_(880, 880, 110); tone_(0, 0, 40); tone_(1320, 1320, 140); }
void sndHappy() { tone_(1000, 1500, 60); tone_(1500, 2000, 60); }

// ================= servo =================
void writeServo(int i, float deg) {
  if (!USE_SERVO) return;
  int v = constrain((int)lroundf(SERVO_HOME[i] + SERVO_DIR[i] * deg), 0, 180);
  if (v == lastWritten[i]) return;
  uint32_t us = 500 + (uint32_t)v * 1900 / 180;
  ledcWrite(SERVO_PIN[i], us * 16383 / 20000);
  lastWritten[i] = v;
}
void startMove(const Pose *m, int n) {
  curMove = m; curLen = n; curIdx = 0; segStart = millis();
  for (int i = 0; i < 6; i++) fromPos[i] = curPos[i];
}
void updateServos() {
  if (!curMove) return;
  const Pose &p = curMove[curIdx];
  float k = (millis() - segStart) / (float)(p.ms ? p.ms : 1);
  if (k > 1) k = 1;
  float e = k * k * (3 - 2 * k);
  for (int i = 0; i < 6; i++) { curPos[i] = fromPos[i] + (p.a[i] - fromPos[i]) * e; writeServo(i, curPos[i]); }
  if (k >= 1) {
    for (int i = 0; i < 6; i++) fromPos[i] = curPos[i] = p.a[i];
    segStart = millis();
    if (++curIdx >= curLen) curMove = nullptr;
  }
}
void gestureFor(Mood m) {
  switch (m) {
    case M_OK:   startMove(MOVE(MV_HAPPY));  break;
    case M_HOT:  startMove(MOVE(MV_FAN));    break;
    case M_COLD: startMove(MOVE(MV_SHIVER)); break;
    case M_BAD:  startMove(MOVE(MV_MASK));   break;
    default: break;
  }
  lastGesture = millis();
}

// ================= ทัช =================
bool readTouch(int16_t &x, int16_t &y) {
  Wire.beginTransmission(TP_ADDR);
  Wire.write(0x02);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(TP_ADDR, 5) != 5) return false;
  uint8_t n = Wire.read() & 0x0F;
  uint8_t xh = Wire.read(), xl = Wire.read(), yh = Wire.read(), yl = Wire.read();
  if (!n) return false;
  int rx = ((xh & 0x0F) << 8) | xl, ry = ((yh & 0x0F) << 8) | yl;
  int sx = TOUCH_SWAP_XY ? ry : rx, sy = TOUCH_SWAP_XY ? rx : ry;
  if (TOUCH_FLIP_X) sx = W - 1 - sx;
  if (TOUCH_FLIP_Y) sy = H - 1 - sy;
  x = constrain(sx, 0, W - 1); y = constrain(sy, 0, H - 1);
  return true;
}

// ================= WiFi + MQTT =================
uint32_t wifiTryMs = 0, mqttTryMs = 0;
void startWifi() { WiFi.disconnect(true); delay(100); WiFi.begin(WIFI_SSID, WIFI_PASSWORD); wifiTryMs = millis(); }
bool wifiUp() { return WiFi.status() == WL_CONNECTED; }

float pickNum(JsonDocument &d, const char *a, const char *b, const char *c) {
  if (d[a].is<float>()) return d[a].as<float>();
  if (b && d[b].is<float>()) return d[b].as<float>();
  if (c && d[c].is<float>()) return d[c].as<float>();
  return NAN;
}
void onMqtt(char *topic, byte *payload, unsigned int len) {
  JsonDocument d;
  if (deserializeJson(d, payload, len)) { Serial.println("[MQTT] JSON ไม่ถูกต้อง"); return; }
  Env e;
  e.temp = pickNum(d, "temp", "temperature_c", "temperature");
  e.rh   = pickNum(d, "rh", "humidity_pct", "hum");
  e.co2  = pickNum(d, "co2", "co2_ppm", nullptr);
  e.pm25 = pickNum(d, "pm25", "pm25_ug_m3", "pm2_5");
  env = e; envAt = millis();
  Serial.printf("[MQTT] T=%.1f RH=%.0f CO2=%.0f PM2.5=%.1f\n", e.temp, e.rh, e.co2, e.pm25);
}
void netLoop() {
  if (DEMO_MODE) return;
  static bool wasUp = false;
  bool up = wifiUp();
  if (up && !wasUp) Serial.printf("[WiFi] connected %s\n", WiFi.localIP().toString().c_str());
  wasUp = up;
  if (!up) { if (millis() - wifiTryMs > 15000) startWifi(); return; }
  if (!mqtt.connected()) {
    if (millis() - mqttTryMs < 5000) return;
    mqttTryMs = millis();
    String id = "otto-live-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    if (mqtt.connect(id.c_str())) { mqtt.subscribe(MQTT_TOPIC); Serial.printf("[MQTT] connected, sub %s\n", MQTT_TOPIC); }
    else Serial.printf("[MQTT] connect failed rc=%d\n", mqtt.state());
    return;
  }
  mqtt.loop();
}
Env demoEnv(uint32_t t) {
  float s = sinf(t / 1500.0f);
  switch ((t / 10000) % 4) {
    case 0:  return {26.5f + s * 0.3f, 58 + s, 620 + s * 20, 12 + s};
    case 1:  return {34.6f + s * 0.4f, 52 + s, 700 + s * 20, 15 + s};
    case 2:  return {28.0f + s * 0.3f, 65 + s, 1350 + s * 40, 48 + s * 2};
    default: return {18.2f + s * 0.3f, 45 + s, 540 + s * 20, 9 + s};
  }
}
bool fresh() { return envAt && millis() - envAt < STALE_MS; }
Mood moodOf(const Env &e) {
  if (!fresh()) return M_WAIT;
  if ((!isnan(e.co2) && e.co2 > CO2_BAD) || (!isnan(e.pm25) && e.pm25 > PM_BAD)) return M_BAD;
  if (!isnan(e.temp) && e.temp > HOT_C) return M_HOT;
  if (!isnan(e.temp) && e.temp < COLD_C) return M_COLD;
  return M_OK;
}

// ================= หน้า emoji =================
float lookX = 0, lookY = 0, lookTX = 0, lookTY = 0;
uint32_t nextLook = 0, nextBlink = 2500, blinkStart = 0;
const int EL = 104, ER = 216, EY = 88, ER0 = 38;

void updateGaze(uint32_t t) {
  if (t > nextLook) {
    lookTX = random(-100, 101) / 100.0f; lookTY = random(-60, 61) / 100.0f;
    if (random(3) == 0) { lookTX = 0; lookTY = 0; }
    nextLook = t + 1200 + random(2200);
  }
  if (t > nextBlink) { blinkStart = t; nextBlink = t + 2500 + random(3500); }
  lookX += (lookTX - lookX) * 0.2f; lookY += (lookTY - lookY) * 0.2f;
}
float blinkOpen(uint32_t t) {
  uint32_t d = t - blinkStart;
  if (blinkStart == 0 || d > 160) return 1.0f;
  return fabsf(1 - 2 * (d / 160.0f)) * 0.9f + 0.1f;
}
void eye(int cx, int cy, int r, float open, uint16_t c) {
  int ry = (int)(r * open);
  if (ry < 5) gfx->fillRoundRect(cx - r, cy - 4, 2 * r, 8, 4, c);
  else gfx->fillEllipse(cx, cy, r, ry, c);
}
void drawFace(uint32_t t) {
  int ox = (int)(lookX * 14), oy = (int)(lookY * 6);
  float op = blinkOpen(t);
  switch (mood) {
    case M_OK:                                        // ตากลมยิ้ม
      eye(EL + ox, EY + oy, ER0, op, COL_EYE); eye(ER + ox, EY + oy, ER0, op, COL_EYE);
      gfx->fillEllipse(EL, EY + 48, 15, 6, COL_PINK); gfx->fillEllipse(ER, EY + 48, 15, 6, COL_PINK);
      gfx->fillArc(W / 2, EY + 40, 18, 14, 20, 160, COL_EYE);
      break;
    case M_HOT: {                                     // ตาหยี เหงื่อหยด หน้าแดง
      eye(EL, EY + 6, ER0, 0.35f, COL_HOT); eye(ER, EY + 6, ER0, 0.35f, COL_HOT);
      int dy = (t / 14) % 50;
      gfx->fillCircle(ER + 52, EY - 26 + dy, 6, COL_EYE);
      gfx->fillTriangle(ER + 46, EY - 26 + dy, ER + 58, EY - 26 + dy, ER + 52, EY - 40 + dy, COL_EYE);
      gfx->fillEllipse(EL, EY + 46, 18, 7, COL_BADC); gfx->fillEllipse(ER, EY + 46, 18, 7, COL_BADC);
      gfx->fillEllipse(W / 2, EY + 46, 10, 7, COL_HOT);                       // อ้าปากหอบ
      break;
    }
    case M_COLD: {                                    // ตัวสั่น ฟันกระทบ
      int sh = ((t / 40) % 2) ? 3 : -3;
      eye(EL + sh, EY, ER0 - 4, op, COL_COLD); eye(ER + sh, EY, ER0 - 4, op, COL_COLD);
      for (int i = 0; i < 5; i++) gfx->fillRect(128 + i * 13 + sh, EY + 50 + ((i % 2) ? 4 : 0), 9, 4, COL_COLD);
      break;
    }
    case M_BAD:                                       // ใส่หน้ากาก
      eye(EL + ox, EY - 8 + oy, ER0 - 6, op, COL_EYE); eye(ER + ox, EY - 8 + oy, ER0 - 6, op, COL_EYE);
      gfx->fillRoundRect(72, 104, 176, 58, 20, COL_MASK);
      for (int i = 0; i < 3; i++) gfx->drawLine(92, 118 + i * 12, 228, 118 + i * 12, COL_DIM);
      gfx->drawLine(72, 118, 34, 100, COL_MASK); gfx->drawLine(248, 118, 286, 100, COL_MASK);
      break;
    default: {                                        // M_WAIT: ตากลมเหมือนเดิม กลอกไปมา + "..." รอข้อมูล
      eye(EL + ox, EY + oy, ER0, op, COL_EYE); eye(ER + ox, EY + oy, ER0, op, COL_EYE);
      int n = (t / 400) % 4;
      for (int i = 0; i < n; i++) gfx->fillCircle(W / 2 - 16 + i * 16, EY + 50, 4, COL_DIM);
      break;
    }
  }
}

// ================= แถบสถานะด้านบน =================
void drawWifiIcon(int x, int y, bool up, int rssi) {
  int bars = !up ? 0 : rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
  for (int i = 0; i < 4; i++) {
    int h = 4 + i * 3;
    gfx->fillRect(x + i * 5, y + 14 - h, 3, h, i < bars ? COL_OK : C565(50, 55, 65));
  }
  if (!up) { gfx->drawLine(x, y + 2, x + 18, y + 14, COL_BADC); }
}
void drawBar(uint32_t t) {
  gfx->fillRect(0, 0, W, BAR, COL_PANEL);
  struct tm tm;
  gfx->setTextColor(COL_INK);
  if (getLocalTime(&tm, 0)) {
    char hhmm[6], date[16];
    strftime(hhmm, sizeof hhmm, "%H:%M", &tm);
    strftime(date, sizeof date, "%a %d %b", &tm);
    gfx->setTextSize(2); gfx->setCursor(6, 4); gfx->print(hhmm);
    gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(72, 8); gfx->print(date);
  } else {
    gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(6, 8); gfx->print("--:--  syncing time");
  }
  // ด้านขวา: อายุข้อมูล · MQTT · WiFi
  bool up = wifiUp();
  bool mq = mqtt.connected();
  drawWifiIcon(W - 24, 4, up, up ? WiFi.RSSI() : -100);
  gfx->fillCircle(W - 72, 11, 4, mq ? COL_OK : (up ? COL_WARN : COL_BADC));
  gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(W - 64, 8); gfx->print("MQTT");
  gfx->setCursor(W - 128, 8);
  if (DEMO_MODE) gfx->print("DEMO");
  else if (!envAt) gfx->print("no data");
  else {
    uint32_t s = (millis() - envAt) / 1000;
    gfx->setTextColor(fresh() ? COL_DIM : COL_BADC);
    gfx->print((unsigned long)s); gfx->print("s ago");
  }
}

// ================= หน้าแสดงค่า =================
uint16_t levelCol(float v, float warn, float bad) {
  if (isnan(v)) return COL_DIM;
  return v > bad ? COL_BADC : v > warn ? COL_WARN : COL_OK;
}
void tile(int x, int y, const char *label, float v, int dec, const char *unit, uint16_t c) {
  gfx->fillRoundRect(x, y, 150, 62, 10, COL_PANEL);
  gfx->fillRoundRect(x, y, 6, 62, 3, c);
  gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(x + 14, y + 7); gfx->print(label);
  gfx->setTextSize(3); gfx->setTextColor(c); gfx->setCursor(x + 14, y + 24);
  if (isnan(v)) gfx->print("--"); else gfx->print(v, dec);
  gfx->setTextSize(1); gfx->setTextColor(COL_INK); gfx->print(" "); gfx->print(unit);
}
void drawSensor(uint32_t t) {
  bool ok = fresh() || DEMO_MODE;
  float tC = ok ? env.temp : NAN, rh = ok ? env.rh : NAN, co2 = ok ? env.co2 : NAN, pm = ok ? env.pm25 : NAN;
  uint16_t tc = isnan(tC) ? COL_DIM : tC > HOT_C ? COL_BADC : tC < COLD_C ? COL_COLD : COL_OK;
  tile(6, BAR + 6, "TEMPERATURE", tC, 1, "C", tc);
  tile(164, BAR + 6, "HUMIDITY", rh, 0, "%", levelCol(rh, 70, 80));
  tile(6, BAR + 74, "CO2", co2, 0, "ppm", levelCol(co2, 800, CO2_BAD));
  tile(164, BAR + 74, "PM2.5", pm, 1, "ug/m3", levelCol(pm, 25, PM_BAD));
  gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(8, H - 10);
  gfx->print(ok ? "tap to go back" : "waiting for sensor box ...  tap to go back");
}
void render() {
  uint32_t t = millis();
  updateGaze(t);
  gfx->fillScreen(COL_BG);
  drawBar(t);
  if (screen == SC_FACE) drawFace(t); else drawSensor(t);
  gfx->flush();
}

// ================= setup / loop =================
void goScreen(Screen s) { screen = s; screenAt = millis(); }

void setup() {
  Serial.begin(115200);
  pinMode(PIN_LCD_BL, OUTPUT); digitalWrite(PIN_LCD_BL, LOW);
  gfx->begin(); gfx->fillScreen(COL_BG); gfx->flush();
  Wire.begin(PIN_TP_SDA, PIN_TP_SCL);
  randomSeed(esp_random());
  if (USE_SPEAKER) {
    spk.setPins(PIN_SPK_BCLK, PIN_SPK_LRC, PIN_SPK_DIN);
    if (!spk.begin(I2S_MODE_STD, SR, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO)) Serial.println("[SPK] I2S failed");
  }
  if (USE_SERVO) for (int i = 0; i < 6; i++) { ledcAttach(SERVO_PIN[i], 50, 14); writeServo(i, 0); }
  if (!DEMO_MODE) {
    WiFi.mode(WIFI_STA); WiFi.setAutoReconnect(true); startWifi();
    configTzTime("ICT-7", "pool.ntp.org", "time.google.com");
    mqtt.setServer(MQTT_HOST, MQTT_PORT); mqtt.setCallback(onMqtt); mqtt.setBufferSize(512);
  }
  sndTap();
}

void loop() {
  uint32_t now = millis();
  netLoop();
  if (DEMO_MODE) { env = demoEnv(now); envAt = now; }

  // อารมณ์ตามค่าจริง
  static bool greeted = false;
  Mood m = moodOf(env);
  if (m != mood) {
    Serial.printf("[MOOD] %d -> %d\n", mood, m);
    Mood old = mood;
    mood = m;
    if (m == M_BAD || m == M_HOT || m == M_COLD) { sndAlert(); gestureFor(m); }
    else if (m == M_OK) {
      if (!greeted) { greeted = true; sndHappy(); startMove(MOVE(MV_HELLO)); lastGesture = now; }   // ได้ข้อมูลครั้งแรก
      else if (old != M_WAIT) { sndHappy(); gestureFor(M_OK); }                                       // กลับมาปกติ
    }
  } else if (!curMove) {
    if ((m == M_BAD || m == M_HOT || m == M_COLD) && now - lastGesture > REPEAT_MS) gestureFor(m);
    if (m == M_OK && now - lastGesture > HAPPY_MS) gestureFor(M_OK);
  }

  // แตะ = สลับหน้า, กดค้าง 1 วิ = เต้น
  static bool wasDown = false, longDone = false;
  static uint32_t downAt = 0, lastSeen = 0;
  int16_t x, y;
  bool down = readTouch(x, y);
  if (down) lastSeen = now;
  bool held = down || (now - lastSeen < 80);
  if (held && !wasDown) { downAt = now; longDone = false; }
  if (held && !longDone && now - downAt > 1000) {
    longDone = true; sndHappy(); startMove(MOVE(MV_DANCE)); lastGesture = now; goScreen(SC_FACE);
  }
  if (!held && wasDown && !longDone) {                 // ปล่อยนิ้วก่อน 1 วิ = แตะ
    if (screen == SC_FACE) { sndTap(); goScreen(SC_SENSOR); }
    else { sndBack(); goScreen(SC_FACE); }
    Serial.printf("[TOUCH] tap -> screen %d\n", screen);
  }
  wasDown = held;
  if (screen == SC_SENSOR && now - screenAt > 30000) goScreen(SC_FACE);

  updateServos();
  static uint32_t lastFrame = 0;
  if (now - lastFrame >= 40) { lastFrame = now; render(); }
}

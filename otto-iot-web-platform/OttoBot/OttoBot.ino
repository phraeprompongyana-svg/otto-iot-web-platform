/*
  OttoBot — เฟิร์มแวร์รวม: OttoTouchPlay + OttoSensorLive + คำสั่งจากเว็บ + พยากรณ์อากาศ Node-RED
  บอร์ด Waveshare ESP32-S3-Touch-LCD-1.9 + servo 6 ตัว

  หน้าจอ
    หน้าตา      แถบบน: เวลา · วันที่ · อายุข้อมูลเซนเซอร์ · จุด MQTT (S=เซนเซอร์ W=เว็บ) · WiFi
                สีหน้า: จากเว็บ (10 แบบ ค้าง 30 วิ) > เตือนตามค่าเซนเซอร์ (ร้อน/หนาว/อากาศแย่) > ปกติ
    แตะ 1 ครั้ง  -> เมนู 5 ปุ่ม: XO GAME · ROOM · DANCE · WEATHER · FACES
    กดค้าง 1 วิ  -> จั๊กจี้ หัวเราะ

  MQTT
    เว็บ (HiveMQ TLS)   รับ ottobot/cmd (ท่า 13 แบบ + สีหน้า 10 แบบ), ottobot/speech (ใช้แค่สีหน้า), ottobot/control/out, Weather_Forcast, FiboIoT/projectroom1/sensors
                        ส่ง ottobot/face/state, ottobot/status, ottobot/weather/request

  Serial Monitor (115200): พิมพ์ชื่อท่า (walk) หรือชื่อสีหน้า (love) เพื่อทดสอบได้

  Arduino IDE -> Tools: ESP32S3 Dev Module · USB CDC On Boot: Enabled · Flash 16MB · PSRAM: OPI PSRAM
                        Partition: Huge APP (3MB No OTA/1MB SPIFFS)
  ไลบรารี: GFX Library for Arduino · ArduinoJson 7 · PubSubClient   (arduino-esp32 core 3.x)
  ค่า WiFi / รหัส MQTT อยู่ใน secrets.h (คัดลอกจาก secrets.example.h)
*/
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <time.h>
#include <Arduino_GFX_Library.h>

#if !__has_include("secrets.h")
#error "คัดลอก secrets.example.h เป็น secrets.h แล้วกรอกค่า WiFi / MQTT ก่อน"
#endif
#include "secrets.h"


// ================= เปิด/ปิดแต่ละส่วน =================
#define USE_WIFI    1
#define USE_SERVO   1

// ================= MQTT =================

const char *T_CMD     = "ottobot/cmd";               // ท่าทาง + สีหน้า จากเว็บ
const char *T_SPEECH  = "ottobot/speech";            // คำพูดจากเว็บ (หุ่นใช้แค่สีหน้า)
const char *T_CONTROL = "ottobot/control/out";       // คำสั่งควบคุม
const char *T_WEATHER = "Weather_Forcast";           // รายงานอากาศจาก Node-RED
// เซนเซอร์ห้องอยู่คนละ broker กับเว็บ (broker สาธารณะ ไม่มีรหัสผ่าน)
const char *SENSOR_HOST = "test.mosquitto.org";
const int   SENSOR_PORT = 1883;
const char *T_SENSOR  = "FiboIoT/projectroom1/sensors";   // ค่าเซนเซอร์ห้อง
const char *T_WREQ    = "ottobot/weather/request";   // ขอให้ Node-RED รายงานอากาศ
const char *T_FACE    = "ottobot/face/state";        // สีหน้าปัจจุบัน -> เว็บ
const char *T_MSTART  = "ottobot/motion/start";      // มอเตอร์เริ่มขยับแล้ว -> เว็บ / voice client ค่อยพูด
const char *T_STATUS  = "ottobot/status";            // สถานะ -> เว็บ

// ================= เกณฑ์เซนเซอร์ =================
const float    HOT_C     = 33.0;
const float    COLD_C    = 20.0;
const float    CO2_BAD   = 1000.0;   // ppm
const float    PM10_BAD  = 120.0;    // ug/m3
const float    PM_BAD    = 37.5;     // ug/m3
const uint32_t STALE_MS  = 300000;   // ไม่มีข้อมูลใหม่เกิน 5 นาที = ขาดการติดต่อ
const uint32_t REPEAT_MS = 60000;    // ท่าเตือนเล่นซ้ำถ้ายังผิดปกติ
const uint32_t WEB_FACE_MS = 30000;  // สีหน้าจากเว็บค้างนานเท่าไร

// ================= ขา =================
//                        ขาซ้าย ขาขวา เท้าซ้าย เท้าขวา แขนซ้าย แขนขวา
const int SERVO_PIN[6]  = {17,   39,    18,     38,     21,     41};
const int SERVO_HOME[6] = {90,   90,    90,     90,     135,    45};   // มุมตอนยืน (แขนแนบตัว)
const int SERVO_TRIM[6] = {0,    0,     0,      0,      0,      0};
const int SERVO_DIR[6]  = {1,    1,     1,      1,      -1,     1};    // แขนซ้าย GPIO21 กลับทิศ

#define TOUCH_SWAP_XY  1
#define TOUCH_FLIP_X   0
#define TOUCH_FLIP_Y   1

const float MOVE_SPEED = 1.5;    // ความเร็วท่าทาง (1.0 = ปกติ, มากขึ้น = เร็วขึ้น แต่เดินอาจเสียหลัก)
const float XO_MISTAKE = 0.30;   // โอกาสที่หุ่นเดินพลาดในเกม XO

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
enum Screen { SC_EYES, SC_MENU, SC_GAME, SC_ROOM, SC_SHOW, SC_WEATHER, SC_FACES, SC_CLOCK };
// 10 ตัวแรกตรงกับสีหน้าของเว็บ (ลำดับเดียวกับ FACES ใน src/lib/types.ts)
enum Face   { F_NEUTRAL, F_HAPPY, F_SAD, F_ANGRY, F_SURPRISED, F_LOVE, F_SLEEPY, F_CONFUSED, F_WINK, F_COOL,
              F_THINK, F_LAUGH, F_DANCE, F_HOT, F_COLD, F_MASK };
const char *FACE_LABEL[] = {"neutral", "happy", "sad", "angry", "surprised", "love", "sleepy", "confused", "wink", "cool",
                            "think", "laugh", "dance", "hot", "cold", "mask"};
const int WEB_FACES = 10, DEMO_FACES = 16;
enum Mood   { M_WAIT, M_OK, M_HOT, M_COLD, M_BAD };
struct Pose { int8_t a[6]; uint16_t ms; };
struct Gait { int8_t A[6], O[6]; int16_t ph[6]; uint16_t T; float cycles; };
struct Btn  { int x, y, w, h; const char *label; uint16_t col; };
struct Env  { float temp, rh, co2, pm25, pm10; };
struct Weather { float temp, feels, rh, rain, wind, hi, lo, pop; int code; char when[16]; };

// ================= จอ =================
Arduino_DataBus *bus = new Arduino_ESP32SPI(PIN_LCD_DC, PIN_LCD_CS, PIN_LCD_SCLK, PIN_LCD_MOSI, GFX_NOT_DEFINED);
Arduino_GFX *panel   = new Arduino_ST7789(bus, PIN_LCD_RST, 1, true, 170, 320, 35, 0, 35, 0);
Arduino_GFX *gfx     = new Arduino_Canvas(320, 170, panel);
const int W = 320, H = 170, BAR = 22;
#define C565(r, g, b) (uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))
const uint16_t COL_BG    = C565(0, 0, 0);
const uint16_t COL_EYE   = C565(150, 225, 255);
const uint16_t COL_EYE_D = C565(70, 130, 170);
const uint16_t COL_INK   = C565(236, 235, 255);
const uint16_t COL_DIM   = C565(120, 130, 150);
const uint16_t COL_GOLD  = C565(255, 209, 102);
const uint16_t COL_PINK  = C565(255, 130, 165);
const uint16_t COL_BAD   = C565(255, 90, 110);
const uint16_t COL_OK    = C565(80, 220, 130);
const uint16_t COL_WARN  = C565(255, 180, 60);
const uint16_t COL_HOT   = C565(255, 150, 90);
const uint16_t COL_COLD  = C565(90, 150, 255);
const uint16_t COL_MASK  = C565(230, 240, 250);
const uint16_t COL_PANEL = C565(18, 28, 40);
const uint16_t COL_LINE  = C565(50, 70, 95);

// ================= ท่าทางแบบคีย์เฟรม (องศาจากท่ายืน, แขน + = ยกขึ้น) =================
const Pose MV_HOME[]  = {{{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_DANCE[] = {
  {{0, 0, 25, 25, 60, 0}, 250}, {{0, 0, -25, -25, 0, 60}, 250},
  {{0, 0, 25, 25, 60, 0}, 250}, {{0, 0, -25, -25, 0, 60}, 250},
  {{30, -30, 0, 0, 80, 80}, 300}, {{-30, 30, 0, 0, 30, 30}, 300},
  {{30, -30, 0, 0, 80, 80}, 300}, {{-30, 30, 0, 0, 30, 30}, 300},
  {{20, 20, 20, 20, 60, 60}, 300}, {{-20, -20, -20, -20, 0, 0}, 300}, {{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_WIN[]   = {
  {{0, 0, 0, 0, 110, 110}, 300}, {{0, 0, 15, -15, 80, 110}, 200}, {{0, 0, -15, 15, 110, 80}, 200},
  {{0, 0, 15, -15, 80, 110}, 200}, {{0, 0, -15, 15, 110, 80}, 200}, {{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_LOSE[]  = {
  {{0, 0, 15, 15, 20, 20}, 500}, {{12, 12, 15, 15, 20, 20}, 500}, {{-12, -12, 15, 15, 20, 20}, 500},
  {{0, 0, 0, 0, 0, 0}, 600}};
const Pose MV_HAPPY[] = {{{0, 0, 12, -12, 40, 40}, 180}, {{0, 0, 0, 0, 0, 0}, 180},
                         {{0, 0, 12, -12, 40, 40}, 180}, {{0, 0, 0, 0, 0, 0}, 180}};
const Pose MV_WAVE[]  = {{{0, 0, 0, 0, 0, 100}, 350}, {{0, 0, 0, 0, 0, 70}, 200}, {{0, 0, 0, 0, 0, 110}, 200},
                         {{0, 0, 0, 0, 0, 70}, 200}, {{0, 0, 0, 0, 0, 110}, 200}, {{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_THINK[] = {{{0, 0, 0, 0, 0, 60}, 300}, {{0, 0, 0, 0, 0, 0}, 300}};
const Pose MV_FAN[]   = {{{0, 0, 0, 0, 0, 90}, 300},                                    // ร้อน: พัดลมด้วยแขนขวา
                         {{0, 0, 0, 0, 0, 65}, 120}, {{0, 0, 0, 0, 0, 110}, 120}, {{0, 0, 0, 0, 0, 65}, 120},
                         {{0, 0, 0, 0, 0, 110}, 120}, {{0, 0, 0, 0, 0, 65}, 120}, {{0, 0, 0, 0, 0, 110}, 120},
                         {{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_SHIVER[] = {{{0, 0, 0, 0, 25, 25}, 300},                                  // หนาว: กอดแขน เท้าสั่น
                         {{0, 0, 6, -6, 25, 25}, 70}, {{0, 0, -6, 6, 25, 25}, 70}, {{0, 0, 6, -6, 25, 25}, 70},
                         {{0, 0, -6, 6, 25, 25}, 70}, {{0, 0, 6, -6, 25, 25}, 70}, {{0, 0, -6, 6, 25, 25}, 70},
                         {{0, 0, 6, -6, 25, 25}, 70}, {{0, 0, 0, 0, 0, 0}, 400}};
const Pose MV_COVER[] = {{{0, 0, 0, 0, 120, 120}, 400}, {{0, 0, 0, 0, 120, 120}, 500},  // อากาศแย่: ปิดหน้า
                         {{15, 15, 0, 0, 120, 120}, 300}, {{-15, -15, 0, 0, 120, 120}, 300},
                         {{15, 15, 0, 0, 120, 120}, 300}, {{0, 0, 0, 0, 0, 0}, 500}};
const Pose MV_HANDSUP[]   = {{{0, 0, 0, 0, 115, 115}, 500}};                             // ค้างไว้
const Pose MV_HANDSDOWN[] = {{{0, 0, 0, 0, 0, 0}, 500}};
const Pose MV_BEND[]  = {{{0, 0, -28, -55, 0, 0}, 400}, {{0, 0, -28, 15, 0, 0}, 400},
                         {{0, 0, -28, 15, 0, 0}, 1100}, {{0, 0, 0, 0, 0, 0}, 500}};
const Pose MV_SHAKE[] = {{{0, 0, -32, -55, 0, 0}, 500}, {{0, 0, -32, 30, 0, 0}, 500},
                         {{0, 0, -32, -30, 0, 0}, 250}, {{0, 0, -32, 30, 0, 0}, 250},
                         {{0, 0, -32, -30, 0, 0}, 250}, {{0, 0, -32, 30, 0, 0}, 250},
                         {{0, 0, 0, 0, 0, 0}, 500}};
#define MOVE(m) m, (int)(sizeof(m) / sizeof(m[0]))

// ================= ท่าทางแบบคลื่นไซน์ (เดิน/เลี้ยว/โยก แบบไลบรารี Otto) =================
//  A = แอมพลิจูด, O = ออฟเซต, ph = เฟส (องศา), T = คาบ (ms), cycles = จำนวนรอบ
//                     ขาซ้าย ขาขวา เท้าซ้าย เท้าขวา แขนซ้าย แขนขวา
const Gait G_WALK   = {{30, 30, 30, 30, 20, 20}, {0, 0, 5, -5, 20, 20}, {0, 0, -90, -90, 0, 180}, 1000, 4};
const Gait G_BACK   = {{30, 30, 30, 30, 20, 20}, {0, 0, 5, -5, 20, 20}, {0, 0, 90, 90, 0, 180}, 1000, 4};
const Gait G_LEFT   = {{30, 0, 30, 30, 20, 20}, {0, 0, 5, -5, 20, 20}, {0, 0, -90, -90, 0, 180}, 1500, 4};
const Gait G_RIGHT  = {{0, 30, 30, 30, 20, 20}, {0, 0, 5, -5, 20, 20}, {0, 0, -90, -90, 0, 180}, 1500, 4};
const Gait G_SWING  = {{0, 0, 20, 20, 0, 0}, {0, 0, 10, -10, 0, 0}, {0, 0, 0, 0, 0, 0}, 1000, 3};
const Gait G_UPDOWN = {{0, 0, 15, 15, 0, 0}, {0, 0, 15, -15, 0, 0}, {0, 0, -90, 90, 0, 0}, 1000, 3};
const Gait G_MOON   = {{0, 0, 20, 20, 0, 0}, {0, 0, 12, -12, 0, 0}, {0, 0, -90, -150, 0, 0}, 900, 3};

// ================= สถานะ =================
Screen   screen = SC_EYES;
uint32_t screenAt = 0;
Face     showFace = F_NEUTRAL;
uint32_t showUntil = 0;
Face     webFace = F_NEUTRAL;
uint32_t webFaceUntil = 0;

Env      env = {NAN, NAN, NAN, NAN, NAN};
uint32_t envAt = 0;               // millis ที่ได้ข้อมูลเซนเซอร์ล่าสุด (0 = ยังไม่เคย)
Mood     mood = M_WAIT;
uint32_t lastGesture = 0;

Weather  wx = {NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN, -1, ""};
uint32_t wxAt = 0, wxReqAt = 0;

WiFiClientSecure webNet;
PubSubClient     webMq(webNet);
WiFiClient       sensNet;
PubSubClient     sensMq(sensNet);

float curPos[6] = {0}, fromPos[6] = {0};
int   lastWritten[6] = {-999, -999, -999, -999, -999, -999};
const Pose *curMove = nullptr;
int   curLen = 0, curIdx = 0;
uint32_t segStart = 0;
Gait  gait;
bool  gaitOn = false, gaitPending = false;
uint32_t gaitStart = 0;

// เกม XO: 0 = ว่าง, 1 = คน (X), 2 = หุ่น (O)
int8_t   board[9];
int      xoResult = 0;            // 0 = ยังเล่นอยู่, 1 = คนชนะ, 2 = หุ่นชนะ, 3 = เสมอ
int      winLine[3] = {-1, -1, -1};
bool     robotTurn = false;
uint32_t robotMoveAt = 0;
int      scoreYou = 0, scoreBot = 0;

int16_t  lastTX = -1, lastTY = -1;
uint32_t lastTouchShow = 0;

void goScreen(Screen s) { screen = s; screenAt = millis(); }
bool online() { return USE_WIFI && WiFi.status() == WL_CONNECTED; }
bool fresh()  { return envAt && millis() - envAt < STALE_MS; }

// ================= servo (PWM ในตัวชิป) =================
void writeServo(int i, float deg) {
  if (!USE_SERVO) return;
  int v = constrain((int)lroundf(SERVO_HOME[i] + SERVO_TRIM[i] + SERVO_DIR[i] * deg), 0, 180);
  if (v == lastWritten[i]) return;
  uint32_t us = 500 + (uint32_t)v * 1900 / 180;
  ledcWrite(SERVO_PIN[i], us * 16383 / 20000);
  lastWritten[i] = v;
}
// มอเตอร์ทำงานใน task แยก (ทุก 10 ms) จึงไม่ต้องรอวาดจอที่กินเวลา ~37 ms ต่อเฟรม
SemaphoreHandle_t servoLock = nullptr;
struct ServoGuard {
  ServoGuard()  { if (servoLock) xSemaphoreTakeRecursive(servoLock, portMAX_DELAY); }
  ~ServoGuard() { if (servoLock) xSemaphoreGiveRecursive(servoLock); }
};
bool moving() { return curMove || gaitOn || gaitPending; }
void startFrames(const Pose *m, int n) {
  curMove = m; curLen = n; curIdx = 0; segStart = millis();
  for (int i = 0; i < 6; i++) fromPos[i] = curPos[i];
}
void startMove(const Pose *m, int n) { ServoGuard g; gaitOn = gaitPending = false; startFrames(m, n); }
void startGait(const Gait &g) {                         // ไล่ไปจุดเริ่มของคลื่นก่อน จะได้ไม่กระตุก
  ServoGuard lock;
  static Pose entry[1];
  gait = g;
  for (int i = 0; i < 6; i++) entry[0].a[i] = (int8_t)lroundf(g.O[i] + g.A[i] * sinf(g.ph[i] * DEG_TO_RAD));
  entry[0].ms = 250;
  gaitOn = false; gaitPending = true;
  startFrames(entry, 1);
}
void updateServos() {
  ServoGuard lock;
  uint32_t now = millis();
  if (gaitOn) {
    float t = (now - gaitStart) * MOVE_SPEED;
    if (t >= gait.T * gait.cycles) { startMove(MOVE(MV_HOME)); return; }
    float w = 2 * PI * t / gait.T;
    for (int i = 0; i < 6; i++) { curPos[i] = gait.O[i] + gait.A[i] * sinf(w + gait.ph[i] * DEG_TO_RAD); writeServo(i, curPos[i]); }
    return;
  }
  if (!curMove) return;
  const Pose &p = curMove[curIdx];
  float k = (now - segStart) * MOVE_SPEED / (float)(p.ms ? p.ms : 1);
  if (k > 1) k = 1;
  float e = k * k * (3 - 2 * k);
  for (int i = 0; i < 6; i++) { curPos[i] = fromPos[i] + (p.a[i] - fromPos[i]) * e; writeServo(i, curPos[i]); }
  if (k >= 1) {
    for (int i = 0; i < 6; i++) fromPos[i] = curPos[i] = p.a[i];
    segStart = now;
    if (++curIdx >= curLen) {
      curMove = nullptr;
      if (gaitPending) { gaitPending = false; gaitOn = true; gaitStart = now; }
    }
  }
}

void servoTask(void *) {
  TickType_t last = xTaskGetTickCount();
  bool was = false; uint32_t t0 = 0, prev = 0, gap = 0;
  for (;;) {
    uint32_t now = millis();
    bool mv = moving();
    if (mv && !was) { t0 = prev = now; gap = 0; }
    if (mv) { gap = max(gap, now - prev); prev = now; }
    if (!mv && was) Serial.printf("[MOVE] done %lu ms (max gap %lu ms)\n", (unsigned long)(now - t0), (unsigned long)gap);
    was = mv;
    updateServos();
    vTaskDelayUntil(&last, pdMS_TO_TICKS(10));
  }
}

/* คำสั่งท่าทางจากเว็บ (13 ชื่อ) คืน false ถ้าไม่รู้จัก */
bool doMotion(String m) {
  m.trim(); m.toLowerCase();
  if      (m == "walk")     startGait(G_WALK);
  else if (m == "back")     startGait(G_BACK);
  else if (m == "left")     startGait(G_LEFT);
  else if (m == "right")    startGait(G_RIGHT);
  else if (m == "swing")    startGait(G_SWING);
  else if (m == "updown")   startGait(G_UPDOWN);
  else if (m == "moonwalk") startGait(G_MOON);
  else if (m == "home")     startMove(MOVE(MV_HOME));
  else if (m == "bend")     startMove(MOVE(MV_BEND));
  else if (m == "shake")    startMove(MOVE(MV_SHAKE));
  else if (m == "wave")     startMove(MOVE(MV_WAVE));
  else if (m == "handsup")  startMove(MOVE(MV_HANDSUP));
  else if (m == "handdown" || m == "handsdown") startMove(MOVE(MV_HANDSDOWN));
  else if (m == "dance")    startMove(MOVE(MV_DANCE));
  else return false;
  Serial.printf("[MOVE] %s\n", m.c_str());
  return true;
}
bool setWebFace(String f) {
  f.trim(); f.toLowerCase();
  for (int i = 0; i < WEB_FACES; i++) if (f == FACE_LABEL[i]) {
    webFace = (Face)i; webFaceUntil = millis() + WEB_FACE_MS;
    if (screen != SC_EYES && screen != SC_GAME && screen != SC_WEATHER && screen != SC_ROOM && screen != SC_CLOCK) goScreen(SC_EYES);
    Serial.printf("[FACE] %s\n", f.c_str());
    return true;
  }
  return false;
}

// ================= ทัช CST816 =================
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
uint32_t wifiTryMs = 0, webTryMs = 0;
void startWifi() {
  WiFi.disconnect(true); delay(100); WiFi.mode(WIFI_STA);
  if (strlen(WIFI_PASSWORD)) WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  else WiFi.begin();                                   // ไม่ได้กรอกรหัส: ใช้ค่าที่บอร์ดเคยต่อสำเร็จไว้
  wifiTryMs = millis();
}
void ensureWifi() {
  if (!USE_WIFI) return;
  static bool wasUp = false;
  bool up = WiFi.status() == WL_CONNECTED;
  if (up && !wasUp) Serial.printf("[WiFi] connected %s\n", WiFi.localIP().toString().c_str());
  wasUp = up;
  if (!up && millis() - wifiTryMs > 15000) startWifi();
}
void pubStatus(const String &json) { if (webMq.connected()) webMq.publish(T_STATUS, json.c_str()); }

float pickNum(JsonVariantConst d, const char *a, const char *b = nullptr, const char *c = nullptr) {
  const char *keys[] = {a, b, c};
  for (auto k : keys) if (k) {
    JsonVariantConst v = d[k];
    if (v.is<float>()) return v.as<float>();
    if (v.is<const char *>()) { String s = v.as<const char *>(); if (s.length()) return s.toFloat(); }
  }
  return NAN;
}
void onSensor(JsonVariantConst v) {
  Env e;
  e.temp = pickNum(v, "temperature_c", "temp", "temperature");
  e.rh   = pickNum(v, "humidity_pct", "rh", "hum");
  e.co2  = pickNum(v, "co2_ppm", "co2");
  e.pm25 = pickNum(v, "pm25_ug_m3", "pm25", "pm2_5");
  e.pm10 = pickNum(v, "pm10_ug_m3", "pm10");
  env = e; envAt = millis();
  Serial.printf("[SENSOR] T=%.1f RH=%.1f CO2=%.0f PM2.5=%.1f PM10=%.1f\n", e.temp, e.rh, e.co2, e.pm25, e.pm10);
}
/* แกะรายงานอากาศแบบข้อความ เช่น "**อุณหภูมิ:** 31.5 °C" ทีละบรรทัด */
void parseWeatherText(const String &txt) {
  // ชื่อสภาพอากาศที่ Node-RED ใช้ -> รหัส WMO (ตัวที่ยาว/เจาะจงกว่าต้องมาก่อน)
  static const struct { const char *th; int code; } COND[] = {
    {"พายุ", 95}, {"ฝนปรอยเล็กน้อย", 51}, {"ฝนปรอยปานกลาง", 53}, {"ฝนปรอยหนัก", 55},
    {"ฝนซู่เล็กน้อย", 80}, {"ฝนซู่ปานกลาง", 81}, {"ฝนซู่หนัก", 82}, {"ฝนเล็กน้อย", 61}, {"ฝนปานกลาง", 63}, {"ฝนตกหนัก", 65},
    {"หมอกน้ำแข็ง", 48}, {"หมอก", 45}, {"แจ่มใส", 0}, {"โปร่ง", 1}, {"เมฆบางส่วน", 2}, {"เมฆมาก", 3}};
  int pos = 0;
  while (pos < (int)txt.length()) {
    int nl = txt.indexOf('\n', pos); if (nl < 0) nl = txt.length();
    String l = txt.substring(pos, nl); pos = nl + 1;
    l.replace("*", "");
    int c = l.indexOf(':'); if (c < 0) continue;
    String k = l.substring(0, c), v = l.substring(c + 1); v.trim();
    if      (k.indexOf("รู้สึก") >= 0)     wx.feels = v.toFloat();        // ต้องเช็กก่อน "อุณหภูมิ"
    else if (k.indexOf("อุณหภูมิ") >= 0)   wx.temp = v.toFloat();
    else if (k.indexOf("ความชื้น") >= 0)   wx.rh = v.toFloat();
    else if (k.indexOf("ฝน") >= 0)         wx.rain = v.toFloat();
    else if (k.indexOf("ลม") >= 0)         wx.wind = v.toFloat();
    else if (k.indexOf("สภาพอากาศ") >= 0) {
      for (auto &m : COND) if (v.indexOf(m.th) >= 0) { wx.code = m.code; break; }
    } else if (k.indexOf("เวลา") >= 0 && v.length() >= 16)                 // 2026-12-10T13:15 -> 10/12 13:15
      snprintf(wx.when, sizeof wx.when, "%s/%s %s", v.substring(8, 10).c_str(), v.substring(5, 7).c_str(), v.substring(11, 16).c_str());
  }
}
void onWeb(char *topic, byte *payload, unsigned int len) {
  String raw; raw.reserve(len + 1);
  for (unsigned int i = 0; i < len; i++) raw += (char)payload[i];
  JsonDocument d;
  bool js = !deserializeJson(d, raw) && d.is<JsonObject>();
  Serial.printf("[WEB] %s <- %s\n", topic, raw.substring(0, 200).c_str());

  if (!strcmp(topic, T_CMD)) {
    String face = js ? String(d["face"] | "") : String("");
    String motion = js ? String(d["motion"] | "") : raw;
    if (face.length()) setWebFace(face);
    String show = js ? String(d["screen"] | "") : String("");   // เว็บขอให้แสดงหน้าข้อมูลที่กำลังพูดถึง
    if (screen != SC_GAME) {
      if (show == "room") goScreen(SC_ROOM);
      else if (show == "clock") goScreen(SC_CLOCK);
      else if (show == "weather" && wxAt) goScreen(SC_WEATHER);
      else if (face.length() && (screen == SC_ROOM || screen == SC_CLOCK)) goScreen(SC_EYES);   // เปลี่ยนเรื่องคุยแล้ว
    }
    if (motion.length()) {
      if (doMotion(motion)) {
        JsonDocument o; String js2;                    // ส่ง id เดิมกลับ ให้รู้ว่าเป็นของคำตอบไหน
        o["motion"] = motion; o["id"] = js ? (const char *)(d["id"] | "") : "";
        serializeJson(o, js2);
        webMq.publish(T_MSTART, js2.c_str());
        pubStatus("{\"lastMotion\":\"" + motion + "\"}");
      }
      else pubStatus("{\"unknownCommand\":\"" + motion + "\"}");
    }
  } else if (!strcmp(topic, T_SPEECH)) {
    if (js) { String f = d["face"] | ""; if (f.length()) setWebFace(f); }   // ไม่มีลำโพง: ใช้แค่สีหน้า
  } else if (!strcmp(topic, T_CONTROL)) {
    String a = js ? String(d["action"] | "") : raw; a.trim();
    if (a == "ping") pubStatus("{\"pong\":true}");
    else if (a == "home") doMotion("home");
    else if (a == "reboot") { pubStatus("{\"rebooting\":true}"); delay(200); ESP.restart(); }
  } else if (!strcmp(topic, T_WEATHER)) {
    JsonVariantConst w = d["data"];
    if (w.isNull()) w = d.as<JsonVariantConst>();
    wx.temp = pickNum(w, "temp"); wx.feels = pickNum(w, "feels"); wx.rh = pickNum(w, "rh");
    wx.rain = pickNum(w, "rain"); wx.wind = pickNum(w, "wind");
    wx.hi = pickNum(w, "hi"); wx.lo = pickNum(w, "lo"); wx.pop = pickNum(w, "pop");
    wx.code = (int)(w["code"] | -1);
    wx.when[0] = 0;
    if (isnan(wx.temp)) {                              // ไม่มีตัวเลขแยกมา: แกะจากข้อความรายงานภาษาไทย
      String txt = raw;
      if (js) for (const char *k : {"content", "text", "message"}) if (d[k].is<const char *>()) { txt = d[k].as<const char *>(); break; }
      parseWeatherText(txt);
    }
    Serial.printf("[WX] T=%.1f feels=%.1f RH=%.0f rain=%.2f wind=%.1f code=%d when=%s\n",
                  wx.temp, wx.feels, wx.rh, wx.rain, wx.wind, wx.code, wx.when);
    wxAt = millis();
    if (screen != SC_GAME) goScreen(SC_WEATHER);
  }
}
void requestWeather() {
  wxReqAt = millis();
  if (webMq.connected()) webMq.publish(T_WREQ, "{\"from\":\"robot\"}");
  goScreen(SC_WEATHER);
}
void mqttLoop() {
  if (!online()) return;
  String mac = String((uint32_t)(ESP.getEfuseMac() >> 16), HEX);
  if (webMq.connected()) webMq.loop();
  else if (millis() - webTryMs > 5000) {
    webTryMs = millis();
    if (webMq.connect(("ottobot-esp32-" + mac).c_str(), WEB_MQTT_USER, WEB_MQTT_PASS)) {
      webMq.subscribe(T_CMD); webMq.subscribe(T_SPEECH); webMq.subscribe(T_CONTROL); webMq.subscribe(T_WEATHER);
      Serial.println("[WEB] MQTT connected");
      pubStatus("{\"online\":true,\"ip\":\"" + WiFi.localIP().toString() + "\"}");
    } else Serial.printf("[WEB] MQTT failed rc=%d\n", webMq.state());
  }
}

/* รับค่าเซนเซอร์ใน task แยก: ถ้า broker สาธารณะล่ม/ช้า จะไม่ทำให้หุ่นค้าง */
void sensorTask(void *) {
  String id = "otto-sens-" + String((uint32_t)(ESP.getEfuseMac() >> 16), HEX);
  bool first = true; uint32_t tryMs = 0;
  // รอ NTP หาที่อยู่เซิร์ฟเวอร์เสร็จก่อน: ถ้าถาม DNS ซ้อนกันตอนนั้น core 3.3.x จะ assert แล้วรีบูต
  while (time(nullptr) < 1600000000 && millis() < 60000) vTaskDelay(pdMS_TO_TICKS(500));
  for (;;) {
    if (sensMq.connected()) sensMq.loop();
    else if (online() && (first || millis() - tryMs > 30000)) {
      first = false;
      if (sensMq.connect(id.c_str())) { sensMq.subscribe(T_SENSOR); Serial.println("[SENSOR] MQTT connected"); }
      else Serial.printf("[SENSOR] MQTT failed rc=%d\n", sensMq.state());
      tryMs = millis();
    }
    vTaskDelay(pdMS_TO_TICKS(20));
  }
}

// ================= อารมณ์จากเซนเซอร์ =================
Mood moodNow() {
  if (!fresh()) return M_WAIT;
  if ((!isnan(env.co2) && env.co2 > CO2_BAD) || (!isnan(env.pm25) && env.pm25 > PM_BAD) ||
      (!isnan(env.pm10) && env.pm10 > PM10_BAD)) return M_BAD;
  if (!isnan(env.temp) && env.temp > HOT_C) return M_HOT;
  if (!isnan(env.temp) && env.temp < COLD_C) return M_COLD;
  return M_OK;
}
bool alertMood(Mood m) { return m == M_HOT || m == M_COLD || m == M_BAD; }
void gestureFor(Mood m) {
  if (m == M_HOT) startMove(MOVE(MV_FAN));
  else if (m == M_COLD) startMove(MOVE(MV_SHIVER));
  else if (m == M_BAD) startMove(MOVE(MV_COVER));
  else if (m == M_OK) startMove(MOVE(MV_HAPPY));
  lastGesture = millis();
}
bool webFaceOn() { return (int32_t)(webFaceUntil - millis()) > 0; }
void updateMood() {
  Mood m = moodNow();
  bool quiet = webFaceOn() || moving() || screen == SC_GAME;   // เว็บสั่งอยู่ / กำลังขยับ / เล่นเกม = ไม่แทรก
  if (m != mood) {
    Mood old = mood; mood = m;
    Serial.printf("[MOOD] %d -> %d\n", old, m);
    if (alertMood(m)) {
      if (!quiet) gestureFor(m);
    } else if (m == M_OK && alertMood(old) && !quiet) gestureFor(M_OK);
  } else if (alertMood(m) && !quiet && millis() - lastGesture > REPEAT_MS) gestureFor(m);
}

// ================= XO =================
const int LINES[8][3] = {{0,1,2},{3,4,5},{6,7,8},{0,3,6},{1,4,7},{2,5,8},{0,4,8},{2,4,6}};
int winnerOf(const int8_t *b, int *line) {
  for (auto &L : LINES)
    if (b[L[0]] && b[L[0]] == b[L[1]] && b[L[1]] == b[L[2]]) {
      if (line) { line[0] = L[0]; line[1] = L[1]; line[2] = L[2]; }
      return b[L[0]];
    }
  for (int i = 0; i < 9; i++) if (!b[i]) return 0;
  return 3;
}
int minimax(int8_t *b, bool botTurn, int depth) {
  int w = winnerOf(b, nullptr);
  if (w == 2) return 10 - depth;
  if (w == 1) return depth - 10;
  if (w == 3) return 0;
  int best = botTurn ? -100 : 100;
  for (int i = 0; i < 9; i++) if (!b[i]) {
    b[i] = botTurn ? 2 : 1;
    int s = minimax(b, !botTurn, depth + 1);
    b[i] = 0;
    best = botTurn ? max(best, s) : min(best, s);
  }
  return best;
}
int robotChoose() {
  int empty[9], ne = 0;
  for (int i = 0; i < 9; i++) if (!board[i]) empty[ne++] = i;
  if (!ne) return -1;
  if (random(1000) < XO_MISTAKE * 1000) return empty[random(ne)];   // เดินพลาดบ้าง จะได้แพ้ได้
  int best = -100, pick[9], np = 0;
  for (int k = 0; k < ne; k++) {
    int i = empty[k];
    board[i] = 2;
    int s = minimax(board, false, 1);
    board[i] = 0;
    if (s > best) { best = s; np = 0; }
    if (s == best) pick[np++] = i;
  }
  return pick[random(np)];
}
void newGame() {
  memset(board, 0, sizeof board);
  xoResult = 0; winLine[0] = winLine[1] = winLine[2] = -1;
  robotTurn = false;
  goScreen(SC_GAME);

}
void checkGameEnd() {
  int w = winnerOf(board, winLine);
  if (!w) return;
  xoResult = w;
  if (w == 2) { scoreBot++; startMove(MOVE(MV_WIN)); }
  else if (w == 1) { scoreYou++; startMove(MOVE(MV_LOSE)); }
  else { startMove(MOVE(MV_HAPPY)); }
}

// ================= วาดหน้า =================
float lookX = 0, lookY = 0, lookTX = 0, lookTY = 0;
uint32_t nextLook = 0, nextBlink = 2500, blinkStart = 0;
const int EL = 104, ER = 216, EY = 96, ER0 = 40;

void updateGaze(uint32_t t) {
  if (t > nextLook) {
    lookTX = random(-100, 101) / 100.0f; lookTY = random(-80, 81) / 100.0f;
    if (random(3) == 0) { lookTX = 0; lookTY = 0; }
    nextLook = t + 1200 + random(2200);
  }
  if (t > nextBlink) { blinkStart = t; nextBlink = t + 2500 + random(3500); if (random(5) == 0) nextBlink = t + 350; }
  lookX += (lookTX - lookX) * 0.2f; lookY += (lookTY - lookY) * 0.2f;
}
float blinkOpen(uint32_t t) {
  uint32_t d = t - blinkStart;
  if (blinkStart == 0 || d > 160) return 1.0f;
  return fabsf(1 - 2 * (d / 160.0f)) * 0.9f + 0.1f;
}
void eyeBlob(int cx, int cy, int r, float open, uint16_t c = COL_EYE) {
  int ry = (int)(r * open);
  if (ry < 5) gfx->fillRoundRect(cx - r, cy - 4, 2 * r, 8, 4, c);
  else gfx->fillEllipse(cx, cy, r, ry, c);
}
void eyeHappy(int cx, int cy, int r, uint16_t c = COL_EYE) { gfx->fillArc(cx, cy + r / 2, r, r - r / 3, 200, 340, c); }
void eyeSad(int cx, int cy, int r, bool left) {
  gfx->fillEllipse(cx, cy, r, r, COL_EYE);
  if (left) gfx->fillTriangle(cx - r - 4, cy - r - 4, cx + r / 2, cy - r - 4, cx - r - 4, cy + 2, COL_BG);
  else      gfx->fillTriangle(cx + r + 4, cy - r - 4, cx - r / 2, cy - r - 4, cx + r + 4, cy + 2, COL_BG);
}
void heart(int cx, int cy, int s, uint16_t c) {
  int r = s / 2 + 1;
  gfx->fillCircle(cx - s / 2, cy - s / 4, r, c);
  gfx->fillCircle(cx + s / 2, cy - s / 4, r, c);
  gfx->fillTriangle(cx - s - 1, cy - s / 8, cx + s + 1, cy - s / 8, cx, cy + s, c);
}
void cheeks(int lx, int rx, int y, int r, uint16_t c = COL_PINK) {
  gfx->fillEllipse(lx, y, r / 2.6, r / 7, c);
  gfx->fillEllipse(rx, y, r / 2.6, r / 7, c);
}

// วาดสีหน้าที่ตำแหน่ง/ขนาดใดก็ได้ (หน้าใหญ่ และหน้าเล็กในเกม)
void drawFace(Face f, int lx, int rx, int cy, int r, uint32_t t) {
  int mx = (lx + rx) / 2;
  float o = blinkOpen(t);
  int dx = (int)(lookX * r / 3), dy = (int)(lookY * r / 4.5f);
  switch (f) {
    case F_HAPPY: case F_DANCE: case F_LAUGH: {
      int bob = (int)(r / 7.0f * sinf(t / 110.0f));
      if (f == F_LAUGH) bob = (int)(r / 10.0f * sinf(t / 60.0f));
      eyeHappy(lx, cy + bob, r); eyeHappy(rx, cy - bob, r);
      cheeks(lx, rx, cy + r + r / 4, r);
      if (f == F_LAUGH) gfx->fillEllipse(mx, cy + r, r / 4, r / 5, COL_BAD);
      break;
    }
    case F_SAD:
      eyeSad(lx, cy + r / 6, r, true); eyeSad(rx, cy + r / 6, r, false);
      gfx->fillEllipse(rx + r / 2, cy + r + 2 + (t / 40) % (r / 2), r / 8, r / 5, COL_EYE_D);   // น้ำตา
      break;
    case F_ANGRY: {                                     // ตาแดง คิ้วขมวดเฉียงเข้าหากัน
      int sh = (t / 60) % 2 ? 1 : -1;
      eyeBlob(lx + sh, cy, r, 0.85f, COL_BAD); eyeBlob(rx + sh, cy, r, 0.85f, COL_BAD);
      gfx->fillTriangle(lx - r - 6, cy - r - 8, lx + r + 6, cy - r - 8, lx + r + 6, cy + r / 6, COL_BG);
      gfx->fillTriangle(rx + r + 6, cy - r - 8, rx - r - 6, cy - r - 8, rx - r - 6, cy + r / 6, COL_BG);
      break;
    }
    case F_SURPRISED:
      gfx->fillEllipse(lx, cy, r + r / 8, r + r / 8, COL_EYE); gfx->fillEllipse(rx, cy, r + r / 8, r + r / 8, COL_EYE);
      gfx->fillCircle(mx, cy + r + r / 6, r / 5, COL_EYE); gfx->fillCircle(mx, cy + r + r / 6, r / 10, COL_BG);
      break;
    case F_LOVE: {
      int s = (int)(r * (0.8f + 0.08f * sinf(t / 130.0f)));
      heart(lx, cy, s, COL_PINK); heart(rx, cy, s, COL_PINK);
      break;
    }
    case F_SLEEPY:
      gfx->fillEllipse(lx, cy + r / 4, r, r / 3, COL_EYE); gfx->fillEllipse(rx, cy + r / 4, r, r / 3, COL_EYE);
      gfx->fillRect(lx - r - 1, cy - r / 8, 2 * r + 2, r / 3 + 1, COL_BG);   // เปลือกตาปิดครึ่งบน
      gfx->fillRect(rx - r - 1, cy - r / 8, 2 * r + 2, r / 3 + 1, COL_BG);
      for (int i = 0; i < 2; i++) {                                           // Zz ลอยขึ้น
        int k = (t / 25 + i * 30) % 60;
        gfx->setTextSize(r > 30 ? 2 + i : 1); gfx->setTextColor(COL_EYE_D);
        gfx->setCursor(rx + r / 2 + k / 3 + i * 10, cy - r / 2 - k / 2); gfx->print(i ? "Z" : "z");
      }
      break;
    case F_CONFUSED:
      eyeBlob(lx + dx, cy + dy, r, o); eyeBlob(rx + dx, cy + dy + r / 6, (r * 2) / 3, o);
      gfx->fillRect(rx - r * 2 / 3, cy - r - 2, r * 4 / 3, r / 8 + 1, COL_EYE);               // คิ้วยก
      gfx->setTextSize(r > 30 ? 4 : 2); gfx->setTextColor(COL_GOLD);
      gfx->setCursor(rx + r, cy - r - (t / 200) % 4); gfx->print("?");
      break;
    case F_WINK:
      eyeBlob(lx + dx / 2, cy + dy / 2, r, o); eyeHappy(rx, cy, r);
      cheeks(lx, rx, cy + r + r / 4, r);
      break;
    case F_COOL: {                                      // แว่นดำ
      uint16_t lens = C565(30, 38, 52);
      for (int cx : {lx, rx}) {
        gfx->fillRoundRect(cx - r, cy - r / 2, 2 * r, r + r / 5, r / 3, lens);
        gfx->drawRoundRect(cx - r, cy - r / 2, 2 * r, r + r / 5, r / 3, COL_INK);
        gfx->drawLine(cx - r / 2, cy + r / 4, cx - r / 5, cy - r / 4, COL_DIM);
      }
      gfx->fillRect(lx + r - 2, cy - r / 3, rx - lx - 2 * r + 4, r / 8 + 1, COL_INK);
      gfx->fillArc(mx + r / 4, cy + r, r / 2, r / 2 - r / 8, 20, 140, COL_EYE);                // ยิ้มมุมปาก
      break;
    }
    case F_THINK: {
      float k = 0.7f + 0.2f * sinf(t / 300.0f);
      gfx->fillEllipse(lx + (int)(k * r / 3), cy - r / 4, r, r - r / 6, COL_EYE);
      gfx->fillEllipse(rx + (int)(k * r / 3), cy - r / 4, r, r - r / 6, COL_EYE);
      break;
    }
    case F_HOT: {                                       // ตาหยี เหงื่อหยด หน้าแดง อ้าปากหอบ
      eyeBlob(lx, cy, r, 0.35f, COL_HOT); eyeBlob(rx, cy, r, 0.35f, COL_HOT);
      int k = (t / 14) % (r + r / 4);
      int sx = rx + r + r / 4, sy = cy - r / 2 + k;
      gfx->fillCircle(sx, sy, r / 6, COL_EYE);
      gfx->fillTriangle(sx - r / 6, sy, sx + r / 6, sy, sx, sy - r / 3, COL_EYE);
      cheeks(lx, rx, cy + r + r / 6, r, COL_BAD);
      gfx->fillEllipse(mx, cy + r, r / 4, r / 6, COL_HOT);
      break;
    }
    case F_COLD: {                                      // ตัวสั่น ฟันกระทบ
      int sh = ((t / 40) % 2) ? r / 13 : -r / 13;
      eyeBlob(lx + sh, cy, r - r / 10, o, COL_COLD); eyeBlob(rx + sh, cy, r - r / 10, o, COL_COLD);
      int w = r / 3;
      for (int i = 0; i < 5; i++) gfx->fillRect(mx - w * 5 / 2 + i * w + sh, cy + r + ((i % 2) ? r / 10 : 0), w - 3, r / 10 + 1, COL_COLD);
      break;
    }
    case F_MASK:                                        // ใส่หน้ากาก
      eyeBlob(lx + dx, cy - r / 4 + dy, r - r / 6, o); eyeBlob(rx + dx, cy - r / 4 + dy, r - r / 6, o);
      gfx->fillRoundRect(lx - r + r / 4, cy + r / 2, rx - lx + 2 * r - r / 2, r + r / 5, r / 2, COL_MASK);
      for (int i = 0; i < 3; i++) gfx->drawLine(lx, cy + r - r / 4 + i * r / 4, rx, cy + r - r / 4 + i * r / 4, COL_DIM);
      gfx->drawLine(lx - r + r / 4, cy + r - r / 4, lx - r - r / 2, cy + r / 4, COL_MASK);
      gfx->drawLine(rx + r - r / 4, cy + r - r / 4, rx + r + r / 2, cy + r / 4, COL_MASK);
      break;
    default:
      eyeBlob(lx + dx, cy + dy, r, o); eyeBlob(rx + dx, cy + dy, r, o);
  }
}
Face homeFace() {
  if (webFaceOn()) return webFace;
  switch (mood) {
    case M_HOT:  return F_HOT;
    case M_COLD: return F_COLD;
    case M_BAD:  return F_MASK;
    default:     return F_NEUTRAL;
  }
}
Face shownFace() {
  if (screen != SC_SHOW) return homeFace();
  return showFace;
}
// สีหน้าที่เว็บรู้จักมี 10 แบบ ที่เหลือแปลงเป็นแบบที่ใกล้เคียง
const char *webFaceName(Face f) {
  if (f < WEB_FACES) return FACE_LABEL[f];
  switch (f) {
    case F_THINK: return "confused";
    case F_LAUGH: case F_DANCE: return "happy";
    case F_HOT: case F_COLD: case F_MASK: return "sad";
    default: return "neutral";
  }
}

void printCentered(const char *s, int cx, int y, int size, uint16_t col) {
  int16_t bx, by; uint16_t bw, bh;
  gfx->setTextSize(size); gfx->getTextBounds(s, 0, 0, &bx, &by, &bw, &bh);
  gfx->setTextColor(col); gfx->setCursor(cx - bw / 2, y); gfx->print(s);
}

// ================= แถบสถานะด้านบน =================
void drawBar(uint32_t t) {
  gfx->fillRect(0, 0, W, BAR, COL_PANEL);
  struct tm tm;
  if (getLocalTime(&tm, 0)) {
    char hhmm[6], date[16];
    strftime(hhmm, sizeof hhmm, "%H:%M", &tm);
    strftime(date, sizeof date, "%a %d %b", &tm);
    gfx->setTextSize(2); gfx->setTextColor(COL_INK); gfx->setCursor(6, 4); gfx->print(hhmm);
    gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(72, 8); gfx->print(date);
  } else {
    gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(6, 8); gfx->print("--:--");
  }
  bool up = online();
  gfx->setTextSize(1);
  gfx->setTextColor(fresh() ? COL_DIM : COL_BAD); gfx->setCursor(168, 8);
  if (!envAt) gfx->print("no data");
  else { gfx->print((unsigned long)((millis() - envAt) / 1000)); gfx->print("s ago"); }
  gfx->setTextColor(COL_DIM);
  gfx->setCursor(226, 8); gfx->print("S"); gfx->fillCircle(238, 11, 4, fresh() ? COL_OK : (up ? COL_WARN : COL_BAD));
  gfx->setCursor(250, 8); gfx->print("W"); gfx->fillCircle(262, 11, 4, webMq.connected() ? COL_OK : (up ? COL_WARN : COL_BAD));
  int rssi = up ? WiFi.RSSI() : -100;
  int bars = !up ? 0 : rssi > -55 ? 4 : rssi > -65 ? 3 : rssi > -75 ? 2 : 1;
  for (int i = 0; i < 4; i++) gfx->fillRect(W - 28 + i * 5, 18 - (4 + i * 3), 3, 4 + i * 3, i < bars ? COL_OK : C565(50, 55, 65));
  if (!up) gfx->drawLine(W - 28, 4, W - 10, 18, COL_BAD);
}
// ---- เมนู ----
const Btn MENU[5] = {{6, 30, 100, 62, "XO GAME", C565(255, 209, 102)},
                     {110, 30, 100, 62, "ROOM", C565(126, 224, 138)},
                     {214, 30, 100, 62, "DANCE", C565(255, 130, 165)},
                     {6, 100, 152, 62, "WEATHER", C565(255, 180, 60)},
                     {162, 100, 152, 62, "FACES", C565(200, 160, 255)}};
bool inBtn(const Btn &b, int x, int y) { return x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h; }
void drawBtn(const Btn &b) {
  gfx->fillRoundRect(b.x, b.y, b.w, b.h, 12, COL_PANEL);
  gfx->drawRoundRect(b.x, b.y, b.w, b.h, 12, b.col);
  printCentered(b.label, b.x + b.w / 2, b.y + b.h / 2 - 8, 2, b.col);
}
void drawMenu() {
  printCentered("MENU", W / 2, 6, 2, COL_INK);
  for (auto &b : MENU) drawBtn(b);
}

// ---- เกม ----
const int GX = 8, GY = 8, CELL = 51;
const Btn BTN_AGAIN = {176, 104, 136, 28, "AGAIN", C565(255, 209, 102)};
const Btn BTN_MENU  = {176, 136, 136, 28, "MENU", C565(150, 225, 255)};
void drawX(int cx, int cy, int s, uint16_t c) {
  for (int k = -2; k <= 2; k++) {
    gfx->drawLine(cx - s + k, cy - s, cx + s + k, cy + s, c);
    gfx->drawLine(cx + s + k, cy - s, cx - s + k, cy + s, c);
  }
}
void drawGame(uint32_t t) {
  gfx->fillRoundRect(GX - 4, GY - 4, CELL * 3 + 8, CELL * 3 + 8, 10, COL_PANEL);
  for (int i = 1; i < 3; i++) {
    gfx->fillRect(GX + i * CELL - 1, GY + 4, 3, CELL * 3 - 8, COL_LINE);
    gfx->fillRect(GX + 4, GY + i * CELL - 1, CELL * 3 - 8, 3, COL_LINE);
  }
  for (int i = 0; i < 9; i++) {
    int cx = GX + (i % 3) * CELL + CELL / 2, cy = GY + (i / 3) * CELL + CELL / 2;
    bool hl = (i == winLine[0] || i == winLine[1] || i == winLine[2]) && xoResult && xoResult != 3;
    if (hl && (t / 250) % 2) gfx->fillRoundRect(cx - CELL / 2 + 4, cy - CELL / 2 + 4, CELL - 8, CELL - 8, 8, C565(40, 55, 75));
    if (board[i] == 1) drawX(cx, cy, 14, COL_GOLD);
    if (board[i] == 2) { gfx->fillCircle(cx, cy, 17, COL_EYE); gfx->fillCircle(cx, cy, 11, hl && (t / 250) % 2 ? C565(40, 55, 75) : COL_PANEL); }
  }
  Face f = webFaceOn() ? webFace : F_NEUTRAL;
  const char *msg = "YOUR TURN";
  uint16_t mc = COL_GOLD;
  if (xoResult == 2) { f = F_HAPPY; msg = "I WIN!"; mc = COL_EYE; }
  else if (xoResult == 1) { f = F_SAD; msg = "YOU WIN"; mc = COL_GOLD; }
  else if (xoResult == 3) { f = F_SURPRISED; msg = "DRAW"; mc = COL_INK; }
  else if (robotTurn) { f = F_THINK; msg = "MY TURN"; mc = COL_EYE; }
  drawFace(f, 216, 272, 34, 20, t);
  printCentered(msg, 244, 66, 2, mc);
  char sc[24]; snprintf(sc, sizeof sc, "YOU %d : %d OTTO", scoreYou, scoreBot);
  printCentered(sc, 244, 88, 1, COL_EYE_D);
  if (xoResult) { drawBtn(BTN_AGAIN); drawBtn(BTN_MENU); }
  else printCentered("tap a square", 244, 150, 1, COL_EYE_D);
}

// ---- หน้าค่าห้อง (เซนเซอร์สด) ----
uint16_t levelCol(float v, float warn, float bad) {
  if (isnan(v)) return COL_DIM;
  return v > bad ? COL_BAD : v > warn ? COL_WARN : COL_OK;
}
void tile(int x, int y, const char *label, float v, int dec, const char *unit, uint16_t c) {
  gfx->fillRoundRect(x, y, 150, 62, 10, COL_PANEL);
  gfx->fillRoundRect(x, y, 6, 62, 3, c);
  gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(x + 14, y + 7); gfx->print(label);
  gfx->setTextSize(3); gfx->setTextColor(c); gfx->setCursor(x + 14, y + 24);
  if (isnan(v)) gfx->print("--"); else gfx->print(v, dec);
  gfx->setTextSize(1); gfx->setTextColor(COL_INK); gfx->print(" "); gfx->print(unit);
}
void drawRoom() {
  bool ok = fresh();
  float tC = ok ? env.temp : NAN, rh = ok ? env.rh : NAN, co2 = ok ? env.co2 : NAN, pm = ok ? env.pm25 : NAN;
  uint16_t tc = isnan(tC) ? COL_DIM : tC > HOT_C ? COL_BAD : tC < COLD_C ? COL_COLD : COL_OK;
  tile(6, BAR + 6, "TEMPERATURE", tC, 1, "C", tc);
  tile(164, BAR + 6, "HUMIDITY", rh, 0, "%", levelCol(rh, 70, 80));
  tile(6, BAR + 74, "CO2", co2, 0, "ppm", levelCol(co2, 800, CO2_BAD));
  if (isnan(pm) && ok && !isnan(env.pm10)) tile(164, BAR + 74, "PM10", env.pm10, 1, "ug/m3", levelCol(env.pm10, 80, PM10_BAD));
  else tile(164, BAR + 74, "PM2.5", pm, 1, "ug/m3", levelCol(pm, 25, PM_BAD));
  gfx->setTextSize(1); gfx->setTextColor(COL_DIM); gfx->setCursor(8, H - 10);
  gfx->print(!ok ? "waiting for sensor box ...  tap to go back" : "tap to go back");
}

// ---- หน้าพยากรณ์อากาศ (Node-RED) ----
void drawWeatherIcon(int code, int cx, int cy, uint32_t t) {
  bool rain = code >= 51 && code <= 82, storm = code >= 95;
  if (code >= 0 && code <= 2) {                                     // แดด
    int sx = code == 2 ? cx - 16 : cx, sy = code == 2 ? cy - 16 : cy;
    for (int i = 0; i < 8; i++) {
      float a = t / 1500.0f + i * PI / 4;
      gfx->drawLine(sx + cosf(a) * 24, sy + sinf(a) * 24, sx + cosf(a) * 32, sy + sinf(a) * 32, COL_GOLD);
    }
    gfx->fillCircle(sx, sy, 20, COL_GOLD);
  }
  if (code >= 2) {                                     // เมฆ
    uint16_t c = (rain || storm) ? C565(140, 150, 170) : COL_INK;
    gfx->fillCircle(cx - 16, cy + 4, 15, c); gfx->fillCircle(cx + 6, cy - 6, 20, c); gfx->fillCircle(cx + 26, cy + 6, 13, c);
    gfx->fillRoundRect(cx - 31, cy + 4, 70, 16, 8, c);
  }
  if (rain || storm) for (int i = 0; i < 5; i++) {
    int y = cy + 26 + ((t / 40 + i * 5) % 18);
    gfx->drawLine(cx - 24 + i * 13, y, cx - 27 + i * 13, y + 7, COL_COLD);
  }
  if (storm) gfx->fillTriangle(cx + 4, cy + 18, cx - 8, cy + 38, cx + 10, cy + 32, COL_GOLD);
}
const char *wxName(int c) {                            // ฟอนต์จอไม่มีภาษาไทย จึงแสดงเป็นอังกฤษ
  switch (c) {
    case 0: return "CLEAR SKY";        case 1: return "MOSTLY CLEAR";  case 2: return "PARTLY CLOUDY";
    case 3: return "CLOUDY";           case 45: return "FOG";          case 48: return "ICY FOG";
    case 51: return "LIGHT DRIZZLE";   case 53: return "DRIZZLE";      case 55: return "HEAVY DRIZZLE";
    case 61: return "LIGHT RAIN";      case 63: return "RAIN";         case 65: return "HEAVY RAIN";
    case 80: return "LIGHT SHOWERS";   case 81: return "SHOWERS";      case 82: return "HEAVY SHOWERS";
    case 95: return "THUNDERSTORM";    case 96: case 99: return "STORM + HAIL";
    default: return "OTHER";
  }
}
void drawWeather(uint32_t t) {
  bool waiting = wxReqAt && (int32_t)(wxReqAt - wxAt) > 0 && millis() - wxReqAt < 15000;
  if (waiting || !wxAt) {
    if (!waiting) printCentered("NO REPLY FROM NODE-RED", W / 2, 84, 2, COL_BAD);
    else {
      printCentered("ASKING NODE-RED", W / 2, 70, 2, COL_INK);
      int n = (t / 350) % 4;
      for (int i = 0; i < n; i++) gfx->fillCircle(W / 2 - 16 + i * 16, 108, 5, COL_EYE);
    }
    return;
  }
  char b[48];
  // ซ้าย: ไอคอน · สภาพอากาศ · เมือง · เวลาที่วัด
  drawWeatherIcon(wx.code, 60, 64, t);
  printCentered(wxName(wx.code), 62, 118, 1, COL_GOLD);
  printCentered("BANGKOK", 62, 132, 1, COL_INK);
  if (wx.when[0]) snprintf(b, sizeof b, "%s", wx.when);
  else snprintf(b, sizeof b, "%lus ago", (unsigned long)((millis() - wxAt) / 1000));
  printCentered(b, 62, 144, 1, COL_DIM);
  // ขวา: ตัวเลขทั้งหมด
  gfx->setTextColor(COL_INK); gfx->setTextSize(4); gfx->setCursor(132, 30);
  if (isnan(wx.temp)) gfx->print("--"); else gfx->print(wx.temp, 1);
  gfx->setTextSize(2); gfx->print(" C");
  int y = 70;
  auto row = [&](const char *label, float v, int dec, const char *unit, uint16_t c) {
    gfx->setTextSize(2); gfx->setTextColor(COL_DIM); gfx->setCursor(132, y); gfx->print(label);
    gfx->setTextColor(c); gfx->setCursor(192, y);
    if (isnan(v)) gfx->print("--"); else { gfx->print(v, dec); gfx->print(unit); }
    y += 20;
  };
  row("FEEL", wx.feels, 1, "C", !isnan(wx.feels) && wx.feels >= 38 ? COL_BAD : COL_INK);
  row("HUM", wx.rh, 0, "%", COL_INK);
  row("RAIN", wx.rain, 2, "mm", !isnan(wx.rain) && wx.rain > 0 ? COL_COLD : COL_INK);
  row("WIND", wx.wind, 1, "km/h", COL_INK);
  if (!isnan(wx.hi)) {
    if (isnan(wx.pop)) snprintf(b, sizeof b, "TODAY %.0f/%.0fC", wx.hi, wx.lo);
    else snprintf(b, sizeof b, "TODAY %.0f/%.0fC  RAIN %.0f%%", wx.hi, wx.lo, wx.pop);
    printCentered(b, W / 2, 158, 1, COL_GOLD);
  } else printCentered("Data: Open-Meteo", W / 2, 158, 1, COL_DIM);
}

// ---- หน้านาฬิกา ----
void drawClock(uint32_t t) {
  struct tm tm;
  if (!getLocalTime(&tm, 0)) { printCentered("SYNCING TIME...", W / 2, 78, 2, COL_DIM); return; }
  char b[24];
  strftime(b, sizeof b, "%H:%M", &tm);
  printCentered(b, W / 2 - 26, 40, 7, COL_EYE);
  strftime(b, sizeof b, "%S", &tm);
  gfx->setTextSize(3); gfx->setTextColor(COL_EYE_D); gfx->setCursor(W / 2 + 88, 72); gfx->print(b);
  strftime(b, sizeof b, "%A", &tm);
  printCentered(b, W / 2, 112, 2, COL_GOLD);
  strftime(b, sizeof b, "%d %B %Y", &tm);
  printCentered(b, W / 2, 138, 2, COL_INK);
}

// ---- หน้าโชว์สีหน้าทุกแบบ ----
void drawFaces(uint32_t t) {
  int i = ((millis() - screenAt) / 1500) % DEMO_FACES;
  drawFace((Face)i, EL, ER, EY, ER0, t);
  char b[24]; snprintf(b, sizeof b, "%d/%d %s", i + 1, DEMO_FACES, FACE_LABEL[i]);
  printCentered(b, W / 2, 150, 2, COL_DIM);
}

void render() {
  uint32_t t = millis();
  updateGaze(t);
  gfx->fillScreen(COL_BG);
  switch (screen) {
    case SC_MENU: drawMenu(); break;
    case SC_GAME: drawGame(t); break;
    case SC_ROOM: drawBar(t); drawRoom(); break;
    case SC_WEATHER: drawBar(t); drawWeather(t); break;
    case SC_CLOCK: drawClock(t); break;
    case SC_FACES: drawBar(t); drawFaces(t); break;
    default: {
      Face f = shownFace();
      drawBar(t);
      drawFace(f, EL, ER, EY, ER0, t);
      if (screen == SC_EYES && mood == M_WAIT && !webFaceOn()) {                // รอข้อมูลเซนเซอร์
        int n = (t / 400) % 4;
        for (int i = 0; i < n; i++) gfx->fillCircle(W / 2 - 16 + i * 16, EY + ER0 + 14, 4, COL_DIM);
      }

    }
  }
  if (lastTouchShow && t - lastTouchShow < 250) gfx->fillCircle(lastTX, lastTY, 4, COL_PINK);  // จุดที่แตะ
  gfx->flush();
}

// ================= จัดการการแตะ =================
void showReaction(Face f, uint32_t ms) { showFace = f; showUntil = millis() + ms; goScreen(SC_SHOW); }

void onTap(int x, int y) {
  Serial.printf("[TOUCH] %d,%d screen %d\n", x, y, screen);
  lastTX = x; lastTY = y; lastTouchShow = millis();
  switch (screen) {
    case SC_EYES:
      goScreen(SC_MENU);
      break;
    case SC_MENU:
      if (inBtn(MENU[0], x, y)) newGame();
      else if (inBtn(MENU[1], x, y)) { goScreen(SC_ROOM); startMove(MOVE(MV_THINK)); }
      else if (inBtn(MENU[2], x, y)) { showReaction(F_DANCE, 4500); startMove(MOVE(MV_DANCE)); }
      else if (inBtn(MENU[3], x, y)) { requestWeather(); startMove(MOVE(MV_THINK)); }
      else if (inBtn(MENU[4], x, y)) goScreen(SC_FACES);
      break;
    case SC_GAME:
      if (xoResult) {
        if (inBtn(BTN_AGAIN, x, y)) newGame();
        else if (inBtn(BTN_MENU, x, y)) goScreen(SC_MENU);
      } else if (!robotTurn && x >= GX && x < GX + CELL * 3 && y >= GY && y < GY + CELL * 3) {
        int i = ((y - GY) / CELL) * 3 + (x - GX) / CELL;
        if (!board[i]) {
          board[i] = 1;
          checkGameEnd();
          if (!xoResult) { robotTurn = true; robotMoveAt = millis() + 700 + random(600); }
        }
      }
      break;
    default:
      goScreen(SC_EYES);
  }
}

// ================= setup / loop =================
void setup() {
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);   // ไม่มีใครเปิด Serial Monitor ก็ทิ้ง log ไปเลย ไม่งั้นค้างได้ถึง 2 วินาทีต่อบรรทัด
  pinMode(PIN_LCD_BL, OUTPUT); digitalWrite(PIN_LCD_BL, LOW);
  gfx->begin(); gfx->fillScreen(COL_BG); gfx->flush();
  Wire.begin(PIN_TP_SDA, PIN_TP_SCL);
  randomSeed(esp_random());

  if (USE_SERVO) for (int i = 0; i < 6; i++) {
    bool ok = ledcAttach(SERVO_PIN[i], 50, 14);
    Serial.printf("[SERVO] %d GPIO %2d : %s\n", i, SERVO_PIN[i], ok ? "OK" : "FAILED");
    writeServo(i, 0);
  }
  servoLock = xSemaphoreCreateRecursiveMutex();
  xTaskCreatePinnedToCore(servoTask, "servo", 4096, nullptr, 3, nullptr, 1);   // สำคัญกว่าลูปวาดจอ
  if (USE_WIFI) {
    WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t info) {
      uint8_t why = info.wifi_sta_disconnected.reason;
      Serial.printf("[WiFi] disconnected: %d %s\n", why, WiFi.disconnectReasonName((wifi_err_reason_t)why));
    }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    WiFi.mode(WIFI_STA); WiFi.setSleep(false); WiFi.setAutoReconnect(true); startWifi();
    configTzTime("ICT-7", "pool.ntp.org", "time.google.com");
    webNet.setInsecure();
    webMq.setServer(WEB_MQTT_HOST, WEB_MQTT_PORT); webMq.setCallback(onWeb); webMq.setBufferSize(4096); webMq.setKeepAlive(60);
    sensMq.setServer(SENSOR_HOST, SENSOR_PORT); sensMq.setBufferSize(1024); sensMq.setKeepAlive(60); sensMq.setSocketTimeout(3);
    sensMq.setCallback([](char *, byte *payload, unsigned int len) {
      JsonDocument d;
      if (!deserializeJson(d, payload, len) && d.is<JsonObject>()) onSensor(d.as<JsonVariantConst>());
    });
    // priority 0: PubSubClient รอ broker แบบวนไม่พัก ถ้าสูงกว่านี้ IDLE0 จะอดและ watchdog สั่งรีบูต
    xTaskCreatePinnedToCore(sensorTask, "sensor", 8192, nullptr, 0, nullptr, 0);
  }
}

void loop() {
  ensureWifi();
  mqttLoop();
  uint32_t now = millis();

  // ทักทายครั้งแรกเมื่อต่อเน็ตได้
  static bool greeted = false;
  if (!greeted && online() && now > 3000) { greeted = true; startMove(MOVE(MV_WAVE)); }

  updateMood();

  // คำสั่งจาก Serial Monitor: ชื่อท่า หรือชื่อสีหน้า
  if (Serial.available()) {
    String s = Serial.readStringUntil('\n'); s.trim();
    if (s.length() && !doMotion(s) && !setWebFace(s)) Serial.printf("ไม่รู้จัก: %s\n", s.c_str());
  }

  // การแตะ: แตะสั้น = กด, กดค้าง 1 วิ ที่หน้าตา = จั๊กจี้
  static bool wasDown = false, longDone = false;
  static uint32_t downAt = 0, lastSeen = 0;
  int16_t x, y;
  bool down = readTouch(x, y);
  if (down) lastSeen = now;
  bool held = down || (now - lastSeen < 80);               // กันสัญญาณหลุดชั่วขณะ
  static bool deferred = false;                            // ที่หน้าตา: รอดูก่อนว่าแตะหรือกดค้าง
  static int16_t tapX = 0, tapY = 0;
  if (held && !wasDown) {
    downAt = now; longDone = false;
    deferred = (screen == SC_EYES); tapX = x; tapY = y;
    if (!deferred) onTap(x, y);
  }
  if (!held && wasDown && deferred) { deferred = false; if (!longDone && screen == SC_EYES) onTap(tapX, tapY); }
  if (held && !longDone && now - downAt > 1000 && (screen == SC_EYES || screen == SC_SHOW)) {
    longDone = true; showReaction(F_LAUGH, 2500); startMove(MOVE(MV_HAPPY));
  }
  wasDown = held;

  // หุ่นเดินเกม
  if (screen == SC_GAME && robotTurn && !xoResult && now > robotMoveAt) {
    int m = robotChoose();
    if (m >= 0) board[m] = 2;
    robotTurn = false;
    checkGameEnd();
  }

  // กลับหน้าตาเองเมื่อหมดเวลา
  if (screen == SC_SHOW && now > showUntil && !moving()) { showFace = F_NEUTRAL; goScreen(SC_EYES); }
  if (screen == SC_MENU && now - screenAt > 12000) goScreen(SC_EYES);
  if (screen == SC_CLOCK && now - screenAt > 20000) goScreen(SC_EYES);
  if (screen == SC_ROOM && now - screenAt > 30000) goScreen(SC_EYES);
  if (screen == SC_WEATHER && now - screenAt > 30000) goScreen(SC_EYES);
  if (screen == SC_FACES && now - screenAt > 1500UL * DEMO_FACES) goScreen(SC_EYES);

  // แจ้งสีหน้าปัจจุบันให้เว็บ (มุมขวาบนของหน้าเว็บ)
  static const char *sentFace = nullptr;
  static bool wasWeb = false;
  bool web = webMq.connected();
  if (web && (screen == SC_EYES || screen == SC_SHOW)) {
    const char *fn = webFaceName(shownFace());
    if (fn != sentFace || !wasWeb) { webMq.publish(T_FACE, fn); sentFace = fn; }
  }
  wasWeb = web;

  static uint32_t lastFrame = 0;
  if (now - lastFrame >= 40) { lastFrame = now; render(); }
}

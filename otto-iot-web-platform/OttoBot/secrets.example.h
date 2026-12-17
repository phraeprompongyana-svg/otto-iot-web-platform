// ค่าลับของ OttoBot — ห้าม commit (อยู่ใน .gitignore)
#pragma once
const char *WIFI_SSID     = "PPP15";
const char *WIFI_PASSWORD = "";      // ESP32 ต่อได้เฉพาะ 2.4 GHz / เว้นว่าง = ใช้ค่าที่บอร์ดจำไว้
// ต้องตรงกับ config/mqtt.txt ของเว็บ
const char *WEB_MQTT_HOST = "xxxx.hivemq.cloud";
const int   WEB_MQTT_PORT = 8883;
const char *WEB_MQTT_USER = "USER";
const char *WEB_MQTT_PASS = "PASS";

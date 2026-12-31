// IrisConfig.h — Refix Iris ayarları: pinler (DeviceConfig JSON'dan), sabitler.
//
// Pinler siteden (Refix Maker) gelen DeviceConfig JSON'undan okunur. JSON'u ön yükleyici (loader)
// NVS'ye yazar: ad alanı "rfx-maker", anahtar "config". JSON yoksa aşağıdaki varsayılan pinler
// kullanılır (ESP32-C3 SuperMini + INMP441 + MAX98357A).
#pragma once
#include <Arduino.h>

#define REFIX_VOICE 1
#define IRIS_VERSION "0.1.0"
#define NVS_NS "rfx-maker"   // loader ile aynı ad alanı: ssid, pass, config, aikey (+ Iris: vssid, vpass, vkey)

// ---- ses pinleri (JSON'dan; yoksa varsayılan) ----
extern int8_t PIN_I2S_BCLK;   // INMP441 SCK + MAX98357A BCLK (ortak)
extern int8_t PIN_I2S_WS;     // INMP441 WS  + MAX98357A LRC  (ortak)
extern int8_t PIN_I2S_DOUT;   // -> MAX98357A DIN
extern int8_t PIN_I2S_DIN;    // <- INMP441 SD
extern int8_t PIN_BOOT_BTN;   // BOOT tuşu (GPIO 9): basılı tut, konuş, bırak
extern int8_t PIN_LED;        // LED (-1: yok); aktif seviye BoardProfile.h

// ---- ekran (isteğe bağlı: tft-st7789 modülü varsa) ----
struct TftPins { int8_t sclk = -1, mosi = -1, cs = -1, dc = -1, rst = -1, bl = -1; bool present = false; };
extern TftPins PINS_TFT;
constexpr int16_t SCREEN_W = 240;
constexpr int16_t SCREEN_H = 240;

// ---- davranış ----
constexpr uint8_t  VOICE_VOLUME_PCT = 60;     // hoparlör seviyesi (%)
constexpr uint32_t VOICE_FOLLOW_MS  = 8000;   // cevaptan sonra ek soru için dinleme süresi

// Hangi modüller JSON'da vardı
struct IrisHas { bool mic = false, amp = false, tft = false, json = false; };
extern IrisHas HAS;

// JSON'u NVS'den oku ve pinleri uygula. true: JSON bulundu ve okundu.
bool irisLoadConfig();
// Seri komut "iris pin": pin raporu
void irisPinReport();
// Cihaz adı (JSON "name"; yoksa "Iris")
const String& irisName();

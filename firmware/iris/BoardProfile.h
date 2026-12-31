// BoardProfile.h — kart farkları TEK yerde. Mantık (ses, ağ, sohbet) her ESP32 ailesinde aynıdır;
// yalnızca JSON gelmediğinde kullanılan varsayılan pinler ve rezerve (kullanılamaz) pinler çipe göre değişir.
// Yeni bir kart eklemek için buraya bir blok eklemek yeter. Normalde pinler siteden gelen JSON'dan okunur.
#pragma once
#include <Arduino.h>
#include "sdkconfig.h"

struct BoardProfile {
  const char* chip;       // site/loader çip adı
  int8_t bclk, ws, dout, din;   // I2S varsayılanları (mikrofon ve amfi saati ortak)
  int8_t bootBtn;         // BOOT tuşu
  int8_t led;             // -1: yok (S3'te adreslenebilir RGB LED, düz LED değil)
  bool   ledActiveLow;
};

#if defined(CONFIG_IDF_TARGET_ESP32C3)
// ESP32-C3 SuperMini: INMP441 + MAX98357A, BOOT = GPIO 9, mavi LED = GPIO 8 (aktif LOW)
static constexpr BoardProfile PROFILE = {"esp32c3", 7, 10, 20, 21, 9, 8, true};
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
// ESP32-S3 (DevKitC, XIAO ESP32S3 vb.): BOOT = GPIO 0; yerleşik LED çoğunlukla RGB, kullanılmaz
static constexpr BoardProfile PROFILE = {"esp32s3", 4, 5, 7, 6, 0, -1, false};
#elif defined(CONFIG_IDF_TARGET_ESP32)
// ESP32 DevKit (WROOM-32): BOOT = GPIO 0, LED = GPIO 2 (aktif HIGH). DIN (mikrofon) giriş-only pin 32 olabilir.
static constexpr BoardProfile PROFILE = {"esp32", 26, 25, 27, 32, 0, 2, false};
#else
#error "Refix Iris: desteklenmeyen çip. BoardProfile.h'ye bir blok ekle."
#endif

// Çipte KULLANILAMAYAN pinler (flash, USB, UART0). true ise why dolar.
inline bool pinReserved(int p, const char** why) {
#if defined(CONFIG_IDF_TARGET_ESP32C3)
  if (p >= 12 && p <= 17) { *why = "dahili flash"; return true; }
  if (p == 18 || p == 19) { *why = "USB (D-/D+)"; return true; }
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
  if (p >= 26 && p <= 32) { *why = "dahili flash"; return true; }
  if (p >= 33 && p <= 37) { *why = "octal flash/PSRAM (modele göre)"; return true; }
  if (p == 19 || p == 20) { *why = "USB (D-/D+)"; return true; }
  if (p == 43 || p == 44) { *why = "UART0 (seri monitör)"; return true; }
#else
  if (p >= 6 && p <= 11) { *why = "dahili flash"; return true; }
  if (p == 1 || p == 3) { *why = "UART0 (seri monitör)"; return true; }
#endif
  return false;
}

// Yalnız giriş olabilen pinler (çıkış gereken sinyallere atanamaz)
inline bool pinInputOnly(int p) {
#if defined(CONFIG_IDF_TARGET_ESP32)
  return p >= 34 && p <= 39;
#else
  (void)p;
  return false;
#endif
}

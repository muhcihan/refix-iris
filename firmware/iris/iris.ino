// Refix Iris — sesli yapay zekâ firmware'i (ESP32 ailesi: C3, S3, klasik). Açık kaynak, bkz. README.md
//
// Akış: siteden (Refix Maker) gelen pinler ön yükleyici (loader) ile NVS'ye yazılır; bu firmware onları
// okur, Wi-Fi'ye bağlanır ve OpenRouter ile Türkçe sesli sohbet eder: dinle -> düşün -> konuş.
// Mikrofon yokken test: iris pin, iris saat, iris ton, iris sor <metin>. Tam liste: iris yardim
#include <Arduino.h>
#include "IrisConfig.h"
#include "Voice.h"
#include "Face.h"

static String lineBuf;

void setup() {
  Serial.begin(115200);
  delay(300);
  const bool haveCfg = irisLoadConfig();
  Serial.printf("\n[IRIS] Refix Iris %s | ayarlar: %s\n", IRIS_VERSION, haveCfg ? "siteden gelen JSON" : "JSON yok, varsayılan pinler");
  const bool face = faceBegin();
  Serial.printf("[IRIS] Ekran: %s\n", face ? "var (tft-st7789)" : "yok (yalnızca ses)");
  voiceStart();
  Serial.println("[IRIS] Komutlar için: iris yardim");
}

void loop() {
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c == '\n') {
      String l = lineBuf;
      lineBuf = "";
      l.trim();
      String low = l;
      low.toLowerCase();
      if (low == "iris" || low.startsWith("iris ")) voiceCommand(l.length() > 4 ? l.substring(5) : String());
    } else if (lineBuf.length() < 3200) {
      lineBuf += c;
    } else {
      lineBuf = "";
    }
  }
  faceTick();
  delay(1);
}

#include "IrisConfig.h"
#include "BoardProfile.h"
#include <Preferences.h>
#include <ArduinoJson.h>

int8_t PIN_I2S_BCLK = PROFILE.bclk;
int8_t PIN_I2S_WS = PROFILE.ws;
int8_t PIN_I2S_DOUT = PROFILE.dout;
int8_t PIN_I2S_DIN = PROFILE.din;
int8_t PIN_BOOT_BTN = PROFILE.bootBtn;
int8_t PIN_LED = PROFILE.led;
TftPins PINS_TFT;
IrisHas HAS;

static String devName = "Iris";
const String& irisName() { return devName; }

// Sitedeki parça sinyal adları (components.json) → kısa ad: parantezden önceki kısım.
// inmp441: SCK, WS, SD   max98357: BCLK, LRC, DIN   tft-st7789: SCLK, MOSI, CS, DC, RST, BL
static int pinOf(JsonObjectConst pins, const char* key) {
  JsonVariantConst v = pins[key];
  return v.is<int>() ? v.as<int>() : -1;
}

bool irisLoadConfig() {
  String json;
  {
    Preferences p;
    if (!p.begin(NVS_NS, true)) return false;
    if (p.isKey("config")) json = p.getString("config");
    p.end();
  }
  if (!json.length()) return false;
  JsonDocument doc;
  if (deserializeJson(doc, json)) return false;
  if (doc["name"].is<const char*>()) devName = doc["name"].as<const char*>();
  JsonArrayConst mods = doc["modules"].as<JsonArrayConst>();
  for (JsonVariantConst mv : mods) {
    const char* id = mv["id"] | "";
    JsonObjectConst pins = mv["pins"].as<JsonObjectConst>();
    if (!strcmp(id, "inmp441")) {
      const int sck = pinOf(pins, "SCK"), ws = pinOf(pins, "WS"), sd = pinOf(pins, "SD");
      if (sck >= 0) PIN_I2S_BCLK = sck;
      if (ws >= 0) PIN_I2S_WS = ws;
      if (sd >= 0) PIN_I2S_DIN = sd;
      HAS.mic = true;
    } else if (!strcmp(id, "max98357")) {
      const int bclk = pinOf(pins, "BCLK"), lrc = pinOf(pins, "LRC"), din = pinOf(pins, "DIN");
      if (bclk >= 0) PIN_I2S_BCLK = bclk;
      if (lrc >= 0) PIN_I2S_WS = lrc;
      if (din >= 0) PIN_I2S_DOUT = din;
      HAS.amp = true;
    } else if (!strcmp(id, "tft-st7789")) {
      PINS_TFT.sclk = pinOf(pins, "SCLK");
      PINS_TFT.mosi = pinOf(pins, "MOSI");
      PINS_TFT.cs = pinOf(pins, "CS");
      PINS_TFT.dc = pinOf(pins, "DC");
      PINS_TFT.rst = pinOf(pins, "RST");
      PINS_TFT.bl = pinOf(pins, "BL");
      PINS_TFT.present = PINS_TFT.sclk >= 0 && PINS_TFT.mosi >= 0 && PINS_TFT.dc >= 0;
      HAS.tft = PINS_TFT.present;
    }
  }
  HAS.json = true;
  return true;
}

// ---------- pin raporu (mikrofonsuz test) ----------
struct PinUse { int8_t pin; const char* what; };

void irisPinReport() {
  Serial.println();
  Serial.printf("[PIN] Çip: %s\n", PROFILE.chip);
  Serial.printf("[PIN] Ayar kaynağı: %s | cihaz adı: %s\n", HAS.json ? "siteden gelen JSON (NVS)" : "JSON yok, varsayılan pinler", devName.c_str());
  PinUse uses[16];

  int n = 0;
  uses[n++] = {PIN_I2S_BCLK, "I2S BCLK (mikrofon SCK + amfi BCLK)"};
  uses[n++] = {PIN_I2S_WS, "I2S WS (mikrofon WS + amfi LRC)"};
  uses[n++] = {PIN_I2S_DIN, "mikrofon SD (veri girişi)"};
  uses[n++] = {PIN_I2S_DOUT, "amfi DIN (veri çıkışı)"};
  if (pinInputOnly(PIN_I2S_DOUT)) Serial.printf("[PIN]   UYARI: GPIO %d yalnız giriş, amfi DIN çıkış ister\n", PIN_I2S_DOUT);
  uses[n++] = {PIN_BOOT_BTN, "BOOT tuşu"};
  uses[n++] = {PIN_LED, "LED"};
  if (PINS_TFT.present) {
    uses[n++] = {PINS_TFT.sclk, "ekran SCLK"};
    uses[n++] = {PINS_TFT.mosi, "ekran MOSI"};
    uses[n++] = {PINS_TFT.cs, "ekran CS"};
    uses[n++] = {PINS_TFT.dc, "ekran DC"};
    uses[n++] = {PINS_TFT.rst, "ekran RST"};
    uses[n++] = {PINS_TFT.bl, "ekran BL"};
  }
  int problems = 0;
  for (int i = 0; i < n; i++) {
    if (uses[i].pin < 0) continue;
    const char* why = "";
    const bool bad = pinReserved(uses[i].pin, &why);
    Serial.printf("[PIN]   GPIO %-2d  %-38s%s%s\n", uses[i].pin, uses[i].what, bad ? "  <-- UYARI: " : "", bad ? why : "");
    if (bad) problems++;
    for (int j = 0; j < i; j++) {
      if (uses[j].pin != uses[i].pin) continue;
      Serial.printf("[PIN]   ÇAKIŞMA: GPIO %d hem \"%s\" hem \"%s\"\n", uses[i].pin, uses[j].what, uses[i].what);
      problems++;
    }
  }
  // Boşta kalan giriş pinleri: dahili çekme ile yüzen (bağlantısız) uç tespiti.
  // Mikrofon SD pini I2S başlamadan önce okunur: modül bağlıysa genelde 0 ya da yüzer.
  if (PIN_BOOT_BTN >= 0) {
    pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
    delay(2);
    Serial.printf("[PIN]   BOOT tuşu (GPIO %d) şu an: %s\n", PIN_BOOT_BTN, digitalRead(PIN_BOOT_BTN) ? "bırakılmış (HIGH)" : "basılı (LOW)");
  }
  if (!HAS.mic || !HAS.amp) Serial.printf("[PIN]   Not: JSON'da %s%s%s yok; o pinler varsayılan.\n", HAS.mic ? "" : "mikrofon (inmp441)", (!HAS.mic && !HAS.amp) ? " ve " : "", HAS.amp ? "" : "amfi (max98357)");
  Serial.printf("[PIN] Sonuç: %s\n\n", problems ? "SORUN VAR, yukarıdaki satırlara bak" : "pin atamaları tutarlı");
}

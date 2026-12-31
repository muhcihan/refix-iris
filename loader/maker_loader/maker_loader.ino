// Refix Maker loader — Web Serial ile yüklenen küçük önyükleyici uygulama.
//
// Görev: siteden seri port üzerinden Wi-Fi + DeviceConfig alır, saklar, Wi-Fi'ye bağlanır,
// sunucudan İMZALI manifest'i ve firmware'i indirir, doğrular, kurar ve yeniden başlar.
// Sözleşme: refix-site/docs/maker-loader-spec.md (v1) · Ayrıntılar: docs/MAKER_LOADER.md
//
// Hedefler (tek kod tabanı):
//   ESP32-C3 (arduino-esp32 3.3.x)  FQBN: .github/workflows/maker-loader.yml
//   ESP8266  (arduino-esp8266 3.1.x) FQBN: esp8266:esp8266:d1_mini
//
// GÜVENLİK KURALLARI (değiştirirken koru):
//   - Wi-Fi parolası seri porta / sunucuya / günlüğe ASLA yazılmaz. Hata ayıklama çıktısı yok.
//   - TLS: pinlenmiş kök CA + ana makine adı doğrulaması. Doğrulamayı kapatan TLS çağrıları YASAK (CI arar).
//   - Firmware: ECDSA P-256 imza + SHA-256 + boyut + sürüm; doğrulamadan Update.end() yok.
//   - Hata → idle; sonsuz yeniden başlatma döngüsü yok.
#include <Arduino.h>
#include <ArduinoJson.h>

#include "maker_config.h"
#include "maker_core.h"
#include "maker_crypto.h"
#include "maker_net.h"
#include "maker_ota.h"
#include "maker_proto.h"
#include "maker_store.h"

using namespace mk;

static bool g_jobPending = false;
static char g_nonce[17] = {0};

// ───────── DeviceConfig hafif doğrulama (kesin doğrulama sunucuda) ─────────
static bool noForbiddenKeys(JsonVariantConst v, int depth) {
  if (depth > 5) return false;
  if (v.is<JsonObjectConst>()) {
    for (JsonPairConst kv : v.as<JsonObjectConst>()) {
      if (isForbiddenKey(kv.key().c_str())) return false;
      if (!noForbiddenKeys(kv.value(), depth + 1)) return false;
    }
  } else if (v.is<JsonArrayConst>()) {
    for (JsonVariantConst x : v.as<JsonArrayConst>())
      if (!noForbiddenKeys(x, depth + 1)) return false;
  }
  return true;
}

static bool onlyKeys(JsonObjectConst o, const char* const* allowed, size_t n) {
  for (JsonPairConst kv : o) {
    bool ok = false;
    for (size_t i = 0; i < n; i++)
      if (strcmp(kv.key().c_str(), allowed[i]) == 0) { ok = true; break; }
    if (!ok) return false;
  }
  return true;
}

static bool validateConfig(JsonVariantConst cfg) {
  if (!cfg.is<JsonObjectConst>()) return false;
  if (!noForbiddenKeys(cfg, 0)) return false;  // Wi-Fi/jeton anahtarı config'e giremez
  JsonObjectConst o = cfg.as<JsonObjectConst>();
  static const char* const TOP[] = {"v", "board", "chip", "name", "modules"};
  if (!onlyKeys(o, TOP, 5)) return false;
  if (!o["v"].is<int>() || o["v"].as<int>() != 1) return false;
  if (!o["board"].is<const char*>() || !validIdent(o["board"].as<const char*>(), 40)) return false;
  if (!o["chip"].is<const char*>() || strcmp(o["chip"].as<const char*>(), MAKER_CHIP) != 0) return false;
  if (!o["name"].isNull()) {
    if (!o["name"].is<const char*>() || !validName(o["name"].as<const char*>())) return false;
  }
  if (!o["modules"].is<JsonArrayConst>()) return false;
  JsonArrayConst mods = o["modules"].as<JsonArrayConst>();
  if (mods.size() > MAKER_MODULES_MAX) return false;
  static const char* const MOD[] = {"id", "pins"};
  for (JsonVariantConst mv : mods) {
    if (!mv.is<JsonObjectConst>()) return false;
    JsonObjectConst m = mv.as<JsonObjectConst>();
    if (!onlyKeys(m, MOD, 2)) return false;
    if (!m["id"].is<const char*>() || !validIdent(m["id"].as<const char*>(), 40)) return false;
    if (!m["pins"].is<JsonObjectConst>()) return false;
    JsonObjectConst pins = m["pins"].as<JsonObjectConst>();
    if (pins.size() > MAKER_PINS_MAX) return false;
    for (JsonPairConst p : pins) {
      if (!validPinKey(p.key().c_str())) return false;
      if (p.value().is<bool>() || !p.value().is<int>()) return false;
      int g = p.value().as<int>();
      if (g < 0 || g > MAKER_PIN_MAX_GPIO) return false;
    }
  }
  return true;
}

// ───────── komutlar ─────────
static void emitStatus() {
  JsonDocument d;
  d["t"] = "status";
  DevState s = storeGetState();
  d["state"] = s == DevState::Installed ? "installed" : (s == DevState::Configured ? "configured" : "idle");
  d["busy"] = false;
  d["build"] = storeGetBuild();
  d["loader"] = MAKER_LOADER_VERSION;
  serializeJson(d, Serial);
  Serial.print('\n');
}

static void handleProvision(JsonDocument& doc) {
  // Alanlar: ssid, pass, config, nonce. ssid/pass ASLA yankılanmaz.
  const char* ssid = doc["ssid"].is<const char*>() ? doc["ssid"].as<const char*>() : nullptr;
  const char* pass = doc["pass"].isNull() ? "" : (doc["pass"].is<const char*>() ? doc["pass"].as<const char*>() : nullptr);
  const char* nonce = doc["nonce"].is<const char*>() ? doc["nonce"].as<const char*>() : nullptr;
  if (!ssid || !validSsid(ssid) || !pass || !validPass(pass)) {
    emitErrMsg(Err::CfgInvalid, "Wi-Fi bilgisi geçersiz");
    return;
  }
  if (!nonce || !isHexN(nonce, 16, true)) {
    emitErrMsg(Err::CfgInvalid, "Nonce geçersiz");
    return;
  }
  // Iris: isteğe bağlı OpenRouter anahtarı ("apikey"). Wi-Fi parolası gibi yankılanmaz, sunucuya gitmez.
  const char* aikey = nullptr;
  if (!doc["apikey"].isNull()) {
    aikey = doc["apikey"].is<const char*>() ? doc["apikey"].as<const char*>() : nullptr;
    if (!aikey || !validAiKey(aikey)) {
      emitErrMsg(Err::CfgInvalid, "Anahtar geçersiz");
      return;
    }
  }
  JsonVariantConst cfg = doc["config"];
  if (!validateConfig(cfg)) {
    emitErr(Err::CfgInvalid);
    return;
  }
  size_t cl = measureJson(cfg);
  if (cl == 0 || cl > MAKER_CONFIG_MAX) {
    emitErrMsg(Err::CfgInvalid, "Ayar çok büyük");
    return;
  }
  char* buf = (char*)malloc(cl + 1);
  if (!buf) {
    emitErr(Err::Flash);
    return;
  }
  serializeJson(cfg, buf, cl + 1);  // kanonik, boşluksuz
  bool ok = storeSaveWifi(ssid, pass) && storeSaveConfig(buf, cl) && (!aikey || storeSaveAiKey(aikey)) &&
            storeSetState(DevState::Configured);
  free(buf);
  if (!ok) {
    emitErr(Err::Flash);
    return;
  }
  memcpy(g_nonce, nonce, 16);
  g_nonce[16] = 0;
  g_jobPending = true;  // uzun iş loop()'ta; satır tamponu bu fonksiyondan sonra silinir
}

static void onLine(char* line, size_t len) {
  JsonDocument doc;
  DeserializationError de = deserializeJson(doc, (const char*)line, len, DeserializationOption::NestingLimit(6));
  if (de || !doc.is<JsonObject>() || !doc["t"].is<const char*>()) {
    emitErr(Err::BadJson);
    return;
  }
  const char* t = doc["t"].as<const char*>();
  if (strcmp(t, "hello") == 0) {
    emitHello();
  } else if (strcmp(t, "scan") == 0) {
    wifiScanAndEmit();
  } else if (strcmp(t, "status") == 0) {
    emitStatus();
  } else if (strcmp(t, "forget") == 0) {
    bool ok = storeForget();
    wifiEraseSdk();
    if (ok) emitOk("forget");
    else emitErr(Err::Flash);
  } else if (strcmp(t, "provision") == 0) {
    handleProvision(doc);
  } else {
    emitErrMsg(Err::BadJson, "Bilinmeyen komut");
  }
}

static void computeIdentity() {
  uint8_t mac[6] = {0};
  WiFi.macAddress(mac);
  formatMac(mac, g_dev.mac);
  char in[64];
  int n = buildIdInput(in, sizeof(in), MAKER_CHIP, g_dev.mac);
  uint8_t h[32];
  sha256((const uint8_t*)in, n > 0 ? (size_t)n : 0, h);
  char hex[65];
  hexEncode(h, 32, hex);
  memcpy(g_dev.id, hex, 24);
  g_dev.id[24] = 0;
}

static void newNonce(char out[17]) {
  uint8_t r[8];
  randomBytes(r, sizeof(r));
  hexEncode(r, sizeof(r), out);
}

void setup() {
  // 4 KB'lık provision satırı tek seferde gelebilir; alma tamponunu büyüt (begin'den önce).
  Serial.setRxBufferSize(MAKER_LINE_MAX + 256);
  Serial.begin(115200);
  delay(50);
  netBegin();
  storeBegin();
  computeIdentity();
  protoBegin();
  emitHello();

  // Kayıtlı Wi-Fi + config varsa ve durum "configured" ise otomatik kurulum (şartname §5).
  if (storeGetState() == DevState::Configured) {
    char ssid[33], pass[64];
    bool haveWifi = storeLoadWifi(ssid, sizeof(ssid), pass, sizeof(pass));
    memset(pass, 0, sizeof(pass));
    memset(ssid, 0, sizeof(ssid));
    // config'in varlığı installOnce → stepRegister'da denetlenir (yoksa cfg_invalid).
    if (haveWifi) {
      newNonce(g_nonce);
      g_jobPending = true;
    }
  }
}

void loop() {
  serialPoll(false, onLine);
  if (g_jobPending) {
    g_jobPending = false;
    Err e = installWithRetries(g_nonce);
    memset(g_nonce, 0, sizeof(g_nonce));
    if (e == Err::None) {
      Serial.flush();
      delay(300);
      ESP.restart();  // yeni firmware açılır
    }
    wifiOff();
    emitErr(e);  // idle'a dön, komut dinlemeye devam
  }
  delay(2);
}

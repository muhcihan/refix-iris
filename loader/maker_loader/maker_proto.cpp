// maker_proto.cpp — bkz. maker_proto.h
#include <Arduino.h>
#include <ArduinoJson.h>

#include "maker_config.h"
#include "maker_core.h"
#include "maker_proto.h"
#include "maker_store.h"

#include <string.h>

namespace mk {

DeviceInfo g_dev = {{0}, {0}};

static char s_line[MAKER_LINE_MAX + 1];
static LineBuf s_lb(s_line, MAKER_LINE_MAX);

const char* errCode(Err e) {
  switch (e) {
    case Err::BadJson: return "bad_json";
    case Err::LineTooLong: return "line_too_long";
    case Err::CfgInvalid: return "cfg_invalid";
    case Err::Busy: return "busy";
    case Err::WifiAuth: return "wifi_auth";
    case Err::WifiNoNet: return "wifi_nonet";
    case Err::WifiTimeout: return "wifi_timeout";
    case Err::TimeSync: return "time_sync";
    case Err::Tls: return "tls";
    case Err::Http: return "http";
    case Err::Unauthorized: return "unauthorized";
    case Err::RateLimited: return "rate_limited";
    case Err::ManifestInvalid: return "manifest_invalid";
    case Err::SigInvalid: return "sig_invalid";
    case Err::HashMismatch: return "hash_mismatch";
    case Err::SizeInvalid: return "size_invalid";
    case Err::Downgrade: return "downgrade";
    case Err::Flash: return "flash";
    case Err::NoSpace: return "no_space";
    default: return "http";
  }
}

const char* errMsg(Err e) {
  switch (e) {
    case Err::BadJson: return "Geçersiz komut";
    case Err::LineTooLong: return "Satır çok uzun";
    case Err::CfgInvalid: return "Ayar geçersiz";
    case Err::Busy: return "Cihaz meşgul";
    case Err::WifiAuth: return "Wi-Fi şifresi yanlış";
    case Err::WifiNoNet: return "Wi-Fi ağı bulunamadı";
    case Err::WifiTimeout: return "Wi-Fi bağlantısı zaman aşımı";
    case Err::TimeSync: return "Saat eşitlenemedi";
    case Err::Tls: return "Güvenli bağlantı kurulamadı";
    case Err::Http: return "Sunucu hatası";
    case Err::Unauthorized: return "Yetkisiz";
    case Err::RateLimited: return "Çok fazla deneme, sonra tekrar dene";
    case Err::ManifestInvalid: return "Sürüm bilgisi geçersiz";
    case Err::SigInvalid: return "İmza doğrulanamadı";
    case Err::HashMismatch: return "Dosya bozuk (özet uyuşmuyor)";
    case Err::SizeInvalid: return "Dosya boyutu uyuşmuyor";
    case Err::Downgrade: return "Eski sürüm kurulamaz";
    case Err::Flash: return "Flash yazılamadı";
    case Err::NoSpace: return "Yer yetersiz";
    default: return "Hata";
  }
}

void protoBegin() { s_lb.reset(); }

static void writeDoc(JsonDocument& d) {
  serializeJson(d, Serial);
  Serial.print('\n');
}

void emitErrMsg(Err e, const char* msg) {
  JsonDocument d;
  d["t"] = "err";
  d["code"] = errCode(e);
  d["msg"] = msg;
  writeDoc(d);
}

void emitErr(Err e) { emitErrMsg(e, errMsg(e)); }

static const char* stateName(DevState s) {
  switch (s) {
    case DevState::Configured: return "configured";
    case DevState::Installed: return "installed";
    default: return "idle";
  }
}

void emitHello() {
  JsonDocument d;
  d["t"] = "hello";
  d["proto"] = MAKER_PROTO;
  d["loader"] = MAKER_LOADER_VERSION;
  d["chip"] = MAKER_CHIP;
  d["id"] = (const char*)g_dev.id;
  d["mac"] = (const char*)g_dev.mac;
  d["state"] = stateName(storeGetState());
  writeDoc(d);
}

void emitEv(const char* s) {
  JsonDocument d;
  d["t"] = "ev";
  d["s"] = s;
  d["ok"] = true;
  writeDoc(d);
}

void emitEvIp(const char* ip) {
  JsonDocument d;
  d["t"] = "ev";
  d["s"] = "wifi";
  d["ok"] = true;
  d["ip"] = ip;
  writeDoc(d);
}

void emitEvPct(uint8_t pct) {
  JsonDocument d;
  d["t"] = "ev";
  d["s"] = "download";
  d["ok"] = true;
  d["pct"] = pct;
  writeDoc(d);
}

void emitEvDone(const char* version) {
  JsonDocument d;
  d["t"] = "ev";
  d["s"] = "done";
  d["ok"] = true;
  d["version"] = version;
  writeDoc(d);
}

void emitOk(const char* forCmd) {
  JsonDocument d;
  d["t"] = "ok";
  d["for"] = forCmd;
  writeDoc(d);
}

// Meşgulken JSON ayrıştırmadan "hello" komutunu tanı (ESP8266'da TLS sırasında yığın dar).
static bool looksLikeHello(const char* l) {
  return strstr(l, "\"t\":\"hello\"") != nullptr || strstr(l, "\"t\": \"hello\"") != nullptr;
}

void serialPoll(bool busy, LineHandler handler) {
  // Bir çağrıda en çok 512 bayt işle; uzun işlemler aç kalmasın.
  int budget = 512;
  while (budget-- > 0 && Serial.available() > 0) {
    int c = Serial.read();
    if (c < 0) break;
    LineEv ev = s_lb.feed((char)c);
    if (ev == LineEv::Overflow) {
      emitErr(Err::LineTooLong);
    } else if (ev == LineEv::Line) {
      if (busy) {
        if (looksLikeHello(s_lb.line())) emitHello();
        else emitErr(Err::Busy);
        s_lb.reset();
      } else {
        // handler satırı yerinde ayrıştırabilir (ArduinoJson char* üzerinde zero-copy).
        // handler uzun iş YAPMAZ (yalnız ayrıştırır/kaydeder/iş planlar); döndükten sonra
        // satır (parola içerebilir) RAM'den silinir.
        size_t n = s_lb.len();
        if (handler) handler(s_line, n);
        memset(s_line, 0, n + 1);
        s_lb.reset();
        return;  // bir satır/çağrı
      }
    }
  }
}

void pump() {
  serialPoll(true, nullptr);
  yield();
}

}  // namespace mk

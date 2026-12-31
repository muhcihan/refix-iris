// maker_net.cpp — bkz. maker_net.h
#include "maker_net.h"

#include <ArduinoJson.h>
#include <new>
#include <string.h>
#include <time.h>

#include "maker_ca.h"
#include "maker_core.h"

namespace mk {

// ───────────────────────── Wi-Fi ─────────────────────────
#if defined(ARDUINO_ARCH_ESP32)
static volatile uint16_t s_discReason = 0;
static void onWifiDisconnected(WiFiEvent_t event, WiFiEventInfo_t info) {
  (void)event;
  s_discReason = info.wifi_sta_disconnected.reason;
}
#endif

void netBegin() {
  // SDK'nın Wi-Fi bilgisini kendi flash alanına yazmasını kapat: parola yalnız bizim
  // depomuzda dursun ve forget ile silinebilsin.
  WiFi.persistent(false);
#if defined(ESP8266)
  WiFi.setAutoConnect(false);
#endif
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);
#if defined(ARDUINO_ARCH_ESP32)
  WiFi.onEvent(onWifiDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
#endif
}

void wifiOff() { WiFi.disconnect(); }

void wifiEraseSdk() {
#if defined(ESP8266)
  // persistent(true) iken disconnect(true) boş ayarı SDK flash alanına yazar.
  WiFi.persistent(true);
  WiFi.disconnect(true);
  WiFi.persistent(false);
#else
  WiFi.disconnect(true /*wifioff*/, true /*eraseap: NVS'deki SDK kaydını sil*/);
#endif
  WiFi.mode(WIFI_STA);
}

Err wifiConnect(const char* ssid, const char* pass, char ipOut[16]) {
  ipOut[0] = 0;
  WiFi.mode(WIFI_STA);
  if (WiFi.status() == WL_CONNECTED) WiFi.disconnect();
  delay(100);
#if defined(ARDUINO_ARCH_ESP32)
  s_discReason = 0;
#endif
#if defined(ARDUINO_ARCH_ESP32)
  // Bazı ESP32-C3 SuperMini kartlarda anten yüksek vericide sorun çıkarır, bazılarında düşük güçte modem duyulmaz.
  // Her denemede verici gücünü kademeli değiştir (17 -> 8,5 -> 13 dBm); ilk deneme varsayılana yakın.
  static uint8_t s_try = 0;
  static const wifi_power_t kPow[] = {WIFI_POWER_17dBm, WIFI_POWER_8_5dBm, WIFI_POWER_13dBm};
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);   // aynı adlı birden çok erişim noktasında (mesh) en güçlüsünü seç
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  const wifi_power_t pw = kPow[s_try % 3];
  s_try++;
  WiFi.setTxPower(pw);
#endif
  WiFi.begin(ssid, (pass && pass[0]) ? pass : nullptr);
#if defined(ARDUINO_ARCH_ESP32)
  WiFi.setTxPower(pw);  // bazı çekirdek sürümlerinde yalnızca begin()'den sonra uygulanır
#endif
  uint32_t t0 = millis();
  bool sawNoNet = false;
  while (millis() - t0 < MAKER_WIFI_TIMEOUT_MS) {
    wl_status_t st = WiFi.status();
    if (st == WL_CONNECTED) {
      String ip = WiFi.localIP().toString();
      strncpy(ipOut, ip.c_str(), 15);
      ipOut[15] = 0;
      return Err::None;
    }
#if defined(ESP8266)
    if (st == WL_WRONG_PASSWORD) { WiFi.disconnect(); return Err::WifiAuth; }
#else
    uint16_t r = s_discReason;
    if (r == WIFI_REASON_AUTH_FAIL || r == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
        r == WIFI_REASON_HANDSHAKE_TIMEOUT) {
      WiFi.disconnect();
      return Err::WifiAuth;
    }
    if (r == WIFI_REASON_NO_AP_FOUND) sawNoNet = true;
#endif
    if (st == WL_NO_SSID_AVAIL) sawNoNet = true;
    // "ağ yok" durumunu birkaç saniye gördükten sonra erken çık
    if (sawNoNet && millis() - t0 > 6000) { WiFi.disconnect(); return Err::WifiNoNet; }
    pump();
    delay(50);
  }
  WiFi.disconnect();
  return sawNoNet ? Err::WifiNoNet : Err::WifiTimeout;
}

Err timeSync() {
  // TLS sertifika geçerlilik süresi için gerekli (ESP8266 BearSSL ve ESP32 mbedtls).
  if (time(nullptr) > MAKER_TIME_VALID_AFTER) return Err::None;
  configTime(0, 0, "pool.ntp.org", "time.google.com", "time.cloudflare.com");
  uint32_t t0 = millis();
  while (time(nullptr) < MAKER_TIME_VALID_AFTER) {
    if (millis() - t0 > MAKER_NTP_TIMEOUT_MS) return Err::TimeSync;
    pump();
    delay(100);
  }
  return Err::None;
}

static uint8_t mapSec(int i) {
#if defined(ESP8266)
  switch (WiFi.encryptionType(i)) {
    case ENC_TYPE_NONE: return SEC_OPEN;
    case ENC_TYPE_TKIP: return SEC_WPA;
    case ENC_TYPE_CCMP: return SEC_WPA2;
    case ENC_TYPE_AUTO: return SEC_WPA2;  // WPA/WPA2 karışık
    default: return SEC_OTHER;            // WEP vb.
  }
#else
  switch (WiFi.encryptionType(i)) {
    case WIFI_AUTH_OPEN: return SEC_OPEN;
    case WIFI_AUTH_WPA_PSK: return SEC_WPA;
    case WIFI_AUTH_WPA2_PSK: return SEC_WPA2;
    case WIFI_AUTH_WPA_WPA2_PSK: return SEC_WPA2;
    case WIFI_AUTH_WPA3_PSK: return SEC_WPA3;
    case WIFI_AUTH_WPA2_WPA3_PSK: return SEC_WPA3;
    default: return SEC_OTHER;  // WEP, kurumsal (802.1X), WAPI, OWE...
  }
#endif
}

void wifiScanAndEmit() {
  WiFi.mode(WIFI_STA);
  if (WiFi.status() == WL_CONNECTED) WiFi.disconnect();
  delay(50);
  int n = WiFi.scanNetworks(false /*async*/, false /*show_hidden*/);
  if (n < 0) n = 0;
  const int CAP = 48;
  if (n > CAP) n = CAP;
  Net* nets = n ? new (std::nothrow) Net[n] : nullptr;
  size_t m = 0;
  if (nets) {
    for (int i = 0; i < n; i++) {
#if defined(ESP8266)
      if (WiFi.isHidden(i)) continue;
#endif
      String s = WiFi.SSID(i);
      if (s.length() == 0 || s.length() > 32) continue;
      Net& e = nets[m++];
      memset(e.ssid, 0, sizeof(e.ssid));
      memcpy(e.ssid, s.c_str(), s.length());
      e.rssi = (int16_t)WiFi.RSSI(i);
      e.ch = (uint8_t)WiFi.channel(i);
      e.sec = mapSec(i);
    }
    m = netDedupSort(nets, m, MAKER_SCAN_MAX);
  }
  WiFi.scanDelete();

  JsonDocument d;
  d["t"] = "scan";
  JsonArray arr = d["nets"].to<JsonArray>();
  for (size_t i = 0; i < m; i++) {
    JsonObject o = arr.add<JsonObject>();
    o["ssid"] = (const char*)nets[i].ssid;
    o["rssi"] = nets[i].rssi;
    o["sec"] = secName(nets[i].sec);
    o["ch"] = nets[i].ch;
  }
  serializeJson(d, Serial);
  Serial.print('\n');
  delete[] nets;
}

// ───────────────────────── HTTPS ─────────────────────────
Https::Https() {}
Https::~Https() { close(); }

void Https::close() {
  if (cli_) {
    cli_->stop();
    delete cli_;
    cli_ = nullptr;
  }
#if defined(ESP8266)
  delete ta_;  // istemciden SONRA (istemci çapalara işaret eder)
  ta_ = nullptr;
#endif
  status_ = 0;
  contentLength_ = -1;
  remaining_ = 0;
  chunked_ = false;
  chunkLeft_ = 0;
  chunkNeedHdr_ = true;
  done_ = false;
}

bool Https::writeAll(const uint8_t* d, size_t n, uint32_t deadline) {
  size_t off = 0;
  while (off < n) {
    if ((int32_t)(millis() - deadline) > 0) return false;
    if (!cli_->connected()) return false;
    size_t w = cli_->write(d + off, n - off);
    if (w == 0) { pump(); delay(5); continue; }
    off += w;
  }
  return true;
}

// Dönen: >0 bayt, 0 bağlantı kapandı (veri yok), -1 zaman aşımı
int Https::rawRead(uint8_t* buf, size_t cap, uint32_t stallMs) {
  uint32_t t0 = millis();
  for (;;) {
    int a = cli_->available();
    if (a > 0) {
      size_t want = (size_t)a < cap ? (size_t)a : cap;
      int r = cli_->read(buf, want);
      if (r > 0) return r;
    } else if (!cli_->connected()) {
      return 0;
    }
    if (millis() - t0 > stallMs) return -1;
    pump();
    delay(1);
  }
}

bool Https::readLine(char* buf, size_t cap, uint32_t deadline) {
  size_t n = 0;
  for (;;) {
    if ((int32_t)(millis() - deadline) > 0) return false;
    int a = cli_->available();
    if (a <= 0) {
      if (!cli_->connected()) return false;
      pump();
      delay(1);
      continue;
    }
    int c = cli_->read();
    if (c < 0) continue;
    if (c == '\n') {
      if (n > 0 && buf[n - 1] == '\r') n--;
      buf[n] = 0;
      return true;
    }
    if (n + 1 >= cap) return false;  // satır çok uzun
    buf[n++] = (char)c;
  }
}

Err Https::request(const char* method, const char* path, const char* headers, const uint8_t* body, size_t bodyLen) {
  close();

#if defined(ESP8266)
  {
    // PEM PROGMEM'de; X509List için geçici olarak yığına kopyala (DER'e çevirip kendisi tutar).
    size_t n = strlen_P(MAKER_CA_PEM);
    char* pem = (char*)malloc(n + 1);
    if (!pem) return Err::Tls;
    memcpy_P(pem, MAKER_CA_PEM, n + 1);
    ta_ = new (std::nothrow) BearSSL::X509List(pem);
    free(pem);
    if (!ta_ || ta_->getCount() == 0) { close(); return Err::Tls; }
  }
  cli_ = new (std::nothrow) BearSSL::WiFiClientSecure();
  if (!cli_) { close(); return Err::Tls; }
  cli_->setTrustAnchors(ta_);
  // Sunucu MFLN desteklemeyebilir: alma tamponu tam TLS kaydı (16 KB) olmalı. Gönderme küçük.
  cli_->setBufferSizes(16384, 512);
  cli_->setX509Time(time(nullptr));  // NTP eşitlemesinden sonra çağrılır
  cli_->setTimeout(MAKER_HTTP_TIMEOUT_MS);
#else
  cli_ = new (std::nothrow) WiFiClientSecure();
  if (!cli_) return Err::Tls;
  cli_->setCACert(MAKER_CA_PEM);  // pinlenmiş kök; ana makine adı connect(host) ile doğrulanır
  cli_->setHandshakeTimeout(MAKER_HTTP_TIMEOUT_MS / 1000);  // saniye
#endif

  if (!cli_->connect(MAKER_API_HOST, MAKER_API_PORT)) {
    close();
    return Err::Tls;
  }

  static char hdr[768];
  int n = snprintf(hdr, sizeof(hdr),
                   "%s %s HTTP/1.1\r\n"
                   "Host: %s\r\n"
                   "User-Agent: RefixMakerLoader/%s (%s)\r\n"
                   "Accept: application/json, application/octet-stream\r\n"
                   "Accept-Encoding: identity\r\n"
                   "Connection: close\r\n"
                   "%s",
                   method, path, MAKER_API_HOST, MAKER_LOADER_VERSION, MAKER_CHIP, headers ? headers : "");
  if (n > 0 && (size_t)n < sizeof(hdr) && body) {
    n += snprintf(hdr + n, sizeof(hdr) - n, "Content-Type: application/json\r\nContent-Length: %u\r\n",
                  (unsigned)bodyLen);
  }
  if (n > 0 && (size_t)n < sizeof(hdr)) n += snprintf(hdr + n, sizeof(hdr) - n, "\r\n");
  if (n <= 0 || (size_t)n >= sizeof(hdr)) {
    memset(hdr, 0, sizeof(hdr));
    close();
    return Err::Http;
  }
  uint32_t deadline = millis() + MAKER_HTTP_TIMEOUT_MS;
  bool ok = writeAll((const uint8_t*)hdr, (size_t)n, deadline);
  memset(hdr, 0, sizeof(hdr));  // başlıkta jeton var
  if (ok && body && bodyLen) ok = writeAll(body, bodyLen, deadline);
  if (!ok) { close(); return Err::Tls; }

  // Yanıt başlıkları (sınırlı)
  char line[MAKER_HDR_LINE_MAX];
  deadline = millis() + MAKER_HTTP_TIMEOUT_MS;
  if (!readLine(line, sizeof(line), deadline)) { close(); return Err::Http; }
  status_ = httpStatus(line);
  if (status_ < 0) { close(); return Err::Http; }
  bool haveCl = false;
  int count = 0;
  for (;;) {
    if (!readLine(line, sizeof(line), deadline)) { close(); return Err::Http; }
    if (line[0] == 0) break;
    if (++count > MAKER_HDR_COUNT_MAX) { close(); return Err::Http; }
    const char* v;
    if ((v = httpHeader(line, "content-length"))) {
      uint32_t cl;
      if (!parseU32(v, &cl) || cl > 0x7FFFFFFF) { close(); return Err::Http; }
      contentLength_ = (int32_t)cl;
      haveCl = true;
    } else if ((v = httpHeader(line, "transfer-encoding"))) {
      // Yalnızca tek başına "chunked" kabul; gzip vb. aktarım kodlamaları desteklenmez.
      if (!headerHasToken(v, "chunked") || strchr(v, ',')) { close(); return Err::Http; }
      chunked_ = true;
    } else if ((v = httpHeader(line, "content-encoding"))) {
      if (!headerHasToken(v, "identity")) { close(); return Err::Http; }
    }
  }
  if (chunked_) {
    contentLength_ = -1;  // RFC 9112: ikisi birlikteyse chunked geçerli
  } else if (haveCl) {
    remaining_ = (uint32_t)contentLength_;
  }
  return Err::None;
}

int Https::readBody(uint8_t* buf, size_t cap, uint32_t stallMs) {
  if (!cli_) return -1;
  if (done_) return 0;
  if (chunked_) {
    if (chunkNeedHdr_) {
      char l[40];
      if (!readLine(l, sizeof(l), millis() + stallMs)) return -1;
      uint32_t sz;
      if (!parseChunkSize(l, &sz)) return -1;
      if (sz == 0) {
        // trailer başlıkları (en çok 8) ve boş satır
        for (int i = 0; i < 8; i++) {
          if (!readLine(l, sizeof(l), millis() + stallMs)) return -1;
          if (l[0] == 0) { done_ = true; return 0; }
        }
        return -1;
      }
      chunkLeft_ = sz;
      chunkNeedHdr_ = false;
    }
    size_t want = cap < chunkLeft_ ? cap : chunkLeft_;
    int r = rawRead(buf, want, stallMs);
    if (r <= 0) return -1;
    chunkLeft_ -= (uint32_t)r;
    if (chunkLeft_ == 0) {
      char l[8];
      if (!readLine(l, sizeof(l), millis() + stallMs) || l[0] != 0) return -1;
      chunkNeedHdr_ = true;
    }
    return r;
  }
  if (contentLength_ >= 0) {
    if (remaining_ == 0) { done_ = true; return 0; }
    size_t want = cap < remaining_ ? cap : remaining_;
    int r = rawRead(buf, want, stallMs);
    if (r <= 0) return -1;  // erken kapanma = kesik gövde
    remaining_ -= (uint32_t)r;
    return r;
  }
  // Uzunluk yok: bağlantı kapanana dek (Connection: close)
  int r = rawRead(buf, cap, stallMs);
  if (r == 0) { done_ = true; return 0; }
  return r;
}

int Https::readAll(char* buf, size_t cap) {
  if (cap == 0) return -1;
  if (contentLength_ >= 0 && (size_t)contentLength_ > cap - 1) return -1;
  size_t total = 0;
  for (;;) {
    if (total >= cap - 1) {
      // dolu: gövde bitti mi?
      uint8_t probe;
      int r = readBody(&probe, 1, MAKER_HTTP_TIMEOUT_MS);
      if (r == 0) break;
      return -1;
    }
    int r = readBody((uint8_t*)buf + total, cap - 1 - total, MAKER_HTTP_TIMEOUT_MS);
    if (r < 0) return -1;
    if (r == 0) break;
    total += (size_t)r;
  }
  buf[total] = 0;
  return (int)total;
}

}  // namespace mk

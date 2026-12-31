// maker_ota.cpp — bkz. maker_ota.h
//
// Güvenlik sırası (şartname §4):
//   1) manifest biçimi + chip  2) ECDSA imzası (indirmeden ÖNCE)  3) downgrade  4) boyut/yer
//   5) firmware.bin akıtılırken SHA-256  6) boyut + hash birebir (sabit zamanlı)
//   7) yalnızca hepsi geçerse son baytlar yazılır ve Update.end() çağrılır; aksi halde abort.
// Son MAKER_TAIL bayt doğrulamaya kadar flash'a YAZILMAZ: böylece ESP8266'da (public
// Update.abort() yok) güncelleme "bitmemiş" kalır ve end(false) onu güvenle iptal eder.
#include <Arduino.h>
#include <ArduinoJson.h>

#include "maker_config.h"
#include "maker_core.h"
#include "maker_crypto.h"
#include "maker_net.h"
#include "maker_ota.h"
#include "maker_store.h"

#if defined(ESP8266)
#include <Updater.h>
#else
#include <Update.h>
#endif

#include <string.h>

namespace mk {

static const size_t MAKER_TAIL = 64;
static const uint32_t MAKER_FW_MAX = 4UL * 1024UL * 1024UL;

// ───────── manifest ─────────
Err parseManifest(const char* json, size_t len, Manifest& m) {
  memset(&m, 0, sizeof(m));
  JsonDocument d;
  if (deserializeJson(d, json, len, DeserializationOption::NestingLimit(2))) return Err::ManifestInvalid;
  if (!d.is<JsonObject>()) return Err::ManifestInvalid;
  if (!d["v"].is<int>() || d["v"].as<int>() != 1) return Err::ManifestInvalid;
  const char* chip = d["chip"].is<const char*>() ? d["chip"].as<const char*>() : nullptr;
  if (!chip || strcmp(chip, MAKER_CHIP) != 0) return Err::ManifestInvalid;
  const char* ver = d["version"].is<const char*>() ? d["version"].as<const char*>() : nullptr;
  if (!ver || !validVersion(ver)) return Err::ManifestInvalid;
  strcpy(m.version, ver);  // validVersion ≤ 32 garanti eder
  if (!d["build"].is<uint32_t>() || !d["size"].is<uint32_t>()) return Err::ManifestInvalid;
  m.build = d["build"].as<uint32_t>();
  m.size = d["size"].as<uint32_t>();
  if (m.size == 0 || m.size > MAKER_FW_MAX) return Err::ManifestInvalid;
  const char* sha = d["sha256"].is<const char*>() ? d["sha256"].as<const char*>() : nullptr;
  if (!sha || !isHexN(sha, 64, false) || !hexDecodeLower(sha, 64, m.sha, 32)) return Err::ManifestInvalid;
  memcpy(m.shaHex, sha, 65);
  const char* sig = d["sig"].is<const char*>() ? d["sig"].as<const char*>() : nullptr;
  if (!sig) return Err::ManifestInvalid;
  size_t sl = boundedLen(sig, 96);
  if (sl > 96) return Err::ManifestInvalid;
  if (base64Decode(sig, sl, m.sig, sizeof(m.sig)) != 64) return Err::ManifestInvalid;
  return Err::None;
}

bool verifyManifestSig(const Manifest& m) {
  char msg[192];
  int n = buildSignedMessage(msg, sizeof(msg), MAKER_CHIP, m.version, m.build, m.size, m.shaHex);
  if (n < 0) return false;
  uint8_t h[32];
  sha256((const uint8_t*)msg, (size_t)n, h);
  return ecdsaP256Verify(h, m.sig);
}

// ───────── yardımcılar ─────────
static Err mapStatus(int st) {
  if (st == 200) return Err::None;
  if (st == 401 || st == 403) return Err::Unauthorized;
  if (st == 429) return Err::RateLimited;
  return Err::Http;  // 3xx dahil: yönlendirme takip edilmez
}

static void updAbort() {
#if defined(ESP8266)
  // ESP8266 Updater'da public abort() yok. Son baytlar yazılmadığı için güncelleme
  // bitmemiştir; end(false) bu durumda _reset() yapar, eboot komutu YAZMAZ ve false döner.
  if (Update.isRunning()) Update.end(false);
#else
  if (Update.isRunning()) Update.abort();
#endif
}

static bool isRetryable(Err e) {
  return e == Err::WifiTimeout || e == Err::WifiNoNet || e == Err::TimeSync || e == Err::Tls || e == Err::Http;
}

// ───────── adımlar ─────────
static Err stepRegister(const char* nonce, char* token, size_t tokenCap) {
  token[0] = 0;
  char* cfg = (char*)malloc(MAKER_CONFIG_MAX + 1);
  if (!cfg) return Err::Http;
  size_t cl = storeLoadConfig(cfg, MAKER_CONFIG_MAX + 1);
  if (cl == 0) { free(cfg); return Err::CfgInvalid; }

  char* body = nullptr;
  size_t blen = 0;
  {
    JsonDocument d;
    d["proto"] = MAKER_PROTO;
    d["deviceId"] = (const char*)g_dev.id;
    d["chip"] = MAKER_CHIP;
    d["loader"] = MAKER_LOADER_VERSION;
    // config kaydedilmeden önce doğrulanıp kanonik olarak serileştirildi; ham olarak gömülür.
    d["config"] = serialized((const char*)cfg, cl);
    blen = measureJson(d);
    body = (char*)malloc(blen + 1);
    if (body) serializeJson(d, body, blen + 1);
  }
  free(cfg);
  if (!body) return Err::Http;

  char hdr[48];
  snprintf(hdr, sizeof(hdr), "X-Refix-Nonce: %s\r\n", nonce);
  Https h;
  Err e = h.request("POST", "/api/maker/provision", hdr, (const uint8_t*)body, blen);
  free(body);
  if (e != Err::None) return e;
  e = mapStatus(h.status());
  if (e != Err::None) return e;

  char* resp = (char*)malloc(MAKER_RESP_MAX + 1);
  if (!resp) return Err::Http;
  int n = h.readAll(resp, MAKER_RESP_MAX + 1);
  h.close();
  if (n <= 0) { free(resp); return Err::Http; }
  JsonDocument r;
  bool ok = !deserializeJson(r, resp, (size_t)n, DeserializationOption::NestingLimit(2)) && r.is<JsonObject>() &&
            r["ok"].is<bool>() && r["ok"].as<bool>() && r["token"].is<const char*>();
  if (ok) {
    const char* t = r["token"].as<const char*>();
    // 32 bayt HMAC → base64url 43 karakter (dolgusuz). Biraz pay bırak.
    ok = isBase64UrlToken(t, 40, 64) && strlen(t) < tokenCap;
    if (ok) strcpy(token, t);
  }
  memset(resp, 0, MAKER_RESP_MAX + 1);
  free(resp);
  // manifestUrl kullanılmaz: yol sabittir (sunucu başka bir yola/ana makineye yönlendiremez).
  return ok ? Err::None : Err::Http;
}

static void authHeaders(char* out, size_t cap, const char* token, const char* nonce) {
  snprintf(out, cap, "Authorization: Bearer %s\r\nX-Refix-Device: %s\r\nX-Refix-Nonce: %s\r\n", token, g_dev.id,
           nonce);
}

static Err stepManifest(const char* token, const char* nonce, Manifest& m) {
  char hdr[200];
  authHeaders(hdr, sizeof(hdr), token, nonce);
  Https h;
  Err e = h.request("GET", "/api/maker/firmware/" MAKER_CHIP "/manifest.json", hdr, nullptr, 0);
  memset(hdr, 0, sizeof(hdr));
  if (e != Err::None) return e;
  e = mapStatus(h.status());
  if (e != Err::None) return e;
  char* buf = (char*)malloc(MAKER_MANIFEST_MAX + 1);
  if (!buf) return Err::Http;
  int n = h.readAll(buf, MAKER_MANIFEST_MAX + 1);
  h.close();
  if (n <= 0) { free(buf); return n < 0 ? Err::ManifestInvalid : Err::Http; }
  e = parseManifest(buf, (size_t)n, m);
  free(buf);
  if (e != Err::None) return e;
  if (!verifyManifestSig(m)) return Err::SigInvalid;
  if (m.build < storeGetBuild()) return Err::Downgrade;  // eşitse yeniden kurulum serbest
#if defined(ESP8266)
  if (m.size > ESP.getFreeSketchSpace()) return Err::NoSpace;
#endif
  return Err::None;
}

static Err stepDownloadInstall(const char* token, const char* nonce, const Manifest& m, bool sigOk) {
  static uint8_t buf[MAKER_CHUNK];
  static uint8_t tail[MAKER_TAIL];
  const uint32_t hold = m.size < MAKER_TAIL ? m.size : (uint32_t)MAKER_TAIL;
  const uint32_t limit = m.size - hold;  // bu ofsetten sonrası doğrulamaya kadar bekletilir

  char hdr[200];
  authHeaders(hdr, sizeof(hdr), token, nonce);
  Https h;
  Err e = h.request("GET", "/api/maker/firmware/" MAKER_CHIP "/firmware.bin", hdr, nullptr, 0);
  memset(hdr, 0, sizeof(hdr));
  if (e != Err::None) return e;
  e = mapStatus(h.status());
  if (e != Err::None) return e;
  if (h.contentLength() >= 0 && (uint32_t)h.contentLength() != m.size) return Err::SizeInvalid;

  if (!Update.begin(m.size)) return Err::NoSpace;

  Sha256 sha;
  sha.begin();
  uint32_t got = 0;
  int lastPct = -1;
  emitEvPct(0);
  while (got < m.size) {
    uint32_t want = m.size - got;
    if (want > MAKER_CHUNK) want = MAKER_CHUNK;
    int r = h.readBody(buf, want, MAKER_STALL_TIMEOUT_MS);
    if (r < 0) { updAbort(); return Err::Http; }
    if (r == 0) { updAbort(); return Err::SizeInvalid; }  // gövde erken bitti
    sha.update(buf, (size_t)r);
    // [got, got+r) aralığını limit'e göre böl
    uint32_t a = got, b = got + (uint32_t)r;
    if (a < limit) {
      uint32_t wEnd = b < limit ? b : limit;
      size_t wl = (size_t)(wEnd - a);
      if (Update.write(buf, wl) != wl) { updAbort(); return Err::Flash; }
    }
    if (b > limit) {
      uint32_t s = a > limit ? a : limit;
      memcpy(tail + (s - limit), buf + (s - a), (size_t)(b - s));
    }
    got = b;
    int pct = (int)((uint64_t)got * 100 / m.size);
    if (pct >= lastPct + 5 || (pct == 100 && lastPct != 100)) {
      lastPct = pct;
      emitEvPct((uint8_t)pct);
    }
  }
  // Fazla veri var mı? (Content-Length/chunked ise hemen 0 döner)
  {
    uint8_t probe;
    if (h.readBody(&probe, 1, 2000) > 0) { updAbort(); return Err::SizeInvalid; }
  }
  h.close();

  uint8_t digest[32];
  sha.finish(digest);
  if (got != m.size) { updAbort(); return Err::SizeInvalid; }
  if (!ctEqual(digest, m.sha, 32)) { updAbort(); return Err::HashMismatch; }
  // İmza manifest adımında doğrulandı; savunma amaçlı bayrak ve yeniden doğrulama.
  if (!sigOk || !verifyManifestSig(m)) { updAbort(); return Err::SigInvalid; }
  emitEv("verify");

  // Yalnızca şimdi: son baytları yaz ve kurulumu tamamla.
  if (Update.write(tail, hold) != hold) { updAbort(); return Err::Flash; }
  if (!Update.end(false)) { updAbort(); return Err::Flash; }
  emitEv("install");
  return Err::None;
}

Err installOnce(const char* nonce) {
  char ssid[33], pass[64], ip[16];
  if (!storeLoadWifi(ssid, sizeof(ssid), pass, sizeof(pass))) return Err::CfgInvalid;
  Err e = wifiConnect(ssid, pass, ip);
  memset(pass, 0, sizeof(pass));
  memset(ssid, 0, sizeof(ssid));
  if (e != Err::None) return e;
  emitEvIp(ip);

  e = timeSync();
  if (e != Err::None) return e;

  char token[72];
  e = stepRegister(nonce, token, sizeof(token));
  if (e != Err::None) { memset(token, 0, sizeof(token)); return e; }
  emitEv("register");

  Manifest m;
  e = stepManifest(token, nonce, m);
  if (e != Err::None) { memset(token, 0, sizeof(token)); return e; }
  emitEv("manifest");

  e = stepDownloadInstall(token, nonce, m, true);
  memset(token, 0, sizeof(token));
  if (e != Err::None) return e;

  // Başarı: yeni build kalıcı (downgrade koruması), durum "installed".
  storeSetBuild(m.build);
  storeSetState(DevState::Installed);
  emitEvDone(m.version);
  return Err::None;
}

Err installWithRetries(const char* nonce) {
  Err e = Err::Http;
  for (int attempt = 1; attempt <= MAKER_MAX_ATTEMPTS; attempt++) {
    e = installOnce(nonce);
    if (e == Err::None || !isRetryable(e)) break;
    if (attempt < MAKER_MAX_ATTEMPTS) {
      wifiOff();
      uint32_t t0 = millis();
      while (millis() - t0 < 2000UL * attempt) { pump(); delay(20); }
    }
  }
  return e;
}

}  // namespace mk

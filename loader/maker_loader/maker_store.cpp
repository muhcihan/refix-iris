// maker_store.cpp — bkz. maker_store.h
#include <Arduino.h>

#include "maker_store.h"

#include <string.h>

#if defined(ESP8266)
#include <LittleFS.h>
#else
#include <Preferences.h>
#endif

namespace mk {

#if defined(ARDUINO_ARCH_ESP32)
// ───────────────────────── ESP32: NVS ─────────────────────────
static const char* NS = "rfx-maker";  // ≤ 15 karakter

static bool withPrefs(bool ro, bool (*fn)(Preferences&, void*), void* arg) {
  Preferences p;
  if (!p.begin(NS, ro)) return false;
  bool r = fn(p, arg);
  p.end();
  return r;
}

bool storeBegin() {
  Preferences p;
  // Ad alanı yoksa oluşturulsun diye bir kez yazılabilir açılır.
  bool ok = p.begin(NS, false);
  if (ok) p.end();
  return ok;
}

struct WifiArg { const char* ssid; const char* pass; char* ossid; size_t ossidCap; char* opass; size_t opassCap; };

bool storeSaveWifi(const char* ssid, const char* pass) {
  WifiArg a{ssid, pass, nullptr, 0, nullptr, 0};
  return withPrefs(false, [](Preferences& p, void* v) {
    WifiArg* a = (WifiArg*)v;
    bool ok = p.putString("ssid", a->ssid) == strlen(a->ssid);
    // Boş parola (açık ağ) için putString 0 döner; ayrıca kontrol et.
    size_t pl = strlen(a->pass);
    ok = ok && (p.putString("pass", a->pass) == pl);
    return ok;
  }, &a);
}

bool storeLoadWifi(char* ssid, size_t ssidCap, char* pass, size_t passCap) {
  WifiArg a{nullptr, nullptr, ssid, ssidCap, pass, passCap};
  ssid[0] = 0;
  pass[0] = 0;
  return withPrefs(true, [](Preferences& p, void* v) {
    WifiArg* a = (WifiArg*)v;
    if (!p.isKey("ssid")) return false;
    size_t n = p.getString("ssid", a->ossid, a->ossidCap);
    if (n == 0 || a->ossid[0] == 0) return false;
    if (p.isKey("pass")) p.getString("pass", a->opass, a->opassCap);
    return true;
  }, &a);
}

struct BufArg { const char* in; size_t len; char* out; size_t cap; size_t got; };

bool storeSaveConfig(const char* json, size_t len) {
  BufArg a{json, len, nullptr, 0, 0};
  return withPrefs(false, [](Preferences& p, void* v) {
    BufArg* a = (BufArg*)v;
    return p.putString("config", a->in) == a->len;
  }, &a);
}

size_t storeLoadConfig(char* buf, size_t cap) {
  BufArg a{nullptr, 0, buf, cap, 0};
  buf[0] = 0;
  withPrefs(true, [](Preferences& p, void* v) {
    BufArg* a = (BufArg*)v;
    if (!p.isKey("config")) return false;
    // getString(key, buf, maxLen): maxLen sonlandırıcı dahil; sığmazsa 0 döner.
    size_t n = p.getString("config", a->out, a->cap);
    if (n == 0) { a->out[0] = 0; return false; }
    a->got = strnlen(a->out, a->cap);
    return true;
  }, &a);
  return a.got;
}

bool storeSaveAiKey(const char* key) {
  size_t kl = strlen(key);
  return withPrefs(false, [](Preferences& p, void* v) {
    const char* k = (const char*)v;
    return p.putString("aikey", k) == strlen(k);
  }, (void*)key) && kl > 0;
}

bool storeHasAiKey() {
  bool r = false;
  withPrefs(true, [](Preferences& p, void* x) { *(bool*)x = p.isKey("aikey"); return true; }, &r);
  return r;
}

bool storeSetState(DevState s) {
  uint8_t v = (uint8_t)s;
  return withPrefs(false, [](Preferences& p, void* x) { return p.putUChar("state", *(uint8_t*)x) == 1; }, &v);
}

DevState storeGetState() {
  uint8_t v = 0;
  withPrefs(true, [](Preferences& p, void* x) { *(uint8_t*)x = p.getUChar("state", 0); return true; }, &v);
  return v <= 2 ? (DevState)v : DevState::Idle;
}

bool storeSetBuild(uint32_t build) {
  return withPrefs(false, [](Preferences& p, void* x) { return p.putUInt("build", *(uint32_t*)x) == 4; }, &build);
}

uint32_t storeGetBuild() {
  uint32_t v = 0;
  withPrefs(true, [](Preferences& p, void* x) { *(uint32_t*)x = p.getUInt("build", 0); return true; }, &v);
  return v;
}

bool storeForget() {
  return withPrefs(false, [](Preferences& p, void*) {
    // Anahtar yoksa remove false döner; bu hata değil.
    p.remove("ssid");
    p.remove("pass");
    p.remove("config");
    p.remove("aikey");
    p.remove("state");
    return !p.isKey("ssid") && !p.isKey("pass") && !p.isKey("config");
  }, nullptr);
}

#else
// ───────────────────────── ESP8266: LittleFS ─────────────────────────
static bool g_fsOk = false;

static bool writeFile(const char* path, const uint8_t* d, size_t n) {
  if (!g_fsOk) return false;
  File f = LittleFS.open(path, "w");
  if (!f) return false;
  size_t w = n ? f.write(d, n) : 0;
  f.close();
  return w == n;
}

static int readFile(const char* path, uint8_t* d, size_t cap) {
  if (!g_fsOk || !LittleFS.exists(path)) return -1;
  File f = LittleFS.open(path, "r");
  if (!f) return -1;
  size_t sz = f.size();
  if (sz > cap) { f.close(); return -1; }
  size_t r = f.read(d, sz);
  f.close();
  return r == sz ? (int)sz : -1;
}

bool storeBegin() {
  // LittleFS.begin() bağlanamazsa varsayılan olarak biçimlendirir (FSConfig autoFormat).
  g_fsOk = LittleFS.begin();
  if (g_fsOk && !LittleFS.exists("/maker")) LittleFS.mkdir("/maker");
  return g_fsOk;
}

bool storeSaveWifi(const char* ssid, const char* pass) {
  return writeFile("/maker/ssid", (const uint8_t*)ssid, strlen(ssid)) &&
         writeFile("/maker/pass", (const uint8_t*)pass, strlen(pass));
}

bool storeLoadWifi(char* ssid, size_t ssidCap, char* pass, size_t passCap) {
  ssid[0] = 0;
  pass[0] = 0;
  int n = readFile("/maker/ssid", (uint8_t*)ssid, ssidCap - 1);
  if (n <= 0) { ssid[0] = 0; return false; }
  ssid[n] = 0;
  int m = readFile("/maker/pass", (uint8_t*)pass, passCap - 1);
  pass[m > 0 ? m : 0] = 0;
  return true;
}

bool storeSaveConfig(const char* json, size_t len) {
  return writeFile("/maker/config.json", (const uint8_t*)json, len);
}

size_t storeLoadConfig(char* buf, size_t cap) {
  int n = readFile("/maker/config.json", (uint8_t*)buf, cap - 1);
  if (n <= 0) { buf[0] = 0; return 0; }
  buf[n] = 0;
  return (size_t)n;
}

bool storeSaveAiKey(const char*) { return false; }
bool storeHasAiKey() { return false; }

bool storeSetState(DevState s) {
  uint8_t v = (uint8_t)s;
  return writeFile("/maker/state", &v, 1);
}

DevState storeGetState() {
  uint8_t v = 0;
  if (readFile("/maker/state", &v, 1) != 1) return DevState::Idle;
  return v <= 2 ? (DevState)v : DevState::Idle;
}

bool storeSetBuild(uint32_t build) {
  uint8_t b[4] = {(uint8_t)build, (uint8_t)(build >> 8), (uint8_t)(build >> 16), (uint8_t)(build >> 24)};
  return writeFile("/maker/build", b, 4);
}

uint32_t storeGetBuild() {
  uint8_t b[4];
  if (readFile("/maker/build", b, 4) != 4) return 0;
  return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

bool storeForget() {
  if (!g_fsOk) return false;
  // Parolanın üzerine önce sıfır yaz (LittleFS kopyala-yaz yaptığı için eski blok
  // fiziksel olarak hemen silinmeyebilir; bu yalnızca en iyi çaba).
  if (LittleFS.exists("/maker/pass")) {
    uint8_t z[64] = {0};
    writeFile("/maker/pass", z, sizeof(z));
  }
  LittleFS.remove("/maker/ssid");
  LittleFS.remove("/maker/pass");
  LittleFS.remove("/maker/config.json");
  LittleFS.remove("/maker/state");
  return !LittleFS.exists("/maker/ssid") && !LittleFS.exists("/maker/pass") && !LittleFS.exists("/maker/config.json");
}

#endif

}  // namespace mk

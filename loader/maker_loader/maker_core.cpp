// maker_core.cpp — saf yardımcılar (bkz. maker_core.h). Arduino başlığı içermez.
#include "maker_core.h"

#include <stdio.h>
#include <string.h>

namespace mk {

// ───────── LineBuf ─────────
LineEv LineBuf::feed(char c) {
  if (c == '\r') return LineEv::None;
  if (c == '\n') {
    if (overflow_) {
      reset();
      return LineEv::Overflow;
    }
    buf_[len_] = 0;
    // Şartname: "{ ile başlamayan satırlar yok sayılır".
    // Line durumunda satır korunur; çağıran line()/len() okuyup reset() çağırır.
    if (len_ > 0 && buf_[0] == '{') return LineEv::Line;
    reset();
    return LineEv::Ignored;
  }
  if (overflow_) return LineEv::None;
  if (len_ >= cap_) {
    overflow_ = true;
    len_ = 0;
    return LineEv::None;
  }
  buf_[len_++] = c;
  return LineEv::None;
}

// ───────── bayt / metin ─────────
bool ctEqual(const uint8_t* a, const uint8_t* b, size_t n) {
  volatile uint8_t acc = 0;
  for (size_t i = 0; i < n; i++) acc |= (uint8_t)(a[i] ^ b[i]);
  return acc == 0;
}

void hexEncode(const uint8_t* in, size_t n, char* out) {
  static const char H[] = "0123456789abcdef";
  for (size_t i = 0; i < n; i++) {
    out[2 * i] = H[in[i] >> 4];
    out[2 * i + 1] = H[in[i] & 15];
  }
  out[2 * n] = 0;
}

static int hexVal(char c, bool allowUpper) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (allowUpper && c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool hexDecodeLower(const char* in, size_t inLen, uint8_t* out, size_t n) {
  if (!in || inLen != 2 * n) return false;
  for (size_t i = 0; i < n; i++) {
    int h = hexVal(in[2 * i], false), l = hexVal(in[2 * i + 1], false);
    if (h < 0 || l < 0) return false;
    out[i] = (uint8_t)((h << 4) | l);
  }
  return true;
}

bool isHexN(const char* s, size_t n, bool allowUpper) {
  if (!s) return false;
  for (size_t i = 0; i < n; i++)
    if (hexVal(s[i], allowUpper) < 0) return false;  // s[i]==0 da burada reddedilir
  return s[n] == 0;
}

static int b64Val(char c) {
  if (c >= 'A' && c <= 'Z') return c - 'A';
  if (c >= 'a' && c <= 'z') return c - 'a' + 26;
  if (c >= '0' && c <= '9') return c - '0' + 52;
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

int base64Decode(const char* in, size_t inLen, uint8_t* out, size_t cap) {
  if (!in) return -1;
  // Dolgu: en çok 2 '=', yalnızca sonda; dolgu varsa toplam uzunluk 4'ün katı olmalı.
  size_t pad = 0;
  while (inLen > 0 && in[inLen - 1] == '=' && pad < 3) { inLen--; pad++; }
  if (pad > 2) return -1;
  if (pad && ((inLen + pad) % 4) != 0) return -1;
  if (inLen % 4 == 1) return -1;
  if (pad && ((4 - inLen % 4) % 4) != pad) return -1;
  size_t outLen = inLen / 4 * 3 + (inLen % 4 ? inLen % 4 - 1 : 0);
  if (outLen > cap) return -1;
  uint32_t acc = 0;
  int bits = 0;
  size_t o = 0;
  for (size_t i = 0; i < inLen; i++) {
    int v = b64Val(in[i]);
    if (v < 0) return -1;
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out[o++] = (uint8_t)(acc >> bits);
    }
  }
  // Kalan bitler sıfır olmalı (kanonik kodlama)
  if (bits > 0 && (acc & ((1u << bits) - 1)) != 0) return -1;
  return (int)o;
}

bool isBase64UrlToken(const char* s, size_t minLen, size_t maxLen) {
  if (!s) return false;
  size_t n = 0;
  for (; s[n]; n++) {
    if (n >= maxLen) return false;
    char c = s[n];
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
    if (!ok) return false;
  }
  return n >= minLen;
}

size_t boundedLen(const char* s, size_t max) {
  if (!s) return 0;
  size_t n = 0;
  while (n <= max && s[n]) n++;
  return n;
}

// ───────── doğrulayıcılar ─────────
bool validVersion(const char* s) {
  size_t n = boundedLen(s, 32);
  if (n == 0 || n > 32) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '+' || c == '-';
    if (!ok) return false;  // '|' imza dizesini bozamasın
  }
  return true;
}

bool validName(const char* s) {
  size_t n = boundedLen(s, 24);
  if (n == 0 || n > 24) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == ' ' || c == '_' || c == '-';
    if (!ok) return false;
  }
  return true;
}

bool validIdent(const char* s, size_t maxLen) {
  size_t n = boundedLen(s, maxLen);
  if (n == 0 || n > maxLen) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || c == '-' || c == '_';
    if (!ok) return false;
  }
  return true;
}

bool validPinKey(const char* s) {
  // Sunucu kesin doğrulamayı yapar; burada yalnızca kontrol karakteri ve uzunluk.
  size_t n = boundedLen(s, 24);
  if (n == 0 || n > 24) return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x20 || c == 0x7f || c == '"' || c == '\\') return false;
  }
  return true;
}

bool validSsid(const char* s) {
  size_t n = boundedLen(s, 32);
  return n >= 1 && n <= 32;
}

bool validAiKey(const char* s) {
  if (!s) return false;
  size_t n = strnlen(s, 205);
  if (n < 16 || n > 200 || strncmp(s, "sk-or-", 6) != 0) return false;
  for (size_t i = 6; i < n; i++) {
    char c = s[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-')) return false;
  }
  return true;
}

bool validPass(const char* s) {
  if (!s) return false;
  size_t n = boundedLen(s, 63);
  if (n == 0) return true;  // açık ağ
  if (n < 8 || n > 63) return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x20 || c > 0x7e) return false;  // WPA parolası: yazdırılabilir ASCII
  }
  return true;
}

static bool ieq(const char* a, const char* b) {
  for (;; a++, b++) {
    char x = *a, y = *b;
    if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
    if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
    if (x != y) return false;
    if (!x) return true;
  }
}

bool isForbiddenKey(const char* k) {
  if (!k) return false;
  static const char* const BAD[] = {"ssid", "pass", "password", "psk", "key", "token"};
  for (const char* b : BAD)
    if (ieq(k, b)) return true;
  return false;
}

// ───────── imza dizesi ─────────
int buildSignedMessage(char* out, size_t cap, const char* chip, const char* version,
                       uint32_t build, uint32_t size, const char* sha256hex) {
  if (!out || !chip || !version || !sha256hex) return -1;
  if (!validIdent(chip, 16) || !validVersion(version) || !isHexN(sha256hex, 64, false)) return -1;
  int n = snprintf(out, cap, "refix-maker-fw|v1|%s|%s|%lu|%lu|%s", chip, version,
                   (unsigned long)build, (unsigned long)size, sha256hex);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

void formatMac(const uint8_t mac[6], char out[18]) {
  static const char H[] = "0123456789abcdef";
  for (int i = 0; i < 6; i++) {
    out[i * 3] = H[mac[i] >> 4];
    out[i * 3 + 1] = H[mac[i] & 15];
    out[i * 3 + 2] = (i < 5) ? ':' : 0;
  }
}

int buildIdInput(char* out, size_t cap, const char* chip, const char* macStr) {
  int n = snprintf(out, cap, "refix-maker|%s|%s", chip, macStr);
  if (n < 0 || (size_t)n >= cap) return -1;
  return n;
}

// ───────── Wi-Fi taraması ─────────
const char* secName(uint8_t sec) {
  switch (sec) {
    case SEC_OPEN: return "open";
    case SEC_WPA: return "wpa";
    case SEC_WPA2: return "wpa2";
    case SEC_WPA3: return "wpa3";
    default: return "other";
  }
}

size_t netDedupSort(Net* nets, size_t n, size_t maxOut) {
  // 1) boş SSID at, 2) tekilleştir (en güçlüsü kalır)
  size_t w = 0;
  for (size_t i = 0; i < n; i++) {
    nets[i].ssid[32] = 0;
    if (nets[i].ssid[0] == 0) continue;
    size_t j = 0;
    for (; j < w; j++)
      if (strcmp(nets[j].ssid, nets[i].ssid) == 0) break;
    if (j < w) {
      if (nets[i].rssi > nets[j].rssi) nets[j] = nets[i];
    } else {
      if (w != i) nets[w] = nets[i];
      w++;
    }
  }
  // 3) ekleme sıralaması, rssi azalan (n ≤ ~64; kararlı)
  for (size_t i = 1; i < w; i++) {
    Net t = nets[i];
    size_t j = i;
    while (j > 0 && nets[j - 1].rssi < t.rssi) {
      nets[j] = nets[j - 1];
      j--;
    }
    nets[j] = t;
  }
  return w < maxOut ? w : maxOut;
}

// ───────── HTTP ─────────
int httpStatus(const char* line) {
  if (!line || strncmp(line, "HTTP/1.", 7) != 0) return -1;
  if (line[7] != '0' && line[7] != '1') return -1;
  if (line[8] != ' ') return -1;
  const char* p = line + 9;
  if (p[0] < '1' || p[0] > '5' || p[1] < '0' || p[1] > '9' || p[2] < '0' || p[2] > '9') return -1;
  if (p[3] != 0 && p[3] != ' ') return -1;
  return (p[0] - '0') * 100 + (p[1] - '0') * 10 + (p[2] - '0');
}

const char* httpHeader(const char* line, const char* name) {
  if (!line || !name) return nullptr;
  size_t i = 0;
  for (; name[i]; i++) {
    char x = line[i], y = name[i];
    if (!x) return nullptr;
    if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
    if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
    if (x != y) return nullptr;
  }
  if (line[i] != ':') return nullptr;
  const char* v = line + i + 1;
  while (*v == ' ' || *v == '\t') v++;
  return v;
}

bool parseU32(const char* s, uint32_t* out) {
  if (!s || !out) return false;
  uint64_t v = 0;
  size_t i = 0;
  if (s[0] < '0' || s[0] > '9') return false;
  for (; s[i] >= '0' && s[i] <= '9'; i++) {
    v = v * 10 + (uint64_t)(s[i] - '0');
    if (v > 0xFFFFFFFFull || i > 10) return false;
  }
  for (; s[i]; i++)
    if (s[i] != ' ' && s[i] != '\t') return false;
  *out = (uint32_t)v;
  return true;
}

bool parseChunkSize(const char* s, uint32_t* out) {
  if (!s || !out) return false;
  uint32_t v = 0;
  size_t i = 0;
  for (; s[i]; i++) {
    int h = hexVal(s[i], true);
    if (h < 0) break;
    if (i >= 7) return false;  // ≤ 0x0FFFFFFF
    v = (v << 4) | (uint32_t)h;
  }
  if (i == 0) return false;
  while (s[i] == ' ' || s[i] == '\t') i++;
  if (s[i] != 0 && s[i] != ';') return false;
  *out = v;
  return true;
}

bool headerHasToken(const char* value, const char* token) {
  if (!value || !token) return false;
  size_t tl = strlen(token);
  const char* p = value;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ',') p++;
    const char* s = p;
    while (*p && *p != ',') p++;
    const char* e = p;
    while (e > s && (e[-1] == ' ' || e[-1] == '\t')) e--;
    if ((size_t)(e - s) == tl) {
      bool eq = true;
      for (size_t i = 0; i < tl; i++) {
        char x = s[i], y = token[i];
        if (x >= 'A' && x <= 'Z') x = (char)(x + 32);
        if (y >= 'A' && y <= 'Z') y = (char)(y + 32);
        if (x != y) { eq = false; break; }
      }
      if (eq) return true;
    }
  }
  return false;
}

}  // namespace mk

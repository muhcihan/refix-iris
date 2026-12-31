// maker_core.h — Arduino'ya bağımlı olmayan saf yardımcılar.
// Ana makinede g++ ile birim test edilir (test/). Burada ağ, flash, seri port YOK.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace mk {

// ───────── Seri satır toplayıcı ─────────
// Bayt bayt beslenir. '\n' ile biten satırı verir. '\r' atılır.
// Satır cap'i aşarsa satır sonuna kadar her şey atılır ve tek bir Overflow döner.
// '{' ile başlamayan satırlar (önyükleme günlüğü vb.) Ignored döner.
enum class LineEv : uint8_t { None, Line, Ignored, Overflow };

class LineBuf {
 public:
  LineBuf(char* buf, size_t cap) : buf_(buf), cap_(cap) {}
  LineEv feed(char c);
  const char* line() const { return buf_; }
  size_t len() const { return len_; }
  void reset() { len_ = 0; overflow_ = false; if (cap_) buf_[0] = 0; }

 private:
  char* buf_;
  size_t cap_;          // içerik kapasitesi; buf en az cap_+1 bayt olmalı
  size_t len_ = 0;
  bool overflow_ = false;
};

// ───────── Bayt / metin ─────────
// Sabit zamanlı karşılaştırma (uzunluk gizli değil, içerik gizli).
bool ctEqual(const uint8_t* a, const uint8_t* b, size_t n);
void hexEncode(const uint8_t* in, size_t n, char* out);           // out: 2n+1, küçük harf
// Yalnızca küçük harf hex kabul eder (şartname: sha256 küçük harf). Uzunluk 2*n olmalı.
bool hexDecodeLower(const char* in, size_t inLen, uint8_t* out, size_t n);
bool isHexN(const char* s, size_t n, bool allowUpper);            // tam n karakter hex mi
// Standart base64 (RFC 4648 §4), '=' dolgusu isteğe bağlı ama varsa doğru olmalı.
// Dönen: çözülen bayt sayısı, hata için -1.
int base64Decode(const char* in, size_t inLen, uint8_t* out, size_t cap);
bool isBase64UrlToken(const char* s, size_t minLen, size_t maxLen);
size_t boundedLen(const char* s, size_t max);                    // max+1 dönerse uzun

// ───────── Doğrulayıcılar ─────────
bool validVersion(const char* s);      // 1..32, [0-9A-Za-z.+-]
bool validName(const char* s);         // 1..24, [A-Za-z0-9 _-]
bool validIdent(const char* s, size_t maxLen);   // board/modül id: 1..maxLen, [a-z0-9-]
bool validPinKey(const char* s);       // sinyal adı: 1..16, [A-Za-z0-9_ +/.-] ve Türkçe UTF-8 harfler
bool validSsid(const char* s);         // 1..32 bayt
bool validAiKey(const char* s);       // Iris: "sk-or-" + [A-Za-z0-9_-], 16..200 bayt
bool validPass(const char* s);         // "" ya da 8..63 bayt yazdırılabilir ASCII
bool isForbiddenKey(const char* k);    // ssid/pass/password/psk/key/token (büyük-küçük duyarsız)

// ───────── İmzalanan dize (şartname §4) ─────────
// "refix-maker-fw|v1|<chip>|<version>|<build>|<size>|<sha256hex>"
// Dönen: uzunluk; sığmazsa ya da alan geçersizse -1.
int buildSignedMessage(char* out, size_t cap, const char* chip, const char* version,
                       uint32_t build, uint32_t size, const char* sha256hex);

// Cihaz kimliği girdisi: "refix-maker|<chip>|<mac>" ; mac "aa:bb:cc:dd:ee:ff"
void formatMac(const uint8_t mac[6], char out[18]);
int buildIdInput(char* out, size_t cap, const char* chip, const char* macStr);

// ───────── Wi-Fi taraması ─────────
enum Sec : uint8_t { SEC_OPEN = 0, SEC_WPA, SEC_WPA2, SEC_WPA3, SEC_OTHER };
const char* secName(uint8_t sec);
struct Net {
  char ssid[33];
  int16_t rssi;
  uint8_t ch;
  uint8_t sec;
};
// Boş SSID'leri atar, aynı SSID'den en güçlüsünü bırakır, rssi'ye göre azalan sıralar,
// en çok maxOut bırakır. Dönen: kalan öğe sayısı (dizinin başında).
size_t netDedupSort(Net* nets, size_t n, size_t maxOut);

// ───────── HTTP yardımcıları ─────────
// "HTTP/1.1 200 OK" → 200 ; geçersizse -1
int httpStatus(const char* line);
// "Name: value" satırında ad büyük-küçük duyarsız eşleşirse value'nun başını döner, değilse nullptr.
const char* httpHeader(const char* line, const char* name);
// Ondalık uint32 (taşma ve boşluk sonrası çöp reddedilir). Sondaki boşluklara izin verilir.
bool parseU32(const char* s, uint32_t* out);
// Chunk boyutu satırı: hex [;uzantı] → değer; geçersiz/çok büyükse false.
bool parseChunkSize(const char* s, uint32_t* out);
// Değer listesinde (virgüllü) token var mı (büyük-küçük duyarsız), ör. "chunked".
bool headerHasToken(const char* value, const char* token);

}  // namespace mk

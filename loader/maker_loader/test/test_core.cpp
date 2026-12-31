// Ana makine birim testleri: maker_core (bağımlılıksız saf fonksiyonlar).
// Çalıştır: maker_loader/test/run_tests.sh
#include <stdio.h>
#include <string.h>

#include "../maker_core.h"

using namespace mk;

static int g_fail = 0, g_n = 0;
#define CHECK(c)                                                    \
  do {                                                              \
    g_n++;                                                          \
    if (!(c)) {                                                     \
      g_fail++;                                                     \
      fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
    }                                                               \
  } while (0)

static void feedStr(LineBuf& lb, const char* s, LineEv* last, int* lines, int* ign, int* ovf) {
  for (const char* p = s; *p; p++) {
    LineEv e = lb.feed(*p);
    if (e == LineEv::Line) { (*lines)++; lb.reset(); }
    if (e == LineEv::Ignored) (*ign)++;
    if (e == LineEv::Overflow) (*ovf)++;
    if (e != LineEv::None) *last = e;
  }
}

static void testLineBuf() {
  char buf[16 + 1];
  LineBuf lb(buf, 16);
  LineEv last = LineEv::None;
  int lines = 0, ign = 0, ovf = 0;
  // CRLF, önyükleme günlüğü, normal satır
  feedStr(lb, "ets Jun  8 2016\r\n{\"t\":\"hello\"}\r\n", &last, &lines, &ign, &ovf);
  CHECK(lines == 1 && ign == 1 && ovf == 0);
  // tam 16 bayt: kabul
  lines = ign = ovf = 0;
  for (int i = 0; i < 16; i++) {
    LineEv e = lb.feed(i == 0 ? '{' : 'a');
    CHECK(e == LineEv::None);
  }
  CHECK(lb.feed('\n') == LineEv::Line);
  CHECK(lb.len() == 16 && buf[0] == '{' && buf[16] == 0);
  lb.reset();
  // 17 bayt: taşma, tek Overflow, sonra normal devam
  for (int i = 0; i < 40; i++) lb.feed(i == 0 ? '{' : 'b');
  CHECK(lb.feed('\n') == LineEv::Overflow);
  feedStr(lb, "{\"t\":\"x\"}\n", &last, &lines, &ign, &ovf);
  CHECK(lines == 1 && ovf == 0);
  // boş satır yok sayılır
  CHECK(lb.feed('\n') == LineEv::Ignored);
}

static void testHex() {
  uint8_t in[3] = {0x00, 0xab, 0xff};
  char out[7];
  hexEncode(in, 3, out);
  CHECK(strcmp(out, "00abff") == 0);
  uint8_t d[3];
  CHECK(hexDecodeLower("00abff", 6, d, 3) && memcmp(d, in, 3) == 0);
  CHECK(!hexDecodeLower("00ABFF", 6, d, 3));  // büyük harf reddedilir (sha256 küçük harf)
  CHECK(!hexDecodeLower("00abf", 5, d, 3));
  CHECK(isHexN("0123456789abcdef", 16, false));
  CHECK(isHexN("0123456789ABCDEF", 16, true));
  CHECK(!isHexN("0123456789ABCDEF", 16, false));
  CHECK(!isHexN("0123456789abcde", 16, false));    // kısa
  CHECK(!isHexN("0123456789abcdef0", 16, false));  // uzun
}

static void testCt() {
  uint8_t a[4] = {1, 2, 3, 4}, b[4] = {1, 2, 3, 4}, c[4] = {1, 2, 3, 5};
  CHECK(ctEqual(a, b, 4));
  CHECK(!ctEqual(a, c, 4));
  CHECK(ctEqual(a, c, 3));
}

static void testB64() {
  uint8_t o[80];
  CHECK(base64Decode("", 0, o, sizeof o) == 0);
  CHECK(base64Decode("Zg==", 4, o, sizeof o) == 1 && o[0] == 'f');
  CHECK(base64Decode("Zg", 2, o, sizeof o) == 1 && o[0] == 'f');  // dolgusuz
  CHECK(base64Decode("Zm9vYmFy", 8, o, sizeof o) == 6 && memcmp(o, "foobar", 6) == 0);
  CHECK(base64Decode("Zm9vYg==", 8, o, sizeof o) == 4 && memcmp(o, "foob", 4) == 0);
  CHECK(base64Decode("Zh==", 4, o, sizeof o) == -1);   // kanonik değil (artık bit)
  CHECK(base64Decode("Zg=", 3, o, sizeof o) == -1);    // yanlış dolgu
  CHECK(base64Decode("Z===", 4, o, sizeof o) == -1);
  CHECK(base64Decode("Zm9v-mFy", 8, o, sizeof o) == -1);  // url alfabesi değil
  CHECK(base64Decode("Zm9vYmFy", 8, o, 5) == -1);        // kapasite
  // 64 bayt → 88 karakter
  char s[89];
  memset(s, 'A', 86);
  s[86] = '=';
  s[87] = '=';
  s[88] = 0;
  CHECK(base64Decode(s, 88, o, 64) == 64);
  CHECK(isBase64UrlToken("abcDEF012-_", 5, 20));
  CHECK(!isBase64UrlToken("abc+", 1, 20));
  CHECK(!isBase64UrlToken("abc", 5, 20));
}

static void testValidators() {
  CHECK(validVersion("0.1.0") && validVersion("1.2.3-beta.1+b5"));
  CHECK(!validVersion("") && !validVersion("1|2") && !validVersion("1 2"));
  CHECK(!validVersion("123456789012345678901234567890123"));
  CHECK(validName("masa-refix") && validName("Ab 1_-"));
  CHECK(!validName("") && !validName("ç") && !validName("1234567890123456789012345"));
  CHECK(validIdent("tft-st7789", 40) && !validIdent("TFT", 40));
  CHECK(validPinKey("SCLK") && validPinKey("Sinyal") && validPinKey("Çıkış"));
  CHECK(!validPinKey("") && !validPinKey("a\"b") && !validPinKey("a\nb"));
  CHECK(validSsid("x") && validSsid("12345678901234567890123456789012"));
  CHECK(!validSsid("") && !validSsid("123456789012345678901234567890123"));
  CHECK(validPass("") && validPass("12345678"));
  CHECK(!validPass("1234567") && !validPass("1234567\x01") && !validPass(nullptr));
  char p64[65];
  memset(p64, 'a', 64);
  p64[64] = 0;
  CHECK(!validPass(p64));
  p64[63] = 0;
  CHECK(validPass(p64));
  CHECK(isForbiddenKey("ssid") && isForbiddenKey("PASS") && isForbiddenKey("Token") && isForbiddenKey("psk"));
  CHECK(!isForbiddenKey("pins") && !isForbiddenKey("passx"));
}

static void testSignedMessage() {
  char out[200];
  const char* sha = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
  int n = buildSignedMessage(out, sizeof out, "esp32c3", "0.1.0", 1, 812345, sha);
  CHECK(n > 0);
  CHECK(strcmp(out, "refix-maker-fw|v1|esp32c3|0.1.0|1|812345|e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
  CHECK(buildSignedMessage(out, sizeof out, "esp32c3", "0|1", 1, 1, sha) == -1);
  CHECK(buildSignedMessage(out, sizeof out, "esp32c3", "0.1", 1, 1, "E3B0") == -1);
  CHECK(buildSignedMessage(out, 20, "esp32c3", "0.1.0", 1, 1, sha) == -1);
  n = buildSignedMessage(out, sizeof out, "esp8266", "10.20.30", 4294967295u, 4294967295u, sha);
  CHECK(n > 0 && strstr(out, "|4294967295|4294967295|") != nullptr);
}

static void testMacId() {
  uint8_t mac[6] = {0xAA, 0xBB, 0x0C, 0x01, 0x02, 0xFF};
  char m[18];
  formatMac(mac, m);
  CHECK(strcmp(m, "aa:bb:0c:01:02:ff") == 0);
  char in[64];
  CHECK(buildIdInput(in, sizeof in, "esp32c3", m) > 0);
  CHECK(strcmp(in, "refix-maker|esp32c3|aa:bb:0c:01:02:ff") == 0);
}

static void testNets() {
  Net n[6];
  memset(n, 0, sizeof n);
  strcpy(n[0].ssid, "ev");    n[0].rssi = -70;
  strcpy(n[1].ssid, "");      n[1].rssi = -10;  // gizli
  strcpy(n[2].ssid, "ofis");  n[2].rssi = -50;
  strcpy(n[3].ssid, "ev");    n[3].rssi = -40;  // aynı SSID, daha güçlü
  strcpy(n[4].ssid, "kafe");  n[4].rssi = -90;
  strcpy(n[5].ssid, "ofis");  n[5].rssi = -80;
  size_t k = netDedupSort(n, 6, 20);
  CHECK(k == 3);
  CHECK(strcmp(n[0].ssid, "ev") == 0 && n[0].rssi == -40);
  CHECK(strcmp(n[1].ssid, "ofis") == 0 && n[1].rssi == -50);
  CHECK(strcmp(n[2].ssid, "kafe") == 0);
  memset(n, 0, sizeof n);
  for (int i = 0; i < 6; i++) { snprintf(n[i].ssid, 33, "n%d", i); n[i].rssi = (int16_t)(-90 + i); }
  CHECK(netDedupSort(n, 6, 2) == 2 && strcmp(n[0].ssid, "n5") == 0 && strcmp(n[1].ssid, "n4") == 0);
  CHECK(strcmp(secName(SEC_WPA3), "wpa3") == 0 && strcmp(secName(99), "other") == 0);
}

static void testHttp() {
  CHECK(httpStatus("HTTP/1.1 200 OK") == 200);
  CHECK(httpStatus("HTTP/1.0 401") == 401);
  CHECK(httpStatus("HTTP/2 200") == -1);
  CHECK(httpStatus("HTTP/1.1 20 OK") == -1);
  CHECK(httpStatus("HTTP/1.1 2000 OK") == -1);
  const char* v = httpHeader("Content-Length:  123", "content-length");
  CHECK(v && strcmp(v, "123") == 0);
  CHECK(httpHeader("Content-Lengthx: 1", "content-length") == nullptr);
  CHECK(httpHeader("Content", "content-length") == nullptr);
  uint32_t u;
  CHECK(parseU32("812345", &u) && u == 812345);
  CHECK(parseU32("4294967295", &u) && u == 4294967295u);
  CHECK(!parseU32("4294967296", &u));
  CHECK(!parseU32("-1", &u) && !parseU32("12a", &u) && !parseU32("", &u));
  CHECK(parseU32("12 ", &u) && u == 12);
  CHECK(parseChunkSize("400", &u) && u == 0x400);
  CHECK(parseChunkSize("1aF;ext=1", &u) && u == 0x1af);
  CHECK(parseChunkSize("0", &u) && u == 0);
  CHECK(!parseChunkSize("", &u) && !parseChunkSize("xyz", &u) && !parseChunkSize("123456789", &u));
  CHECK(headerHasToken("chunked", "chunked"));
  CHECK(headerHasToken("gzip, Chunked", "chunked"));
  CHECK(!headerHasToken("chunkedx", "chunked"));
}

int main() {
  testLineBuf();
  testHex();
  testCt();
  testB64();
  testValidators();
  testSignedMessage();
  testMacId();
  testNets();
  testHttp();
  printf("%d/%d test geçti\n", g_n - g_fail, g_n);
  return g_fail ? 1 : 0;
}

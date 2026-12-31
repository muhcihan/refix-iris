// maker_crypto.h — SHA-256 ve ECDSA P-256 doğrulama (ESP32: mbedtls, ESP8266: BearSSL).
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "maker_config.h"
#include "maker_pubkey.h"

#if defined(ESP8266)
#include <bearssl/bearssl.h>
#elif defined(ARDUINO_ARCH_ESP32)
#include <mbedtls/sha256.h>
#endif

// ───────── Açık anahtar derleme denetimi ─────────
constexpr bool mkKeyNonZero(const uint8_t* k, int i) {
  return i >= 65 ? false : (k[i] != 0 ? true : mkKeyNonZero(k, i + 1));
}
constexpr bool MAKER_KEY_OK = (MAKER_PUBKEY[0] == 0x04) && mkKeyNonZero(MAKER_PUBKEY, 1);

#if defined(MAKER_ALLOW_UNSET_KEY)
#warning "MAKER_ALLOW_UNSET_KEY: acik anahtar denetimi atlandi. Bu cikti YAYINLANAMAZ (her imza reddedilir)."
#else
#if defined(MAKER_PUBKEY_PLACEHOLDER)
#error "maker_pubkey.h yer tutucu (sifir). Gercek acik anahtari uret: node scripts/maker-sign.mjs keygen (refix-site)."
#endif
static_assert(MAKER_KEY_OK, "maker_pubkey.h gecersiz: 65 bayt, 0x04 ile baslayan sifir olmayan nokta olmali.");
#endif

namespace mk {

class Sha256 {
 public:
  Sha256();
  ~Sha256();
  void begin();
  void update(const uint8_t* d, size_t n);
  void finish(uint8_t out[32]);

 private:
#if defined(ESP8266)
  br_sha256_context ctx_;
#else
  mbedtls_sha256_context ctx_;
#endif
  Sha256(const Sha256&) = delete;
  Sha256& operator=(const Sha256&) = delete;
};

void sha256(const uint8_t* d, size_t n, uint8_t out[32]);

// Gömülü anahtarla ham r||s (64 bayt) imzayı 32 baytlık özet üzerinde doğrular.
// Anahtar yer tutucu/geçersizse HER ZAMAN false.
bool ecdsaP256Verify(const uint8_t hash[32], const uint8_t sig[64]);

// Kriptografik rastgele bayt (ESP32: esp_random, ESP8266: donanım RNG)
void randomBytes(uint8_t* out, size_t n);

}  // namespace mk

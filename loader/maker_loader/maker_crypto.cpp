// maker_crypto.cpp — SHA-256 ve ECDSA P-256 (ham r||s) doğrulama.
//
// ESP32 (arduino-esp32 3.3.x → ESP-IDF 5.x → mbedtls 3.x):
//   mbedtls_sha256_starts/update/finish (3.x'te "_ret" ekleri yok, int döner),
//   mbedtls_ecp_group_load + mbedtls_ecp_point_read_binary + mbedtls_ecp_check_pubkey +
//   mbedtls_mpi_read_binary + mbedtls_ecdsa_verify.
// ESP8266 (arduino-esp8266 3.1.x, BearSSL):
//   br_sha256_init/update/out, br_ecdsa_i31_vrfy_raw(&br_ec_prime_i31, ...).
#include <Arduino.h>

#include "maker_crypto.h"

#if defined(ARDUINO_ARCH_ESP32)
#include <esp_random.h>
#include <mbedtls/bignum.h>
#include <mbedtls/ecdsa.h>
#include <mbedtls/ecp.h>
#endif

namespace mk {

// ───────── SHA-256 ─────────
#if defined(ESP8266)

Sha256::Sha256() { br_sha256_init(&ctx_); }
Sha256::~Sha256() {}
void Sha256::begin() { br_sha256_init(&ctx_); }
void Sha256::update(const uint8_t* d, size_t n) { br_sha256_update(&ctx_, d, n); }
void Sha256::finish(uint8_t out[32]) { br_sha256_out(&ctx_, out); }

#else

Sha256::Sha256() { mbedtls_sha256_init(&ctx_); }
Sha256::~Sha256() { mbedtls_sha256_free(&ctx_); }
void Sha256::begin() {
  mbedtls_sha256_free(&ctx_);
  mbedtls_sha256_init(&ctx_);
  mbedtls_sha256_starts(&ctx_, 0 /* SHA-256, SHA-224 değil */);
}
void Sha256::update(const uint8_t* d, size_t n) { mbedtls_sha256_update(&ctx_, d, n); }
void Sha256::finish(uint8_t out[32]) { mbedtls_sha256_finish(&ctx_, out); }

#endif

void sha256(const uint8_t* d, size_t n, uint8_t out[32]) {
  Sha256 h;
  h.begin();
  h.update(d, n);
  h.finish(out);
}

// ───────── ECDSA P-256 ─────────
static bool keyUsable() {
  // Çalışma anı savunması: yer tutucu (sıfır) ya da biçimsiz anahtarla asla doğrulama yapma.
  if (MAKER_PUBKEY[0] != 0x04) return false;
  uint8_t acc = 0;
  for (int i = 1; i < 65; i++) acc |= MAKER_PUBKEY[i];
  return acc != 0;
}

#if defined(ESP8266)

bool ecdsaP256Verify(const uint8_t hash[32], const uint8_t sig[64]) {
  if (!keyUsable()) return false;
  // br_ec_public_key.q const değil; kopyası üzerinde çalış.
  uint8_t q[65];
  memcpy(q, MAKER_PUBKEY, 65);
  br_ec_public_key pk;
  pk.curve = BR_EC_secp256r1;
  pk.q = q;
  pk.qlen = sizeof(q);
  uint32_t ok = br_ecdsa_i31_vrfy_raw(&br_ec_prime_i31, hash, 32, &pk, sig, 64);
  return ok == 1;
}

#else

bool ecdsaP256Verify(const uint8_t hash[32], const uint8_t sig[64]) {
  if (!keyUsable()) return false;
  mbedtls_ecp_group grp;
  mbedtls_ecp_point Q;
  mbedtls_mpi r, s;
  mbedtls_ecp_group_init(&grp);
  mbedtls_ecp_point_init(&Q);
  mbedtls_mpi_init(&r);
  mbedtls_mpi_init(&s);
  bool ok = false;
  do {
    if (mbedtls_ecp_group_load(&grp, MBEDTLS_ECP_DP_SECP256R1) != 0) break;
    if (mbedtls_ecp_point_read_binary(&grp, &Q, MAKER_PUBKEY, 65) != 0) break;
    if (mbedtls_ecp_check_pubkey(&grp, &Q) != 0) break;
    if (mbedtls_mpi_read_binary(&r, sig, 32) != 0) break;
    if (mbedtls_mpi_read_binary(&s, sig + 32, 32) != 0) break;
    // r, s ∈ [1, n-1] denetimi mbedtls_ecdsa_verify içinde yapılır.
    ok = (mbedtls_ecdsa_verify(&grp, hash, 32, &Q, &r, &s) == 0);
  } while (0);
  mbedtls_mpi_free(&s);
  mbedtls_mpi_free(&r);
  mbedtls_ecp_point_free(&Q);
  mbedtls_ecp_group_free(&grp);
  return ok;
}

#endif

// ───────── rastgele ─────────
void randomBytes(uint8_t* out, size_t n) {
  for (size_t i = 0; i < n; i += 4) {
#if defined(ESP8266)
    uint32_t v = RANDOM_REG32;  // donanım RNG yazmacı (esp8266_peri.h)
#else
    uint32_t v = esp_random();  // Wi-Fi açıkken donanım kaynaklı
#endif
    for (size_t k = 0; k < 4 && i + k < n; k++) out[i + k] = (uint8_t)(v >> (8 * k));
  }
}

}  // namespace mk

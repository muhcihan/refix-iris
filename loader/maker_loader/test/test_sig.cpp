// İmza zinciri testi: maker_core'un imza dizesi + base64 çözücüsü, Node'un ürettiği
// (ieee-p1363) imzayı OpenSSL ile doğrular. Cihazdaki mbedtls/BearSSL çağrıları bu testte
// ÇALIŞMAZ; bu test biçim uyumunu (dize, hex, ham r||s) kanıtlar.
// Derleme: run_tests.sh   Girdi: argv[1] = gen_vector.mjs çıktısı (tek satır JSON)
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>

#include "../maker_core.h"

using namespace mk;

// Çok basit alan çıkarıcı: "key":"value" ya da "key":number (test girdisi bizim üretimimiz)
static std::string field(const std::string& j, const char* k) {
  std::string pat = std::string("\"") + k + "\":";
  size_t p = j.find(pat);
  if (p == std::string::npos) return "";
  p += pat.size();
  while (p < j.size() && (j[p] == ' ' || j[p] == '\n' || j[p] == '\t')) p++;
  if (j[p] == '"') {
    size_t e = j.find('"', p + 1);
    return j.substr(p + 1, e - p - 1);
  }
  size_t e = j.find_first_of(",}\n", p);
  return j.substr(p, e - p);
}

// İki biçim: gen_vector.mjs (pub/bin/message) ve refix-site test-vectors.json
// (publicKeyHex/firmwareSampleHex/signingString/signedDigestHex/signatureHex).
static std::string field2(const std::string& j, const char* a, const char* b) {
  std::string v = field(j, a);
  return v.empty() ? field(j, b) : v;
}

static bool verifyRaw(const uint8_t pub[65], const uint8_t h[32], const uint8_t sig[64]) {
  EC_KEY* k = EC_KEY_new_by_curve_name(NID_X9_62_prime256v1);
  const EC_GROUP* g = EC_KEY_get0_group(k);
  EC_POINT* q = EC_POINT_new(g);
  bool ok = EC_POINT_oct2point(g, q, pub, 65, nullptr) == 1 && EC_KEY_set_public_key(k, q) == 1;
  ECDSA_SIG* s = ECDSA_SIG_new();
  ECDSA_SIG_set0(s, BN_bin2bn(sig, 32, nullptr), BN_bin2bn(sig + 32, 32, nullptr));
  ok = ok && ECDSA_do_verify(h, 32, s, k) == 1;
  ECDSA_SIG_free(s);
  EC_POINT_free(q);
  EC_KEY_free(k);
  return ok;
}

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  FILE* f = fopen(argv[1], "r");
  if (!f) return 2;
  std::string j;
  char b[4096];
  size_t n;
  while ((n = fread(b, 1, sizeof b, f)) > 0) j.append(b, n);
  fclose(f);
  int fail = 0;

  uint8_t pub[65];
  std::string pubHex = field2(j, "pub", "publicKeyHex");
  if (!hexDecodeLower(pubHex.c_str(), pubHex.size(), pub, 65)) { puts("FAIL pub"); return 1; }
  std::string chip = field(j, "chip"), ver = field(j, "version"), sha = field(j, "sha256"), msgExp = field2(j, "message", "signingString");
  uint32_t build = 0, size = 0;
  parseU32(field(j, "build").c_str(), &build);
  parseU32(field(j, "size").c_str(), &size);

  // firmware baytları → SHA-256 (cihazda akıtılarak yapılan hesap) == manifest sha256
  std::string binHex = field2(j, "bin", "firmwareSampleHex");
  std::string bin(binHex.size() / 2, '\0');
  hexDecodeLower(binHex.c_str(), binHex.size(), (uint8_t*)&bin[0], bin.size());
  uint8_t dg[32], shaB[32];
  SHA256((const uint8_t*)bin.data(), bin.size(), dg);
  hexDecodeLower(sha.c_str(), 64, shaB, 32);
  if (!ctEqual(dg, shaB, 32) || bin.size() != size) { puts("FAIL hash/size"); fail++; }

  char msg[200];
  int ml = buildSignedMessage(msg, sizeof msg, chip.c_str(), ver.c_str(), build, size, sha.c_str());
  if (ml < 0 || msgExp != msg) { printf("FAIL message\n  %s\n  %s\n", msg, msgExp.c_str()); fail++; }

  std::string sigB64 = field(j, "sig");
  uint8_t sig[64];
  if (base64Decode(sigB64.c_str(), sigB64.size(), sig, 64) != 64) { puts("FAIL sig b64"); fail++; }

  uint8_t h[32];
  SHA256((const uint8_t*)msg, (size_t)ml, h);
  std::string dgHex = field(j, "signedDigestHex");
  if (!dgHex.empty()) {
    char hh[65];
    hexEncode(h, 32, hh);
    if (dgHex != hh) { puts("FAIL signedDigestHex"); fail++; }
  }
  std::string sigHex = field(j, "signatureHex");
  if (!sigHex.empty()) {
    uint8_t s2[64];
    if (!hexDecodeLower(sigHex.c_str(), sigHex.size(), s2, 64) || memcmp(s2, sig, 64) != 0) {
      puts("FAIL signatureHex != base64 sig");
      fail++;
    }
  }
  if (!verifyRaw(pub, h, sig)) { puts("FAIL verify"); fail++; }

  // Negatif: build bir artırılırsa imza geçmemeli
  ml = buildSignedMessage(msg, sizeof msg, chip.c_str(), ver.c_str(), build + 1, size, sha.c_str());
  SHA256((const uint8_t*)msg, (size_t)ml, h);
  if (verifyRaw(pub, h, sig)) { puts("FAIL tampered accepted"); fail++; }
  // Negatif: imzanın bir biti
  sig[10] ^= 1;
  ml = buildSignedMessage(msg, sizeof msg, chip.c_str(), ver.c_str(), build, size, sha.c_str());
  SHA256((const uint8_t*)msg, (size_t)ml, h);
  if (verifyRaw(pub, h, sig)) { puts("FAIL bitflip accepted"); fail++; }

  printf(fail ? "imza testi BAŞARISIZ\n" : "imza testi geçti (dize, hex, base64, ham r||s)\n");
  return fail ? 1 : 0;
}

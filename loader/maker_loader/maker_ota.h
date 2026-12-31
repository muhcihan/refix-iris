// maker_ota.h — kayıt → imzalı manifest → akıtarak indirme → doğrulama → kurulum.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "maker_proto.h"

namespace mk {

struct Manifest {
  char version[33];
  uint32_t build;
  uint32_t size;
  char shaHex[65];
  uint8_t sha[32];
  uint8_t sig[64];
};

// Manifest JSON'unu biçim olarak doğrular (imza DEĞİL). chip kendi çipimiz olmalı.
Err parseManifest(const char* json, size_t len, Manifest& m);
// İmza dizesini kurar, SHA-256'sını alır, gömülü anahtarla doğrular.
bool verifyManifestSig(const Manifest& m);

// Tek deneme. Başarıda Err::None döner (çağıran yeniden başlatır).
Err installOnce(const char* nonce);
// En çok MAKER_MAX_ATTEMPTS deneme; yalnızca geçici hatalar (ağ/zaman) yeniden denenir.
Err installWithRetries(const char* nonce);

}  // namespace mk

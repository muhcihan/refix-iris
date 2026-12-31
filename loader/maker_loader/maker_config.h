// maker_config.h — Refix Maker loader derleme ayarları ve sabitleri.
// Sözleşme: refix-site/docs/maker-loader-spec.md (v1) ve docs/MAKER_LOADER.md
#pragma once

// CI yalnızca derleme denemesi için bu dosyayı oluşturur (MAKER_ALLOW_UNSET_KEY tanımlar).
// Depoya commitlenmez (.gitignore). Release işi bu dosya varsa reddeder.
#if defined(__has_include)
#if __has_include("maker_ci_flags.h")
#include "maker_ci_flags.h"
#endif
#endif

#define MAKER_LOADER_VERSION "0.1.0"
#define MAKER_PROTO 1

// Sunucu ana makinesi (yalnızca https, port 443). Derleme anında değiştirilebilir.
#ifndef MAKER_API_HOST
#define MAKER_API_HOST "refix-site.vercel.app"
#endif
#define MAKER_API_PORT 443

// Hedef çip
#if defined(ESP8266)
#define MAKER_CHIP "esp8266"
#elif defined(ARDUINO_ARCH_ESP32)
#include <sdkconfig.h>
#if defined(CONFIG_IDF_TARGET_ESP32C3)
#define MAKER_CHIP "esp32c3"
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
#define MAKER_CHIP "esp32s3"
#elif defined(CONFIG_IDF_TARGET_ESP32)
#define MAKER_CHIP "esp32"
#else
#error "Refix Iris loader: ESP32, ESP32-S3, ESP32-C3 ve ESP8266 desteklenir."
#endif
#else
#error "Desteklenmeyen mimari"
#endif

// Sınırlar (şartname §2, §4)
#define MAKER_LINE_MAX 4096           // seri satır (\n hariç)
#define MAKER_CONFIG_MAX 3072         // DeviceConfig JSON
#define MAKER_MANIFEST_MAX 2048       // manifest gövdesi
#define MAKER_RESP_MAX 1024           // provision yanıt gövdesi
#define MAKER_HDR_LINE_MAX 512        // tek HTTP başlık satırı
#define MAKER_HDR_COUNT_MAX 48        // en çok başlık satırı
#define MAKER_MODULES_MAX 16
#define MAKER_PINS_MAX 16             // modül başına pin
#define MAKER_PIN_MAX_GPIO 48
#define MAKER_SCAN_MAX 20
#define MAKER_CHUNK 1024              // indirme parçası

// Zaman aşımları (ms)
#define MAKER_WIFI_TIMEOUT_MS 20000
#define MAKER_NTP_TIMEOUT_MS 15000
#define MAKER_HTTP_TIMEOUT_MS 15000   // istek / yanıt başlığı
#define MAKER_STALL_TIMEOUT_MS 15000  // indirmede veri gelmeme süresi
#define MAKER_MAX_ATTEMPTS 3

// NTP: saat bu değerden büyükse eşitlenmiş sayılır (2024-01-01)
#define MAKER_TIME_VALID_AFTER 1704067200L

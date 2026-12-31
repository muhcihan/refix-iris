// maker_net.h — Wi-Fi, NTP ve sınırlı okumalı HTTPS istemcisi.
// TLS: pinlenmiş kök CA (maker_ca.h) + ana makine adı doğrulaması. Doğrulamayı kapatan çağrı YOK.
// Yönlendirme takip edilmez (3xx → http hatası).
#pragma once
#include <Arduino.h>

#include "maker_config.h"
#include "maker_proto.h"

#if defined(ESP8266)
#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>  // 3.x: BearSSL::WiFiClientSecure, BearSSL::X509List
#else
#include <WiFi.h>
#include <WiFiClientSecure.h>  // 3.x: NetworkClientSecure uyumluluk başlığı
#endif

namespace mk {

void netBegin();  // setup'ta bir kez: kalıcı SDK Wi-Fi kaydını kapatır, STA kipine alır
Err wifiConnect(const char* ssid, const char* pass, char ipOut[16]);
void wifiOff();
Err timeSync();
// Wi-Fi taraması → {"t":"scan","nets":[...]} yazar.
void wifiScanAndEmit();
// SDK'nın kendi flash kaydını da temizler (forget için).
void wifiEraseSdk();

class Https {
 public:
  Https();
  ~Https();
  // İstek gönderir ve yanıt başlıklarını okur. headers: "Ad: değer\r\n..." ya da nullptr.
  Err request(const char* method, const char* path, const char* headers, const uint8_t* body, size_t bodyLen);
  int status() const { return status_; }
  // Content-Length yoksa -1
  int32_t contentLength() const { return contentLength_; }
  // Gövdeden en çok cap bayt okur. >0: okunan; 0: gövde bitti; <0: hata (bağlantı kesildi/zaman aşımı/biçim).
  int readBody(uint8_t* buf, size_t cap, uint32_t stallMs);
  // Tüm gövdeyi (≤ cap-1) okur, sıfır sonlu yapar. Fazlası → -1.
  int readAll(char* buf, size_t cap);
  void close();

 private:
  bool readLine(char* buf, size_t cap, uint32_t deadline);
  int rawRead(uint8_t* buf, size_t cap, uint32_t stallMs);
  bool writeAll(const uint8_t* d, size_t n, uint32_t deadline);

#if defined(ESP8266)
  BearSSL::WiFiClientSecure* cli_ = nullptr;
  BearSSL::X509List* ta_ = nullptr;
#else
  WiFiClientSecure* cli_ = nullptr;
#endif
  int status_ = 0;
  int32_t contentLength_ = -1;
  uint32_t remaining_ = 0;  // Content-Length kipinde kalan
  bool chunked_ = false;
  uint32_t chunkLeft_ = 0;
  bool chunkNeedHdr_ = true;
  bool done_ = false;
};

}  // namespace mk

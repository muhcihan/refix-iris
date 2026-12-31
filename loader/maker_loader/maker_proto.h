// maker_proto.h — seri protokol (proto 1): hata kodları, olaylar, satır okuma.
// GÜVENLİK: Bu modül seri porta yazılan HER ŞEYİN tek kapısıdır. Wi-Fi parolası ve
// SSID bu fonksiyonlara hiçbir zaman verilmez (tarama sonuçlarındaki SSID'ler hariç).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace mk {

enum class Err : uint8_t {
  None = 0,
  BadJson, LineTooLong, CfgInvalid, Busy,
  WifiAuth, WifiNoNet, WifiTimeout, TimeSync,
  Tls, Http, Unauthorized, RateLimited,
  ManifestInvalid, SigInvalid, HashMismatch, SizeInvalid, Downgrade,
  Flash, NoSpace,
};

const char* errCode(Err e);
const char* errMsg(Err e);

struct DeviceInfo {
  char id[25];   // 24 hex
  char mac[18];  // aa:bb:cc:dd:ee:ff
};
extern DeviceInfo g_dev;

void protoBegin();
// Seri porttan okur. busy=false: tam satırı handler'a verir. busy=true: "hello"
// dışındaki her komuta {"t":"err","code":"busy"} yanıtı verir (JSON ayrıştırmadan).
typedef void (*LineHandler)(char* line, size_t len);
void serialPoll(bool busy, LineHandler handler);
// Uzun işlemler sırasında çağrılır: seri portu "meşgul" kipinde dinler, yield eder.
void pump();

void emitErr(Err e);
void emitErrMsg(Err e, const char* msg);  // msg sabit Türkçe metin olmalı (kullanıcı verisi DEĞİL)
void emitHello();
// s: wifi|register|manifest|download|verify|install|done
void emitEv(const char* s);
void emitEvIp(const char* ip);
void emitEvPct(uint8_t pct);
void emitEvDone(const char* version);
void emitOk(const char* forCmd);

}  // namespace mk

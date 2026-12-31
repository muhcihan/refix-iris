#pragma once
#include <Arduino.h>
#include "IrisConfig.h"

#include <WiFiClientSecure.h>

// Sesli asistanin bulut tarafi (1.3.0 test): Wi-Fi + OpenRouter.
//   1) STT  /api/v1/audio/transcriptions  ses -> metin (konusurken parca parca, HTTP chunked)
//   2) LLM  /api/v1/chat/completions      Turkce cevap (karakterin kisiligiyle, son 3 tur gecmisle)
//   3) TTS  /api/v1/audio/speech (pcm)    metin -> hoparlor (akarken calar)
// Ucu de ayni OpenRouter anahtariyla calisir. Hepsi Asistan gorevinden cagrilir (ana dongu beklemez).

// ---------- kimlik bilgileri ----------
// Oncelik: karta kaydedilen (seri: "iris wifi" / "iris anahtar", NVS) > ön yükleyicinin kaydı
struct NetCreds { String ssid, pass, key; };
NetCreds netReadCreds();
void   netSaveWifi(const String& ssid, const String& pass);
void   netSaveKey(const String& key);
void   netClearCreds();                  // seriden kaydedilenleri sil (ön yükleyicinin kaydı kalır)
String netMask(const String& secret);    // loglar icin: ilk / son birkac karakter
void   netPrintInfo();                   // modeller

// ---------- Wi-Fi ----------
void netRelease();                           // oturum sonu: bilgiler, kisilik ve gecmis bellekten silinir
bool netWifi(uint32_t timeoutMs = 40000);   // bagli degilse baglan: taramali, mesh, verici gucu kademeli
void netWifiOff();                           // tamamen kapat, bellegi birak
void netPurgeTcp();                          // Wi-Fi kapaliyken: kapanmakta olan TCP baglantilarini sil
bool netConnected();
void netWifiScan();
const char* netWifiStatusText();
const char* netReasonText(uint8_t r);
uint8_t netLastReason();
bool netResolve(String& ip, uint32_t& ms);  // DNS testi
bool netTlsProbe(uint32_t& ms);             // HTTPS el sikismasi testi
bool netCheckKey();                         // GET /api/v1/key: gecerli mi, harcama

// ---------- iptal ----------
// Cikis ya da araya girme istenince true olur: ag beklemeleri, kayit ve TTS hemen biter.
extern volatile bool netCancel;
// Ag verisi beklenirken cagrilir (TTS calarken tampondaki sesi hoparlore aktarmak icin)
extern void (*netIdleHook)();

// ---------- STT ----------
// Ses kaynagi: >0 ornek sayisi, 0 henuz veri yok, -1 parca bitti, -2 iptal, -3 parcayi at
typedef int (*PullFn)(int16_t* out, int maxSamples);
enum SegResult { SEG_OK, SEG_NODATA, SEG_ABORT, SEG_DROP, SEG_FAIL };
// Kaynaktan gelen bir parcayi kaydedilirken STT'ye akitir. keepAlive: c sonraki parca icin acik kalir.
String sttStream(WiFiClientSecure& c, PullFn pull, SegResult& res, bool keepAlive);
String sttFromBuffer(size_t samples);       // recBuf[0..samples) tek seferde (test)
extern size_t   sttSamples;                 // son parcada gonderilen ornek
extern uint32_t sttWaitMs;                  // ses bittikten sonra metne kadar gecen sure
extern int32_t  sttPeak;

// ---------- LLM ----------
void   llmSetPersona(const String& name);   // cihaz adi + kisilik
String llmAsk(const String& question, bool withHistory = true);   // bos = hata (ayrinti seri monitorde)
void   llmRemember(const String& q, const String& a);
void   llmForget();
int    llmHistoryCount();

// ---------- TTS ----------
// Metni seslendirir ve calar. captured: sesi 16 kHz'e indirip recBuf'a da yazar (STT testi).
bool     ttsSpeak(const String& text, bool play = true, size_t* captured = nullptr);
uint32_t ttsTotalMs();                      // son seslendirmenin suresi; akis bitmeden 0
String   cleanForSpeech(String t);


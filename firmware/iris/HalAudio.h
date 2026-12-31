#pragma once
#include <Arduino.h>
#include "IrisConfig.h"

#if REFIX_VOICE
// Sesli asistanin sesi (1.3.0 test): INMP441 mikrofon + MAX98357A amfi, tek I2S portu full-duplex
// (ortak BCLK / WS, yeni i2s_std surucusu). Yalnizca Asistan ekrani acikken calisir; kapaninca
// I2S ve tamponlar birakilir.
//
// Ornekleme: TX ve RX ayni saati paylasir. TTS 24 kHz PCM dondurdugu icin I2S 24 kHz calisir;
// mikrofon yazilimda 16 kHz'e indirilip STT'ye gonderilir.

#define VLOGF(fmt, ...) Serial.printf("[%8.2f] " fmt, millis() / 1000.0, ##__VA_ARGS__)
#define VLOGLN(msg)     Serial.printf("[%8.2f] %s\n", millis() / 1000.0, msg)

constexpr uint32_t AUDIO_RATE = 24000;   // ortak I2S saati
constexpr uint32_t REC_RATE   = 16000;   // STT'ye giden ses
constexpr int      MIC_SHIFT  = 14;      // 32 bit ham -> 16 bit. Kucult = daha yuksek kazanc (12..16)

bool audioBegin();          // I2S'i ac, mikrofonun kanalini bul (L/R). Basarisizsa false
void audioEnd();
bool audioOn();

// ---------- ses tamponu ----------
// 16 kHz mono, 8 bit G.711 mu-law (16 bitin yarisi kadar yer). Dinlerken on kayit ve akis tamponu,
// konusurken TTS halka tamponu (24 kHz). HTTPS'e yer kalsin diye bos bellege gore boyutlanir.
extern uint8_t* recBuf;
extern size_t   recCap;              // ornek (bayt) kapasitesi
bool audioBufAlloc(size_t reserve);  // 'reserve' bayt bos birakarak 1..4 sn ayirir
void audioBufFree();

extern int16_t mulawTab[256];
uint8_t mulawEnc(int16_t s);
inline int16_t clip16(int32_t v) { return v > 32767 ? 32767 : (v < -32768 ? -32768 : (int16_t)v); }
inline int16_t recAt(size_t i) { return mulawTab[recBuf[i]]; }
inline void    recPut(size_t i, int16_t v) { recBuf[i] = mulawEnc(v); }

// ---------- hoparlor ----------
void audioWrite(const int32_t* frames, size_t n);   // 32 bit slot, ust 16 bit ses
void audioBeep(int freq, int ms);                   // kare dalga geri bildirim sesi

// TTS calma tamponu (jitter buffer): ag bir an yavaslarsa ses kesilmesin diye recBuf halka tampon olur.
// Once TTS_PREBUF_MS kadar ses biriktirilir; ag beklenirken de tampon hoparlore aktarilir (playPump).
bool  playBegin(bool useRing); // recBuf yeterliyse halka tamponu kur (false: dogrudan yazilir)
void  playSample(int32_t s);   // 24 kHz, ses seviyesi uygulanmis ornek
void  playPump();              // DMA'ya sigdigi kadar aktar, beklemez
void  playFinish(volatile bool* abort = nullptr);   // kalanini cal, bitmesini bekle (abort: araya girilirse birak)
void  playStop();              // hemen sus (kuyruktakini at)
uint32_t playUnderruns();
uint32_t playPositionMs();     // calmaya baslayali hoparlorden cikan ses (ms)
float audioMouth();            // hoparlorden su an cikan sesin seviyesi 0..1 (agiz)

// ---------- mikrofon ----------
int  micRead16(int16_t* out);  // en fazla 160 ornek, 16 kHz (DC engelleme + hafif alcak geciren)
void micFlush();
void micResetFilter();
// Teshis / test (ham I2S)
int  micReadRaw(int32_t* raw, size_t count, uint32_t timeoutMs);   // okunan ornek sayisi
const char* micSlotName();

#endif

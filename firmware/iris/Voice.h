#pragma once
#include <Arduino.h>
#include "IrisConfig.h"

// Iris'in sesli sohbeti: dinle (canlı STT) -> düşün (LLM) -> konuş (TTS). Hepsi OpenRouter üzerinden.
// Ağ, ses ve kayıt ayrı bir FreeRTOS görevinde çalışır; ana döngü yüzü çizmeye devam eder.
// Etkileşim: BOOT tuşunu basılı tut, konuş, bırak. Seri komutlar: "iris yardim".

enum class VoicePhase : uint8_t {
  Off,         // görev yok
  Starting,    // ses donanımı hazırlanıyor
  Connecting,  // Wi-Fi
  Idle,        // bekliyor
  Listening,   // kayıt + canlı STT
  Thinking,    // son parça çözülüyor + LLM (web araması)
  Speaking,    // TTS çalıyor
  Busy,        // seri komut işi (test, mikrofon ölçümü...)
  Error
};

void voiceStart();                      // setup(): görevi başlat
void voiceCommand(const String& args);  // seri: "iris ..." (insan için; "iris yardim" listeyi yazar)

// Yüzün okuduğu durum
VoicePhase voicePhase();
uint32_t   voicePhaseSince();
// Metinler değiştiyse kopyalar ve true döner: duyulan soru, cevap, not (hata / test sonucu)
bool       voiceTexts(uint32_t& ver, String& heard, String& answer, String& note);
float      voiceMicLevel();             // dinlerken ses seviyesi 0..1
float      voiceMouth();                // konuşurken hoparlörden çıkan seviye 0..1

// Dışarıdan istekler
void voiceTalk();      // bekliyorken / konuşurken: dinle (konuşuyorsa susar)
void voiceFinish();    // dinlerken: hemen bitir ve gönder

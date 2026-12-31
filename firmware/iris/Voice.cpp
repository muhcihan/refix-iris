#include "Voice.h"
#include "BoardProfile.h"
#include <Preferences.h>
#include <ArduinoJson.h>
#include <WiFi.h>
#include <algorithm>
#include "freertos/stream_buffer.h"
#include "esp_heap_caps.h"
#include "HalAudio.h"
#include "VoiceNet.h"
#include "esp_attr.h"
#include "mbedtls/sha256.h"
#include "mbedtls/aes.h"
#include "mbedtls/bignum.h"

// ======================= AYARLAR =======================
// HTTPS (mbedTLS 2 x 16 KB tampon + el sikisma) ve Wi-Fi tamponlari icin kayit tamponundan once bos birakilan bellek
constexpr size_t      TLS_RESERVE = 84 * 1024;   // olculdu: dinlerken HTTPS yeniden baglanmasi ~55 KB ister
constexpr uint32_t    TASK_STACK  = 10240;
constexpr UBaseType_t TASK_PRIO   = 3;          // ana donguden (1) yuksek: ses ve ag ekran cizimini beklemez

constexpr uint32_t MIN_REC_MS          = 400;    // tusla konusmada bundan kisa basislar yok sayilir
constexpr uint32_t LIVE_MAX_MS         = 30000;  // tek seferde en uzun soru
constexpr uint32_t QUESTION_WAIT_MS    = 6000;   // dinlemeye baslayinca sorunun baslamasi icin beklenen sure
constexpr uint32_t QUESTION_END_SIL_MS = 1100;   // bu kadar sessizlik soruyu bitirir

// Konusma algilama (VAD) ve "Hey Refix"
constexpr float    WAKE_MIN_RMS       = 120;     // konusma sayilmasi icin en dusuk seviye (gurultuye gore yukselir)
constexpr float    WAKE_START_FACTOR  = 2.5f;    // gurultu tabaninin kac kati konusma baslangici sayilir
constexpr float    WAKE_END_FACTOR    = 1.6f;    // bunun alti sessizlik sayilir
constexpr uint32_t WAKE_PREROLL_MS    = 300;     // konusma baslamadan onceki kisim da kayda alinir
constexpr uint32_t WAKE_END_SIL_MS    = 700;     // uyandirma icin: bu kadar sessizlik konusmayi bitirir
constexpr uint32_t WAKE_MIN_SPEECH_MS = 350;     // daha kisa sesler (alkis, tik) yok sayilir
constexpr uint32_t WAKE_MAX_MS        = 15000;   // uyandirma dinlerken tek konusma parcasinin en uzun suresi
constexpr int      VAD_FRAME          = 320;     // 20 ms @ 16 kHz

// Cumle bazli canli STT: konusurken duraklama olunca o parca hemen kapatilip cozulur; kayit surer, sonraki
// cumle yeni parca olarak gider. Konusma bitince yalnizca son parcanin cozulmesi beklenir (uzun ses tek
// parca gidince Whisper yavasliyor: 32 sn ses -> 12,8 sn bekleme olculdu).
constexpr uint32_t SEG_PAUSE_MS     = 450;       // bu kadar duraklama cumle sonu sayilir
constexpr uint32_t SEG_MIN_MS       = 1000;      // bundan kisa parca bolunmez
constexpr uint32_t SEG_MAX_MS       = 12000;     // duraklama olmasa da bu uzunlukta bolunur
constexpr size_t   SEG_PRE          = 4800;      // parca basinda konusmadan onceki 300 ms de gonderilir (mu-law)
constexpr float    BTN_START_FACTOR = 0.6f;      // tusla konusmada esik daha hassas (kisik ses kacmasin)

constexpr int TONE_HZ = 1500;                    // hoparlor -> mikrofon testi (24 kHz'de periyot 16 ornek)

// ======================= DURUM (ekranla paylasilan) =======================
static volatile VoicePhase phase = VoicePhase::Off;
static volatile uint32_t   phaseAt = 0;
static SemaphoreHandle_t   txtLock = nullptr;
static String              heardTxt, answerTxt, noteTxt;
static volatile uint32_t   txtVer = 1;
static volatile float      micLvl = 0;

static TaskHandle_t  task = nullptr;
static volatile bool taskDone = false;   // gorev bitti, ana dongu siler (yigini hemen geri gelir)
static volatile bool stopReq = false;    // ekrandan cikildi
static volatile bool talkReq = false;    // geriye yasla: dinle
static volatile bool finishReq = false;  // dinlerken geriye yasla: hemen bitir

static uint32_t bootHeap = 0, bootBlock = 0;

static uint32_t statOk = 0, statFail = 0, wakeUploads = 0, wakeHits = 0;
static const char* lastError = "-";

enum class Job : uint8_t { None, Ask, Say, Test, TestFull, Mic, Key, Scan, Tone, Clock };
static volatile Job job = Job::None;
static String       jobArg;               // txtLock altinda

VoicePhase voicePhase()      { return phase; }
uint32_t   voicePhaseSince() { return phaseAt; }
float      voiceMicLevel()   { return micLvl; }

static void clockTest();
static void setPhase(VoicePhase p) {
  if (phase == p) return;
  phaseAt = millis();
  phase = p;
}

static void setTexts(const String* heard, const String* answer, const String* note) {
  xSemaphoreTake(txtLock, portMAX_DELAY);
  if (heard)  heardTxt = *heard;
  if (answer) answerTxt = *answer;
  if (note)   noteTxt = *note;
  txtVer = txtVer + 1;
  xSemaphoreGive(txtLock);
}
static void setHeard(const String& s)  { setTexts(&s, nullptr, nullptr); }
static void setAnswer(const String& s) { setTexts(nullptr, &s, nullptr); }
static void setNote(const String& s)   { setTexts(nullptr, nullptr, &s); }

bool voiceTexts(uint32_t& ver, String& heard, String& answer, String& note) {
  if (!txtLock || ver == txtVer) return false;
  xSemaphoreTake(txtLock, portMAX_DELAY);
  heard = heardTxt; answer = answerTxt; note = noteTxt;
  ver = txtVer;
  xSemaphoreGive(txtLock);
  return true;
}

static void ledOn()  { if (PIN_LED >= 0) digitalWrite(PIN_LED, PROFILE.ledActiveLow ? LOW : HIGH); }
static void ledOff() { if (PIN_LED >= 0) digitalWrite(PIN_LED, PROFILE.ledActiveLow ? HIGH : LOW); }

// 20 ms'lik RMS -> 0..1 (logaritmik: ~40 dB -> 0, ~75 dB -> 1)
static float levelOf(float rms) {
  if (rms < 1) return 0;
  return constrain((20.0f * log10f(rms) - 40.0f) / 35.0f, 0.0f, 1.0f);
}

static void errorBeep() { audioBeep(330, 120); delay(60); audioBeep(220, 200); }

// Hata: ekranda baslik + aciklama ("baslik\naciklama"), seri monitorde ayrinti
static void fail(const char* title, const char* detail, const char* step) {
  statFail++;
  lastError = step;
  VLOGF("[HATA] %s adımı başarısız. Toplam hata: %lu\n", step, (unsigned long)statFail);
  String n = title;
  n += '\n';
  n += detail;
  setNote(n);
  setPhase(VoicePhase::Error);
  errorBeep();
}

// ======================= KONUSMA ALGILAMA (VAD) =======================
struct Vad {
  float    noise = 200;          // gurultu tabani (RMS)
  size_t   w = 0;                // recBuf yazma konumu (dairesel)
  int      above = 0;
  size_t   start = 0, len = 0;   // konusma baslangici / uzunlugu (ornek)
  int64_t  acc = 0;              // cerceve enerji toplami
  int      accN = 0;
};
static Vad vad;

static void vadReset() { vad.above = 0; vad.acc = 0; vad.accN = 0; }

static String normTr(const String& in) {
  String o;
  const uint8_t* p = (const uint8_t*)in.c_str();
  while (*p) {
    const uint8_t c = *p;
    if (c < 0x80) {
      if (isalnum(c)) o += (char)tolower(c); else o += ' ';
      p++;
      continue;
    }
    const uint16_t u = (c << 8) | p[1];
    char m = 0;
    switch (u) {
      case 0xC4B1: case 0xC4B0: m = 'i'; break;   // ı İ
      case 0xC59F: case 0xC59E: m = 's'; break;   // ş Ş
      case 0xC3A7: case 0xC387: m = 'c'; break;   // ç Ç
      case 0xC49F: case 0xC49E: m = 'g'; break;   // ğ Ğ
      case 0xC3B6: case 0xC396: m = 'o'; break;   // ö Ö
      case 0xC3BC: case 0xC39C: m = 'u'; break;   // ü Ü
      case 0xC3A2: case 0xC382: m = 'a'; break;   // â
    }
    o += m ? m : ' ';
    p += (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : 2;
  }
  return o;
}

// Whisper "Hey Refix"i farkli yazabiliyor: "Hey Refiks", "Heyde fix", "Hey be fix", "Hee, refiks"...
// Bu yuzden metin harflerine indirgenip (bosluksuz) hedeflere benzerlik (duzenleme mesafesi) ile bakilir.

static bool hasWords(const String& s) { String n = normTr(s); n.replace(" ", ""); return n.length() >= 3; }


// ======================= CANLI KAYIT =======================
// Mikrofon ayri bir FreeRTOS gorevinde okunur ve mu-law olarak bir akis tamponuna (recBuf) yazilir;
// Asistan gorevi bu tampondan okuyup sesi STT'ye akitir. Ag bir an yavaslarsa ses tamponda bekler.
// Gorev oturum boyunca tektir; kayit yokken bekler. (Her kayitta yeni gorev acmak bellegi tuketiyordu:
// kendini silen gorevin yiginini bosta gorevi geri verir, ana dongu hic durmadigi icin o calismiyor.)
static StreamBufferHandle_t micSb = nullptr;
static StaticStreamBuffer_t micSbCtl;
static TaskHandle_t         micTask = nullptr;
static volatile bool        micRun = false, micIdle = true;
static volatile uint32_t    micDropped = 0;

static void micTaskFn(void*) {
  int16_t s[160];
  uint8_t u[160];
  for (;;) {
    if (!micRun) {
      micIdle = true;
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      continue;
    }
    micIdle = false;
    const int n = micRead16(s);
    for (int i = 0; i < n; i++) u[i] = mulawEnc(s[i]);
    const size_t put = n && micSb ? xStreamBufferSend(micSb, u, n, 0) : 0;
    if (put < (size_t)n) micDropped += n - put;
  }
}

// recBuf[0..keep) korunur (on kayit), kalani akis tamponu olur
static bool micStart(size_t keep) {
  if (!micTask && xTaskCreate(micTaskFn, "mic", 3072, nullptr, 5, &micTask) != pdPASS) { micTask = nullptr; return false; }
  micSb = xStreamBufferCreateStatic(recCap - keep - 1, 1, recBuf + keep, &micSbCtl);
  if (!micSb) return false;
  micDropped = 0;
  micIdle = false;
  micRun = true;
  xTaskNotifyGive(micTask);
  return true;
}

static void micStop() { micRun = false; while (micTask && !micIdle) delay(2); }

// Oturum sonu: bekleyen gorev hemen silinir (yigini aninda geri gelir)
static void micTaskEnd() {
  micStop();
  if (micTask) { vTaskDelete(micTask); micTask = nullptr; }
}

static void micEnd() {
  micStop();
  if (micSb) { vStreamBufferDelete(micSb); micSb = nullptr; }
}

struct LiveCap {
  bool     button;               // true: tus birakilinca biter; false: sessizlikte biter
  bool     partial;              // parcalar geldikce ekrana yaz (uyandirma kontrolunde yazilmaz)
  uint32_t endSilMs, waitMs, maxMs, t0, tStop;
  bool     stopping, finished, hitLimit;
  bool     waiting;              // parca basi: konusma bekleniyor, henuz gonderilmiyor
  bool     anySpeech;            // kayitta konusma basladi mi
  int      above, below;
  uint32_t voiced;               // bu parcada konusma iceren 20 ms cerceve sayisi
  size_t   segIn;                // bu parcaya alinan ornek
  int      pending;              // sonraki cagrida dondurulecek parca sonu kodu (-1 gonder / -3 at)
  size_t   preN, prePos;         // recBuf[0..preN): ilk parcanin on kaydi (uyandirma)
  uint8_t  q[SEG_PRE];           // bekleme sirasinda son 300 ms / parcadan tasan ornekler (FIFO)
  uint8_t  u[512];               // mikrofon akisindan okuma blogu
  size_t   qHead, qCnt;
  int64_t  acc;
  int      accN;
};
static LiveCap* lv = nullptr;   // dinlerken ayrilir (5 KB, statik bellekte durmasin)

static bool liveSetup(bool button, size_t preN, bool speechAlready, uint32_t endSilMs, uint32_t maxMs, bool partial) {
  if (!lv) lv = (LiveCap*)malloc(sizeof(LiveCap));
  if (!lv) { VLOGLN("[REC] Bellek yok"); return false; }
  memset(lv, 0, sizeof(LiveCap));
  lv->button = button;
  lv->partial = partial;
  lv->endSilMs = endSilMs;
  lv->waitMs = QUESTION_WAIT_MS;
  lv->maxMs = maxMs;
  lv->t0 = millis();
  lv->preN = preN;
  lv->waiting = !speechAlready;
  lv->anySpeech = speechAlready;
  lv->voiced = speechAlready ? 3 : 0;
  return true;
}

static int liveFinish(int code) { micEnd(); lv->finished = true; return code; }

static void liveStop() {
  if (lv->stopping) return;
  lv->stopping = true;
  lv->tStop = millis();
  micStop();
  if (lv->partial) { ledOff(); micLvl = 0; setPhase(VoicePhase::Thinking); }   // son parca cozuluyor
}

static void qPush(uint8_t b) {
  if (lv->qCnt == SEG_PRE) { lv->qHead = (lv->qHead + 1) % SEG_PRE; lv->qCnt--; }
  lv->q[(lv->qHead + lv->qCnt) % SEG_PRE] = b;
  lv->qCnt++;
}

// Parcayi bitirir. Az konusma iceren parca (tik, alkis) atilir; tusla konusmada atilmaz.
static void segBreak(bool waitNext) {
  lv->pending = (!lv->button && lv->voiced * 20 < WAKE_MIN_SPEECH_MS) ? -3 : -1;
  lv->waiting = waitNext;
  lv->voiced = 0;
  lv->segIn = 0;
  lv->above = 0;
}

// Bir 20 ms cercevenin seviyesine gore durum gunceller. true: parca bu cercevede bitti
static bool liveFrame(float rms) {
  if (lv->partial) micLvl = levelOf(rms);
  float startThr = max(WAKE_MIN_RMS, vad.noise * WAKE_START_FACTOR);
  if (lv->button) startThr *= BTN_START_FACTOR;
  const float endThr = max(WAKE_MIN_RMS * 0.7f, vad.noise * WAKE_END_FACTOR);
  if (lv->waiting) {
    if (rms > startThr) {
      if (++lv->above >= 3) {                     // konusma (yeniden) basladi
        lv->waiting = false;
        lv->anySpeech = true;
        lv->voiced = 3;
        lv->below = 0;
        lv->segIn = lv->qCnt;
      }
    } else {
      lv->above = 0;
      lv->below++;
      // konusma baslamadan once ortam gurultusunu izle ("Hey Refix" kapaliyken baska olcen yok)
      if (!lv->anySpeech) { vad.noise = vad.noise * 0.95f + rms * 0.05f; if (vad.noise < 20) vad.noise = 20; }
      if (!lv->button && lv->anySpeech && lv->below * 20 >= (int)lv->endSilMs) liveStop();   // konusma bitti
    }
    return false;
  }
  if (rms < endThr) lv->below++;
  else { lv->below = 0; lv->voiced++; }
  const uint32_t segMs = lv->segIn / (REC_RATE / 1000);
  if (!lv->button && lv->below * 20 >= (int)lv->endSilMs) { segBreak(true); liveStop(); return true; }
  if (segMs >= SEG_MIN_MS && lv->below * 20 >= (int)SEG_PAUSE_MS) { segBreak(true); return true; }   // cumle sonu
  if (segMs >= SEG_MAX_MS) { segBreak(false); return true; }                                         // cok uzun parca
  return false;
}

// sttStream() icin kaynak. >0 ornek, 0 veri yok, -1 parca sonu, -2 iptal, -3 parcayi at
static int livePull(int16_t* out, int maxS) {
  if (!lv) return -2;
  if (lv->pending) { const int r = lv->pending; lv->pending = 0; return r; }
  if (lv->finished) return -1;
  int n = 0;
  if (lv->prePos < lv->preN) {                   // ilk parcanin on kaydi
    while (n < maxS && lv->prePos < lv->preN) out[n++] = recAt(lv->prePos++);
    lv->segIn += n;
    return n;
  }
  if (!lv->waiting && lv->qCnt) {                // kuyruktaki ornekler (konusma basi / tasan)
    while (n < maxS && lv->qCnt) {
      out[n++] = mulawTab[lv->q[lv->qHead]];
      lv->qHead = (lv->qHead + 1) % SEG_PRE;
      lv->qCnt--;
    }
    return n;
  }
  if (!lv->stopping) {
    const uint32_t el = millis() - lv->t0;
    if (stopReq) return liveFinish(-2);            // ekrandan cikildi
    if (finishReq) {                               // "Bitti": hemen gonder
      finishReq = false;
      if (!lv->anySpeech) return liveFinish(-2);
      liveStop();
    }
    if (lv->button && digitalRead(PIN_BOOT_BTN) != LOW) {
      if (el < MIN_REC_MS) return liveFinish(-2);  // cok kisa basis
      liveStop();
    }
    if (!lv->button && !lv->anySpeech && el > lv->waitMs) return liveFinish(-2);   // hic konusulmadi
    if (!lv->stopping && el > lv->maxMs) { lv->hitLimit = true; liveStop(); }
  }
  uint8_t* u = lv->u;
  int got = -1;
  if (micSb) {
    got = (int)xStreamBufferReceive(micSb, u, min(maxS, 512), lv->stopping ? 0 : pdMS_TO_TICKS(30));
    if (!got && lv->stopping) got = -1;
  }
  if (got < 0) {                                   // kayit bitti
    if (!lv->anySpeech) return liveFinish(-2);
    if (lv->waiting) return liveFinish(-1);
    return liveFinish((!lv->button && lv->voiced * 20 < WAKE_MIN_SPEECH_MS) ? -3 : -1);
  }
  bool carry = false;                              // parca bu blokta bittiyse kalan ornekler kuyruga
  for (int i = 0; i < got; i++) {
    const int16_t v = mulawTab[u[i]];
    if (lv->waiting || carry || lv->qCnt) qPush(u[i]);
    else out[n++] = v;
    if (!lv->waiting) lv->segIn++;
    lv->acc += (int32_t)v * v;
    if (++lv->accN == VAD_FRAME) {
      const float rms = sqrtf((float)(lv->acc / lv->accN));
      lv->acc = 0;
      lv->accN = 0;
      if (liveFrame(rms)) carry = true;
    }
  }
  return n;
}

// Canli kayit + cumle bazli STT. Donus: tum parcalarin metni.
// aborted: hic parca gonderilmedi (cok kisa / konusma yok).
// firstCheck: ilk parcanin metni uygun degilse (or. "Hey Refix" yok) kayit hemen kesilir, *rejected = true.
static String liveTranscribe(bool& aborted, bool (*firstCheck)(const String&) = nullptr, bool* rejected = nullptr) {
  WiFiClientSecure* c = new WiFiClientSecure();    // parcalar arasinda TLS baglantisi acik kalir
  String full;
  int segs = 0;
  float secs = 0;
  int32_t peak = 0;
  uint32_t lastWait = 0;
  if (rejected) *rejected = false;
  while (true) {
    SegResult res;
    const String part = sttStream(*c, livePull, res, true);
    if (res == SEG_ABORT) break;
    if (res == SEG_OK) {
      segs++;
      secs += sttSamples / (float)REC_RATE;
      if (sttPeak > peak) peak = sttPeak;
      lastWait = sttWaitMs;
      VLOGF("[STT] Parça %d (%.1f sn ses, yanıt %lu ms): \"%s\"\n", segs, sttSamples / (float)REC_RATE,
            (unsigned long)sttWaitMs, part.c_str());
      if (part.length()) { if (full.length()) full += ' '; full += part; }
      if (lv->partial) setHeard(full);
      if (segs == 1 && firstCheck && !firstCheck(full)) { if (rejected) *rejected = true; break; }
    }
    if (lv->finished && !lv->pending) break;
  }
  if (!lv->finished) { micEnd(); lv->finished = true; }
  c->stop();
  delete c;
  const bool hitLimit = lv->hitLimit;
  const uint32_t tStop = lv->tStop;
  sttPeak = peak;
  aborted = (segs == 0);
  if (aborted || (rejected && *rejected)) return full;
  char tail[48] = "";
  if (tStop) snprintf(tail, sizeof(tail), " | kayıt bitişinden %lu ms sonra hazır", (unsigned long)(millis() - tStop));
  VLOGF("[REC] %.1f sn ses, %d parça, son parça yanıtı %lu ms%s%s%s\n", secs, segs, (unsigned long)lastWait, tail,
        hitLimit ? " | süre sınırına ulaşıldı" : "", micDropped ? " | UYARI: ağ yetişemedi, ses kaybı" : "");
  return full;
}

// ======================= SOHBET =======================
// Wi-Fi'ye baglan; olmazsa hatayi ekrana yaz

static bool connectWifi() {
  if (!netConnected()) {
    setPhase(VoicePhase::Connecting);
    if (!netWifi()) {
      if (stopReq) return false;
      const NetCreds cr = netReadCreds();
      const uint8_t r = netLastReason();
      const char* d;
      if (!cr.ssid.length())                        d = "Ağ ayarlı değil. Seri monitörden: iris wifi Ad,Şifre";
      else if (r == 14 || r == 15 || r == 202 || r == 204) d = "Şifre yanlış olabilir. Seri monitörden: iris wifi Ad,Şifre";
      else if (r == 201 || r == 0)                  d = "Ağı bulamadım. 2.4 GHz ağ mı, adı doğru mu?";
      else                                          d = "Sinyal zayıf olabilir. Beni modeme yaklaştır.";
      fail("Wi-Fi'ye bağlanamadım", d, "Wi-Fi");
      return false;
    }
  }
  return true;
}

// Wi-Fi, kayit tamponu ve anahtar hazir mi; degilse hazirla. false: hata ekranda
static bool ensureReady() {
  if (!connectWifi()) return false;
  if (!recBuf && !audioBufAlloc(TLS_RESERVE)) {
    fail("Belleğim yetmedi", "Ayrıntı seri monitörde (iris durum).", "Bellek");
    return false;
  }
  if (!netReadCreds().key.length()) {
    fail("Anahtar yok", "OpenRouter anahtarını seri monitörden gir: iris anahtar sk-or-...", "Anahtar");
    return false;
  }
  return true;
}

enum class Heard : uint8_t { Ok, Nothing, WakeOnly, Unclear, Cancel };

static Heard listen(bool button, bool follow, String& out) {
  out = "";
  if (stopReq) return Heard::Cancel;
  talkReq = finishReq = false;
  netCancel = false;                               // konusma tam biterken gelen "araya gir" dinlemeyi kesmesin
  if (!ensureReady()) return Heard::Cancel;
  micFlush();
  micResetFilter();
  audioBeep(1000, 60);                             // "dinliyorum"
  if (!button) { delay(150); micFlush(); }         // bip sesi kayda girmesin
  setTexts(&out, &out, &out);
  setPhase(VoicePhase::Listening);
  ledOn();
  // Tusla konusmada tus basili kaldikca ses canli olarak STT'ye akar; digerinde susunca biter
  bool aborted = true;
  String text;
  if (!liveSetup(button, 0, button, button ? 0 : QUESTION_END_SIL_MS, LIVE_MAX_MS, true)) {
    ledOff();
    fail("Belleğim yetmedi", "Ayrıntı seri monitörde (iris durum).", "Bellek");
    return Heard::Cancel;
  }
  lv->waitMs = follow ? VOICE_FOLLOW_MS : QUESTION_WAIT_MS;
  if (micStart(0)) text = liveTranscribe(aborted);
  else VLOGLN("[REC] Mikrofon görevi başlatılamadı");
  ledOff();
  micLvl = 0;
  micFlush();
  if (stopReq) return Heard::Cancel;
  if (aborted) return Heard::Nothing;
  if (sttPeak < 150) VLOGLN("[REC] UYARI: Kayıt neredeyse sessiz. \"ses mik\" ile mikrofonu test et.");
  VLOGF("[STT] Soru: \"%s\"\n", text.c_str());
  if (!hasWords(text)) return Heard::Unclear;
  out = text;
  return Heard::Ok;
}

// Soruyu cevaplar ve soyler. false: hata (ekranda) ya da cikildi
static bool answer(const String& q) {
  const uint32_t t0 = millis();
  const String none;
  setTexts(&q, &none, &none);
  setPhase(VoicePhase::Thinking);
  VLOGLN("[LLM] Cevap isteniyor...");
  const String a = llmAsk(q);
  if (stopReq) return false;
  VLOGF("[LLM] (%lu ms) \"%s\"\n", (unsigned long)(millis() - t0), a.c_str());
  if (!a.length()) { fail("Cevap alamadım", "İnternet ya da OpenRouter bakiyesi. Ayrıntı seri monitörde.", "LLM"); return false; }
  llmRemember(q, a);
  const String spoken = cleanForSpeech(a);
  setAnswer(spoken);
  setPhase(VoicePhase::Speaking);
  const uint32_t ts = millis();
  const bool ok = ttsSpeak(spoken);
  if (stopReq) return false;
  if (netCancel) { netCancel = false; VLOGLN("[SES] Araya girildi, dinliyorum"); return true; }
  if (!ok) { fail("Sesim çıkmadı", "Ayrıntı seri monitörde.", "TTS"); return false; }
  statOk++;
  VLOGF("[TUR] Tamamlandı. Konuşma %lu ms, toplam %lu ms (başarılı tur: %lu)\n", (unsigned long)(millis() - ts),
        (unsigned long)(millis() - t0), (unsigned long)statOk);
  return true;
}

// Dinle -> cevapla -> ek soruyu dinle ... Hic konusulmazsa beklemeye doner.
// first: soru zaten biliniyor ("Hey Refix, ..." ile geldi)
static void conversation(bool button, const String* first) {
  bool follow = false;
  if (first) {
    if (!answer(*first)) return;
    follow = true;
  }
  while (!stopReq) {
    String q;
    const Heard h = listen(button, follow, q);
    button = false;
    if (h == Heard::Cancel) return;
    if (h == Heard::Nothing) {
      VLOGLN(follow ? "[SES] Ek soru gelmedi, beklemeye dönüldü" : "[SES] Soru gelmedi, beklemeye dönüldü");
      if (!follow) audioBeep(500, 80);
      break;
    }
    if (h == Heard::WakeOnly) { follow = false; continue; }
    if (h == Heard::Unclear) { fail("Anlayamadım", "Bir daha söyler misin? Geriye yasla ve tekrar dene.", "STT"); return; }
    if (!answer(q)) return;
    follow = true;
  }
  if (stopReq) return;
  const String none;
  setTexts(nullptr, nullptr, &none);
  setPhase(VoicePhase::Idle);
}


// Her test GECTI / UYARI / KALDI / ATLANDI ve kisa bir aciklama uretir; sonunda ozet basilir.
struct TestResult { const char* name; int state; String detail; };   // 1 gecti, 2 uyari, 0 kaldi, -1 atlandi
static TestResult testResults[12];
static int   testCount = 0;
static float micNoiseFloor = 0;
static bool  micAlive = false;


static const char* testTag(int st) {
  switch (st) { case 1: return "GEÇTİ  "; case 2: return "UYARI  "; case 0: return "KALDI  "; default: return "ATLANDI"; }
}

static void testAdd(const char* name, int state, const String& detail) {
  if (testCount < 12) testResults[testCount++] = { name, state, detail };
  VLOGF("[TEST] [%s] %-22s %s\n", testTag(state), name, detail.c_str());
}

static float toDb(float ratio) { return 20.0f * log10f(ratio < 1e-6f ? 1e-6f : ratio); }

// 0.5 sn ham veri okur: veri geliyor mu, takili mi, gurultu tabani ne
static void testMicAlive() {
  int32_t raw[240];
  for (int i = 0; i < 10; i++) micReadRaw(raw, 240, 20);   // yerlesme
  uint32_t total = 0, zeros = 0, ones = 0, changes = 0;
  int32_t prevRaw = 0, hpX = 0, hpY = 0;
  double sumSq = 0;
  const uint32_t tEnd = millis() + 500;
  while ((int32_t)(millis() - tEnd) < 0) {
    const int n = micReadRaw(raw, 240, 100);
    for (int i = 0; i < n; i++) {
      const int32_t v = raw[i];
      total++;
      if (v == 0) zeros++;
      else if (v == -1) ones++;
      if (v != prevRaw) changes++;
      prevRaw = v;
      const int32_t x = v >> MIC_SHIFT;
      const int32_t y = x - hpX + ((hpY * 255) >> 8);
      hpX = x; hpY = y;
      sumSq += (double)y * y;
    }
  }
  micAlive = false;
  if (total < 1000)            { testAdd("Mikrofon veri akışı", 0, "I2S'ten veri okunamadı (" + String(total) + " örnek)"); return; }
  if (zeros > total * 9 / 10)  { testAdd("Mikrofon veri akışı", 0, "ham veri hep 0: SD / VDD / GND kablosu ya da L/R pini"); return; }
  if (ones > total * 9 / 10)   { testAdd("Mikrofon veri akışı", 0, "ham veri hep 0xFFFFFFFF: SD hattı havada ya da kısa devre"); return; }
  if (changes < total / 20)    { testAdd("Mikrofon veri akışı", 0, "veri değişmiyor (takılı): SCK / WS bağlantısı"); return; }
  micAlive = true;
  micNoiseFloor = max(1.0f, sqrtf((float)(sumSq / total)));
  const String d = String(total) + " örnek, " + micSlotName() + " kanal, gürültü tabanı RMS " + String(micNoiseFloor, 1);
  testAdd("Mikrofon veri akışı", micNoiseFloor > 2000 ? 2 : 1, micNoiseFloor > 2000 ? d + " (çok gürültülü)" : d);
}

// Hoparlorden toneAmp genlikli TONE_HZ (0 = sessizlik) calarken mikrofonu ayni anda kaydeder.
// Goertzel ile ton frekansindaki genligi dondurur.
static float playAndListen(int32_t toneAmp, int ms) {
  static int16_t sineTab[16];
  static bool tabReady = false;
  if (!tabReady) {
    for (int i = 0; i < 16; i++) sineTab[i] = (int16_t)(32767.0f * sinf(2.0f * PI * i / 16.0f));
    tabReady = true;
  }
  int32_t* txb = (int32_t*)malloc(2 * 240 * sizeof(int32_t));
  if (!txb) return 0;
  int32_t* rxb = txb + 240;
  for (int i = 0; i < 10; i++) micReadRaw(rxb, 240, 20);
  const float coeff = 2.0f * cosf(2.0f * PI * TONE_HZ / (float)AUDIO_RATE);
  float s1 = 0, s2 = 0;
  uint32_t n = 0;
  int32_t hpX = 0, hpY = 0;
  int ph = 0;
  for (int b = 0; b < ms / 10; b++) {               // 240 ornek = 10 ms
    for (int i = 0; i < 240; i++) {
      txb[i] = toneAmp ? ((int32_t)sineTab[ph] * toneAmp / 32767) << 16 : 0;
      ph = (ph + 1) & 15;
    }
    audioWrite(txb, 240);
    const int got = micReadRaw(rxb, 240, 100);
    if (b < 20) continue;                           // ilk 200 ms: DMA gecikmesi + oturma
    for (int i = 0; i < got; i++) {
      const int32_t x = rxb[i] >> MIC_SHIFT;
      const int32_t y = x - hpX + ((hpY * 255) >> 8);
      hpX = x; hpY = y;
      const float s0 = (float)y + coeff * s1 - s2;
      s2 = s1; s1 = s0;
      n++;
    }
  }
  free(txb);
  delay(100);                                       // kuyruktaki ton bitsin
  const float power = s1 * s1 + s2 * s2 - coeff * s1 * s2;
  return n ? 2.0f * sqrtf(power > 0 ? power : 0) / n : 0;
}

// Hoparlor -> mikrofon geri besleme: ikisinin de gercekten calistigini objektif dogrular
static void testLoopback() {
  if (!micAlive) { testAdd("Hoparlör→mikrofon tonu", -1, "mikrofon veri vermediği için yapılamadı"); return; }
  VLOGF("[TEST] Hoparlörden 1 sn %d Hz ton çalınıyor ve mikrofonla dinleniyor...\n", TONE_HZ);
  const float off = playAndListen(0, 1200);
  const float on  = playAndListen((int32_t)8000 * VOICE_VOLUME_PCT / 100, 1200);
  const float db = toDb(on / (off > 0.5f ? off : 0.5f));
  const String d = String(TONE_HZ) + " Hz: sessizlikte " + String(off, 1) + ", tonda " + String(on, 1) + " (" + String(db, 1) + " dB)";
  if (db >= 15)     testAdd("Hoparlör→mikrofon tonu", 1, d + ", hoparlör ve mikrofon çalışıyor");
  else if (db >= 6) testAdd("Hoparlör→mikrofon tonu", 2, d + ", zayıf: ses düşük ya da hoparlör uzak");
  else              testAdd("Hoparlör→mikrofon tonu", 0, d + ", duyulmadı: amfinin DIN / 5V / GND'si ya da hoparlör kabloları");
}

static void testTtsStt() {
  const char* phrase = "Test bir iki üç. Hoparlör çalışıyor.";
  VLOGF("[TEST] TTS: \"%s\" seslendiriliyor...\n", phrase);
  size_t captured = 0;
  const uint32_t t0 = millis();
  const bool ok = ttsSpeak(phrase, true, &captured);
  const uint32_t ttsMs = millis() - t0;
  if (!ok || captured < REC_RATE / 4) {
    testAdd("TTS (metin→ses)", 0, "ses gelmedi: model / ses adı (ayrıntı yukarıda)");
    testAdd("STT (ses→metin)", -1, "TTS sesi olmadığı için yapılamadı");
    return;
  }
  testAdd("TTS (metin→ses)", 1, String(captured / (float)REC_RATE, 1) + " sn ses, " + String(ttsMs) + " ms");
  const uint32_t t1 = millis();
  const String text = sttFromBuffer(captured);
  const uint32_t sttMs = millis() - t1;
  String low = text; low.toLowerCase();
  if (!text.length())                                       testAdd("STT (ses→metin)", 0, "metin gelmedi (ayrıntı yukarıda)");
  else if (low.indexOf("test") >= 0 || low.indexOf("iki") >= 0) testAdd("STT (ses→metin)", 1, "\"" + text + "\" (" + String(sttMs) + " ms)");
  else                                                      testAdd("STT (ses→metin)", 2, "\"" + text + "\": beklenen metinle eşleşmedi");
}

static void runTests(bool cloud) {
  testCount = 0;
  VLOGLN("[TEST] ================= TEST BAŞLIYOR =================");
  const uint32_t t0 = millis();
  bool net = netWifi();
  if (!net) testAdd("Wi-Fi bağlantısı", 0, String(netWifiStatusText()) + ": 2.4 GHz ağ adını ve şifreyi kontrol et");
  else {
    const int r = WiFi.RSSI();
    const String d = WiFi.SSID() + ", " + String(r) + " dBm, kanal " + String(WiFi.channel());
    testAdd("Wi-Fi bağlantısı", r < -78 ? 2 : 1, r < -78 ? d + " (sinyal zayıf)" : d);
    String ip; uint32_t ms;
    if (netResolve(ip, ms)) testAdd("DNS çözümleme", 1, "openrouter.ai → " + ip + " (" + String(ms) + " ms)");
    else { testAdd("DNS çözümleme", 0, "openrouter.ai çözülemedi: modemin internetini kontrol et"); net = false; }
    if (net && netTlsProbe(ms)) testAdd("HTTPS (TLS) bağlantısı", ms > 4000 ? 2 : 1, String(ms) + " ms");
    else if (net) { testAdd("HTTPS (TLS) bağlantısı", 0, "openrouter.ai:443 açılamadı (bellek ya da ağ)"); net = false; }
  }
  bool keyOk = false;
  if (net) { keyOk = netCheckKey(); testAdd("OpenRouter anahtarı", keyOk ? 1 : 0, keyOk ? "geçerli" : "geçersiz ya da erişilemedi"); }
  else testAdd("OpenRouter anahtarı", -1, "internet yok");
  testMicAlive();
  testLoopback();
  if (cloud) {
    if (net && keyOk) {
      const uint32_t t1 = millis();
      const String a = llmAsk("Bu bir bağlantı testidir. Sadece 'tamam' yaz.", false);
      if (a.length()) testAdd("LLM cevabı", 1, "\"" + a.substring(0, 40) + "\" (" + String(millis() - t1) + " ms)");
      else            testAdd("LLM cevabı", 0, "cevap yok: model adı / bakiye (ayrıntı yukarıda)");
      if (recBuf) testTtsStt();
      else testAdd("TTS (metin→ses)", -1, "kayıt tamponu yok");
    } else {
      testAdd("LLM cevabı", -1, "internet ya da anahtar yok");
      testAdd("TTS (metin→ses)", -1, "internet ya da anahtar yok");
    }
  }

  int pass = 0, warn = 0, failN = 0, skip = 0;
  Serial.println();
  Serial.println("================== TEST SONUÇLARI ==================");
  for (int i = 0; i < testCount; i++) {
    const TestResult& t = testResults[i];
    if (t.state == 1) pass++; else if (t.state == 2) warn++; else if (t.state == 0) failN++; else skip++;
    Serial.printf("  [%s] %s\n             %s\n", testTag(t.state), t.name, t.detail.c_str());
  }
  Serial.println("----------------------------------------------------");
  Serial.printf("  %d geçti, %d uyarı, %d kaldı, %d atlandı  (%.1f sn)\n", pass, warn, failN, skip, (millis() - t0) / 1000.0);
  Serial.println("====================================================");
  String note = "Test: " + String(pass) + " geçti";
  if (warn) note += ", " + String(warn) + " uyarı";
  if (failN) note += ", " + String(failN) + " kaldı";
  note += ". Ayrıntı seri monitörde.";
  setNote(note);
}

// 0..32767 araligindaki degeri 30 karakterlik cubuga cevirir (logaritmik)
static String levelBar(int32_t v) {
  int len = 0;
  if (v > 0) len = (int)((20.0f * log10f((float)v) - 20.0f) / 2.4f);   // ~20 dB -> 0, ~90 dB -> 30
  len = constrain(len, 0, 30);
  String s = "|";
  for (int i = 0; i < 30; i++) s += (i < len) ? '#' : ' ';
  return s + "|";
}

// Mikrofonu canli izler: "iris mik". Ham veriyi de kontrol eder (kablo / slot hatasi).
static void micMeter(int seconds) {
  VLOGF("[MIK] %d sn canlı ölçüm başlıyor: konuş, alkışla, sus...\n", seconds);
  int32_t* raw = (int32_t*)malloc(480 * sizeof(int32_t));
  if (!raw) return;
  int32_t hpX = 0, hpY = 0, maxPeak = 0;
  uint32_t zeroRaw = 0, onesRaw = 0, totalRaw = 0;
  const uint32_t tEnd = millis() + seconds * 1000UL;
  while ((int32_t)(millis() - tEnd) < 0 && !stopReq) {
    int32_t peak = 0; int64_t sum = 0; int cnt = 0;
    const uint32_t tWin = millis() + 200;
    while ((int32_t)(millis() - tWin) < 0) {
      const int frames = micReadRaw(raw, 480, 100);
      for (int i = 0; i < frames; i++) {
        totalRaw++;
        if (raw[i] == 0) zeroRaw++;
        else if (raw[i] == -1) onesRaw++;
        const int32_t x = raw[i] >> MIC_SHIFT;
        const int32_t y = x - hpX + ((hpY * 255) >> 8);
        hpX = x; hpY = y;
        const int32_t a = abs(clip16(y));
        if (a > peak) peak = a;
        sum += (int64_t)y * y;
        cnt++;
      }
    }
    if (peak > maxPeak) maxPeak = peak;
    const int32_t rms = cnt ? (int32_t)sqrtf((float)(sum / cnt)) : 0;
    micLvl = levelOf(rms);
    VLOGF("[MIK] tepe %5ld  rms %5ld  %s\n", (long)peak, (long)rms, levelBar(rms).c_str());
  }
  free(raw);
  micLvl = 0;
  VLOGF("[MIK] Bitti. En yüksek tepe: %ld\n", (long)maxPeak);
  if (totalRaw && zeroRaw > totalRaw * 9 / 10)       VLOGLN("[MIK] SORUN: Ham veri hep 0. SD kablosunu ve L/R pinini kontrol et.");
  else if (totalRaw && onesRaw > totalRaw * 9 / 10)  VLOGLN("[MIK] SORUN: Ham veri hep 0xFFFFFFFF. SD hattı boşta / kısa devre olabilir.");
  else if (maxPeak < 150)                            VLOGLN("[MIK] UYARI: Seviye çok düşük. Mikrofona yaklaş ya da MIC_SHIFT'i 1-2 azalt.");
  else if (maxPeak >= 32000)                         VLOGLN("[MIK] UYARI: Kırpılma var. MIC_SHIFT'i 1 artır.");
  else                                               VLOGLN("[MIK] Mikrofon çalışıyor.");
}

// ======================= SERI ISLER =======================
static void runJob() {
  const Job j = job;
  xSemaphoreTake(txtLock, portMAX_DELAY);
  const String arg = jobArg;
  xSemaphoreGive(txtLock);
  job = Job::None;
  const String none;
  switch (j) {
    case Job::Ask:
      if (ensureReady() && answer(arg)) { setTexts(nullptr, nullptr, &none); setPhase(VoicePhase::Idle); }
      break;
    case Job::Say: {
      if (!ensureReady()) break;
      const String spoken = cleanForSpeech(arg);
      setTexts(&none, &spoken, &none);
      setPhase(VoicePhase::Speaking);
      const bool ok = ttsSpeak(spoken);
      if (stopReq) break;
      if (!ok && !netCancel) { fail("Sesim çıkmadı", "Ayrıntı seri monitörde.", "TTS"); break; }
      netCancel = false;
      setPhase(VoicePhase::Idle);
      break;
    }
    case Job::Test:
    case Job::TestFull:
      setNote("Test ediliyor");
      setPhase(VoicePhase::Busy);
      if (!recBuf && netWifi()) audioBufAlloc(TLS_RESERVE);
      runTests(j == Job::TestFull);
      setPhase(VoicePhase::Idle);
      break;
    case Job::Mic:
      setNote("Mikrofonu ölçüyorum");
      setPhase(VoicePhase::Busy);
      micMeter(5);
      setTexts(nullptr, nullptr, &none);
      setPhase(VoicePhase::Idle);
      break;
    case Job::Key: {
      setNote("Anahtarı kontrol ediyorum");
      setPhase(VoicePhase::Busy);
      const bool ok = netWifi() && netCheckKey();
      const String n = ok ? "Anahtar geçerli. Harcama seri monitörde." : "Anahtar doğrulanamadı. Ayrıntı seri monitörde.";
      setNote(n);
      setPhase(VoicePhase::Idle);
      break;
    }
    case Job::Scan:
      setNote("Ağları tarıyorum");
      setPhase(VoicePhase::Busy);
      netWifiScan();
      setTexts(nullptr, nullptr, &none);
      setPhase(VoicePhase::Idle);
      break;
    case Job::Clock:
      setNote("I2S saatini ölçüyorum");
      setPhase(VoicePhase::Busy);
      clockTest();
      setTexts(nullptr, nullptr, &none);
      setPhase(VoicePhase::Idle);
      break;
    case Job::Tone:
      audioBeep(523, 150); audioBeep(659, 150); audioBeep(784, 250);
      VLOGLN("[TON] Üç notalı test sesi çalındı");
      break;
    default:
      break;
  }
  netCancel = false;
}

// ======================= GOREV =======================
// Ekran tamponu tamken yapilir. Wi-Fi baglantisi (DHCP, olaylar), I2S kesmesi ve sifreleme donaniminin kilitleri
// IDF'de ilk kullanimda bir kez ayrilip hic birakilmayan kucuk nesneler olusturur. Tampon kuculduktan sonra


// ======================= TEST: SAAT VE PIN =======================
// "iris saat": I2S saatini (BCLK/WS) mikrofonsuz ölçer. Mikrofon bağlı olmasa da I2S DMA akar; saniyedeki
// kare sayısı = gerçek WS saati. Beklenen: AUDIO_RATE (24000). Sapma >%2 ise saat ya da sürücü sorunu.
static void clockTest() {
  if (!audioOn()) { VLOGLN("[SAAT] I2S açık değil (ses donanımı başlamadı)"); return; }
  static int32_t buf[240];
  micFlush();
  for (int i = 0; i < 5; i++) micReadRaw(buf, 240, 50);   // DMA otursun
  uint32_t total = 0;
  int64_t sum = 0, absMax = 0;
  const uint32_t t0 = millis();
  while (millis() - t0 < 2000) {
    const int n = micReadRaw(buf, 240, 100);
    for (int i = 0; i < n; i++) { total++; sum += (buf[i] >> 14); const int64_t a = llabs((int64_t)(buf[i] >> 14)); if (a > absMax) absMax = a; }
  }
  const uint32_t dt = millis() - t0;
  const float rate = total * 1000.0f / dt;
  const float dev = (rate - AUDIO_RATE) * 100.0f / AUDIO_RATE;
  VLOGF("[SAAT] BCLK GPIO %d, WS GPIO %d | %lu kare / %lu ms = %.0f Hz (beklenen %lu Hz, sapma %+.2f%%)\n",
        PIN_I2S_BCLK, PIN_I2S_WS, (unsigned long)total, (unsigned long)dt, rate, (unsigned long)AUDIO_RATE, dev);
  VLOGF("[SAAT] WS (LRC) = %.2f kHz; BCLK = WS x 64 = %.3f MHz (32 bit x 2 slot)\n", rate / 1000.0f, rate * 64 / 1e6f);
  VLOGF("[SAAT] Mikrofon verisi: ortalama %lld, en büyük genlik %lld (mikrofon yoksa ~0 ya da sabit)\n",
        (long long)(total ? sum / (int64_t)total : 0), (long long)absMax);
  VLOGF("[SAAT] Sonuç: %s\n", fabsf(dev) < 2.0f ? "SAAT DOĞRU" : "SAAT SAPMASI VAR: pinleri ve sürücüyü kontrol et");
}

// ======================= GÖREV =======================
static void taskMain() {
  const String none;
  setTexts(&none, &none, &none);
  setPhase(VoicePhase::Starting);
  if (PIN_LED >= 0) pinMode(PIN_LED, OUTPUT);
  ledOff();
  pinMode(PIN_BOOT_BTN, INPUT_PULLUP);
  llmSetPersona(irisName());
  VLOGF("[IRIS] Açılıyor | boş heap %u KB, en büyük blok %u KB\n", (unsigned)(ESP.getFreeHeap() / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024));
  netPrintInfo();
  if (!audioBegin()) fail("Ses donanımım yanıt vermiyor", "Mikrofon ve amfi kablolarını kontrol et.", "I2S");
  else setPhase(VoicePhase::Idle);

  for (;;) {
    if (job != Job::None) {
      if (audioOn() || job == Job::Key || job == Job::Scan) runJob();
      else job = Job::None;
      continue;
    }
    if (talkReq) {
      if (!audioOn() && !audioBegin()) { talkReq = false; fail("Ses donanımım yanıt vermiyor", "Mikrofon ve amfi kablolarını kontrol et.", "I2S"); continue; }
      conversation(false, nullptr);
      continue;
    }
    if (audioOn() && digitalRead(PIN_BOOT_BTN) == LOW) {   // BOOT: basili tut -> konus -> birak
      delay(30);
      if (digitalRead(PIN_BOOT_BTN) == LOW) {
        conversation(true, nullptr);
        while (digitalRead(PIN_BOOT_BTN) == LOW) delay(10);
      }
      continue;
    }
    delay(20);
  }
}

static void voiceTaskFn(void*) {
  taskMain();
  vTaskDelete(nullptr);
}

// ======================= DIŞ ARAYÜZ =======================
void voiceStart() {
  if (task) return;
  if (!txtLock) txtLock = xSemaphoreCreateMutex();
  bootHeap = ESP.getFreeHeap();
  bootBlock = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
  stopReq = netCancel = finishReq = false;
  if (xTaskCreate(voiceTaskFn, "iris", TASK_STACK, nullptr, TASK_PRIO, &task) != pdPASS) {
    task = nullptr;
    VLOGLN("[IRIS] Görev başlatılamadı (bellek)");
    phase = VoicePhase::Error;
  }
}

void voiceTalk() {
  talkReq = true;
  if (phase == VoicePhase::Speaking) netCancel = true;   // konusurken: sus ve dinle
}

void voiceFinish() { finishReq = true; }
float voiceMouth() { return audioMouth(); }

// ======================= SERİ KOMUTLAR =======================
static const char* phaseName(VoicePhase p) {
  switch (p) {
    case VoicePhase::Off:        return "kapalı";
    case VoicePhase::Starting:   return "hazırlanıyor";
    case VoicePhase::Connecting: return "Wi-Fi'ye bağlanıyor";
    case VoicePhase::Idle:       return "bekliyor";
    case VoicePhase::Listening:  return "dinliyor";
    case VoicePhase::Thinking:   return "düşünüyor";
    case VoicePhase::Speaking:   return "konuşuyor";
    case VoicePhase::Busy:       return "meşgul";
    default:                     return "hata";
  }
}

static void printHelp() {
  Serial.println();
  Serial.println("Iris komutları (Seri Monitör, 115200, satır sonu: Newline):");
  Serial.println("  iris durum             çalışma durumu, Wi-Fi, bellek, tur sayıları");
  Serial.println("  iris json {...}        siteden gelen pin JSON'unu kaydet (sonra yeniden başlar);  iris json sil: sil");
  Serial.println("  iris pin               pin raporu: JSON'dan gelen pinler, çakışma ve rezerve pin denetimi (mikrofonsuz)");
  Serial.println("  iris saat              I2S saatini (BCLK/WS) ölç (mikrofonsuz)");
  Serial.println("  iris ton               hoparlörden üç notalı test sesi");
  Serial.println("  iris test [tam]        Wi-Fi, DNS, HTTPS, anahtar, mikrofon, hoparlör (tam: + LLM, TTS, STT)");
  Serial.println("  iris mik               mikrofonu 5 sn canlı ölç");
  Serial.println("  iris sor <metin>       yazarak sor, Iris sesli cevaplar (mikrofonsuz)");
  Serial.println("  iris soyle <metin>     metni hoparlörden oku (TTS testi)");
  Serial.println("  iris wifi Ad,Şifre     Wi-Fi'yi karta kaydet (siteden gelenin önüne geçer);  iris wifi tara: ağları listele");
  Serial.println("  iris anahtar sk-or-... OpenRouter anahtarını karta kaydet;  iris anahtar: kontrol et");
  Serial.println("  iris sil               seriden kaydedilen Wi-Fi ve anahtarı sil (siteden gelen kalır)");
  Serial.println("  iris sifirla           sohbet geçmişini temizle");
  Serial.println("BOOT tuşu: basılı tut, konuş, bırak.");
  Serial.println();
}

static void printStatus() {
  const NetCreds c = netReadCreds();
  VLOGF("[IRIS] Sürüm %s | durum: %s | tur: %lu başarılı, %lu hatalı | son hata: %s | geçmiş %d tur\n", IRIS_VERSION,
        phaseName(phase), (unsigned long)statOk, (unsigned long)statFail, lastError, llmHistoryCount());
  VLOGF("[IRIS] Ağ: \"%s\", şifre %s, anahtar %s\n", c.ssid.c_str(), netMask(c.pass).c_str(), netMask(c.key).c_str());
  if (WiFi.status() == WL_CONNECTED)
    VLOGF("[IRIS] Wi-Fi bağlı: %s, %d dBm, IP %s\n", WiFi.SSID().c_str(), WiFi.RSSI(), WiFi.localIP().toString().c_str());
  else
    VLOGF("[IRIS] Wi-Fi bağlı değil (%s), ilk istekte bağlanır\n", netWifiStatusText());
  VLOGF("[IRIS] Boş heap %u KB (en az %u KB), en büyük blok %u KB, kayıt tamponu %.1f sn\n", (unsigned)(ESP.getFreeHeap() / 1024),
        (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT) / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024), recCap / (float)REC_RATE);
  VLOGF("[IRIS] Açılışta: boş heap %u KB, en büyük blok %u KB\n", (unsigned)(bootHeap / 1024), (unsigned)(bootBlock / 1024));
  if (task) VLOGF("[IRIS] Görev yığını: en az %u bayt boş kaldı\n", (unsigned)uxTaskGetStackHighWaterMark(task));
}

static void queueJob(Job j, const String& arg = String()) {
  if (job != Job::None) { VLOGLN("[IRIS] Önceki iş sürüyor, bitince tekrar dene."); return; }
  if (!txtLock) txtLock = xSemaphoreCreateMutex();
  xSemaphoreTake(txtLock, portMAX_DELAY);
  jobArg = arg;
  xSemaphoreGive(txtLock);
  job = j;
}

void voiceCommand(const String& line) {
  String cmd = line, arg;
  cmd.trim();
  const int sp = cmd.indexOf(' ');
  if (sp > 0) { arg = cmd.substring(sp + 1); arg.trim(); cmd = cmd.substring(0, sp); }
  cmd.toLowerCase();
  String a = arg;
  a.toLowerCase();

  if (cmd == "" || cmd == "yardim" || cmd == "yardım" || cmd == "?") printHelp();
  else if (cmd == "durum") printStatus();
  else if (cmd == "pin") irisPinReport();
  else if (cmd == "json") {
    // Siteden gelen DeviceConfig JSON'unu seriden ver: iris json {"v":1,"board":...}
    JsonDocument d;
    if (!arg.length()) { VLOGLN("[IRIS] Kullanım: iris json {\"v\":1,\"board\":\"...\",\"chip\":\"...\",\"modules\":[...]}  |  iris json sil"); return; }
    if (a == "sil") {
      Preferences p; p.begin(NVS_NS, false); p.remove("config"); p.end();
      VLOGLN("[IRIS] JSON silindi, yeniden başlatılıyor (varsayılan pinler)"); delay(300); ESP.restart(); return;
    }
    const DeserializationError e = deserializeJson(d, arg);
    if (e || !d["modules"].is<JsonArray>() || !d["modules"].size()) { VLOGF("[IRIS] JSON geçersiz: %s (modules dizisi gerekli)\n", e ? e.c_str() : "modules yok/boş"); return; }
    if (arg.length() > 3072) { VLOGLN("[IRIS] JSON çok büyük (en çok 3072 bayt)"); return; }
    Preferences p; p.begin(NVS_NS, false); const bool ok = p.putString("config", arg) == arg.length(); p.end();
    if (!ok) { VLOGLN("[IRIS] JSON kaydedilemedi"); return; }
    VLOGF("[IRIS] JSON kaydedildi (%u bayt), yeniden başlatılıyor; sonra \"iris pin\" ile doğrula\n", (unsigned)arg.length());
    delay(300); ESP.restart();
  }
  else if (cmd == "saat") queueJob(Job::Clock);
  else if (cmd == "wifi") {
    if (!arg.length()) {
      const NetCreds c = netReadCreds();
      VLOGF("[IRIS] Kayıtlı ağ: \"%s\" (şifre %s). Değiştirmek için: iris wifi Ad,Şifre\n", c.ssid.c_str(), netMask(c.pass).c_str());
    } else if (a == "tara") queueJob(Job::Scan);
    else {
      const int comma = arg.indexOf(',');        // ag adinda virgul olamaz, sifrede olabilir
      String ssid = comma < 0 ? arg : arg.substring(0, comma), pass = comma < 0 ? String() : arg.substring(comma + 1);
      ssid.trim();
      if (!ssid.length()) { VLOGLN("[IRIS] Kullanım: iris wifi AğAdı,Şifre"); return; }
      netSaveWifi(ssid, pass);
      VLOGF("[IRIS] Wi-Fi kaydedildi: \"%s\" (şifre %s).\n", ssid.c_str(), netMask(pass).c_str());
      if (ssid.endsWith("_5G") || ssid.endsWith("-5G"))
        VLOGLN("[IRIS] DİKKAT: ESP32 yalnızca 2.4 GHz ağlara bağlanır; \"_5G\" ile biten ağı görmez.");
    }
  }
  else if (cmd == "anahtar") {
    if (!arg.length()) {
      VLOGF("[IRIS] Anahtar: %s. Kontrol ediliyor...\n", netMask(netReadCreds().key).c_str());
      queueJob(Job::Key);
    } else {
      if (!arg.startsWith("sk-")) VLOGLN("[IRIS] UYARI: OpenRouter anahtarları genelde \"sk-or-\" ile başlar.");
      netSaveKey(arg);
      VLOGF("[IRIS] Anahtar kaydedildi: %s\n", netMask(arg).c_str());
    }
  }
  else if (cmd == "sil") { netClearCreds(); VLOGLN("[IRIS] Seriden kaydedilen Wi-Fi ve anahtar silindi (siteden gelenler kalır)."); }
  else if (cmd == "sor") {
    if (!arg.length()) VLOGLN("[IRIS] Kullanım: iris sor Bugün hava nasıl?");
    else queueJob(Job::Ask, arg);
  }
  else if (cmd == "soyle" || cmd == "söyle") {
    if (!arg.length()) VLOGLN("[IRIS] Kullanım: iris soyle Merhaba dünya");
    else queueJob(Job::Say, arg);
  }
  else if (cmd == "test") queueJob(a == "tam" ? Job::TestFull : Job::Test);
  else if (cmd == "mik") queueJob(Job::Mic);
  else if (cmd == "ton") queueJob(Job::Tone);
  else if (cmd == "sifirla" || cmd == "sıfırla") { llmForget(); VLOGLN("[IRIS] Sohbet geçmişi temizlendi"); }
  else VLOGLN("[IRIS] Bilinmeyen komut. \"iris yardim\" yaz.");
}

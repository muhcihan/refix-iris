#include "HalAudio.h"

#include "driver/i2s_std.h"
#include "esp_heap_caps.h"

// Neden driver/i2s.h degil? Eski (legacy) I2S surucusu core 3.x'te deprecated; yeni i2s_std API'si
// tek kontrolcude TX + RX'i i2s_new_channel(&cfg, &tx, &rx) ile dogrudan full-duplex acar.

static i2s_chan_handle_t txChan = nullptr, rxChan = nullptr;
// INMP441 L/R -> GND = sol kanal. Acilista otomatik bulunur, bulunan kanal sonraki acilislarda once denenir.
static i2s_std_slot_mask_t micSlot = I2S_STD_SLOT_RIGHT;

constexpr int DMA_DESC = 8, DMA_FRAMES = 240;   // 8 x 10 ms @ 24 kHz

// Calisma tamponlari yalnizca ses acikken ayrilir (statik bellek baska islere kalsin).
// rx: mikrofon okumalari (mikrofon gorevi ya da Asistan gorevi, ayni anda degil)
// tx: hoparlore giden blok (TTS halka tamponu, dogrudan calma ya da bip; ayni anda degil)
struct AudioWork { int32_t rx[240]; int32_t tx[256]; };
static AudioWork* work = nullptr;

// ======================= G.711 MU-LAW =======================
int16_t mulawTab[256];
static bool mulawReady = false;

uint8_t mulawEnc(int16_t s) {
  const int sign = (s < 0) ? 0x80 : 0;
  int v = sign ? -(int32_t)s : s;
  if (v > 32635) v = 32635;
  v += 0x84;
  int exp = 7;
  for (int m = 0x4000; (v & m) == 0 && exp > 0; m >>= 1) exp--;
  const int mant = (v >> (exp + 3)) & 0x0F;
  return (uint8_t)~(sign | (exp << 4) | mant);
}

static void mulawInit() {
  if (mulawReady) return;
  for (int i = 0; i < 256; i++) {
    const uint8_t u = ~i;
    const int exp = (u >> 4) & 7, mant = u & 0x0F;
    const int v = (((mant << 3) + 0x84) << exp) - 0x84;
    mulawTab[i] = (u & 0x80) ? -v : v;
  }
  mulawReady = true;
}

// ======================= I2S =======================
static void i2sDeinit() {
  if (txChan) { i2s_channel_disable(txChan); i2s_del_channel(txChan); txChan = nullptr; }
  if (rxChan) { i2s_channel_disable(rxChan); i2s_del_channel(rxChan); rxChan = nullptr; }
}

static bool i2sInit() {
  i2s_chan_config_t chanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chanCfg.dma_desc_num  = DMA_DESC;
  chanCfg.dma_frame_num = DMA_FRAMES;
  chanCfg.auto_clear    = true;     // veri yokken TX sifir gonderir (cizirti / tekrar yok)

  // TX ve RX'i ayni anda isteyince surucu full-duplex kurar: BCLK / WS ortak
  if (i2s_new_channel(&chanCfg, &txChan, &rxChan) != ESP_OK) { txChan = rxChan = nullptr; return false; }

  i2s_std_config_t cfg = {};
  cfg.clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_RATE);
  // INMP441 24 bit veriyi 32 bitlik slotta verir; MAX98357A da 32 bit slotu kabul eder.
  cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
  cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
  cfg.gpio_cfg.bclk = (gpio_num_t)PIN_I2S_BCLK;
  cfg.gpio_cfg.ws   = (gpio_num_t)PIN_I2S_WS;
  cfg.gpio_cfg.dout = (gpio_num_t)PIN_I2S_DOUT;
  cfg.gpio_cfg.din  = (gpio_num_t)PIN_I2S_DIN;
  cfg.gpio_cfg.invert_flags.mclk_inv = false;
  cfg.gpio_cfg.invert_flags.bclk_inv = false;
  cfg.gpio_cfg.invert_flags.ws_inv   = false;

  // TX: mono veri iki slota da yazilir -> MAX98357A'nin SD modu ne olursa olsun ses gelir
  cfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
  bool ok = i2s_channel_init_std_mode(txChan, &cfg) == ESP_OK;
  // RX: yalnizca mikrofonun konustugu slot
  cfg.slot_cfg.slot_mask = micSlot;
  ok = ok && i2s_channel_init_std_mode(rxChan, &cfg) == ESP_OK;
  ok = ok && i2s_channel_enable(txChan) == ESP_OK;
  ok = ok && i2s_channel_enable(rxChan) == ESP_OK;
  if (!ok) i2sDeinit();
  return ok;
}

// ------------------- Mikrofon kanali (L/R) otomatik algilama -------------------
const char* micSlotName() { return micSlot == I2S_STD_SLOT_LEFT ? "SOL" : "SAĞ"; }

int micReadRaw(int32_t* raw, size_t count, uint32_t timeoutMs) {
  if (!rxChan || !raw) return 0;
  size_t br = 0;
  if (i2s_channel_read(rxChan, raw, count * sizeof(int32_t), &br, timeoutMs) != ESP_OK) return 0;
  return (int)(br / sizeof(int32_t));
}

// 0.2 sn ham veride 0 / 0xFFFFFFFF (olu) orneklerin yuzdesi
static int micDeadPct() {
  int32_t* raw = work->rx;
  for (int i = 0; i < 10; i++) micReadRaw(raw, 240, 20);
  uint32_t total = 0, dead = 0;
  const uint32_t tEnd = millis() + 200;
  while ((int32_t)(millis() - tEnd) < 0) {
    const int n = micReadRaw(raw, 240, 100);
    for (int i = 0; i < n; i++) { total++; if (raw[i] == 0 || raw[i] == -1) dead++; }
  }
  return total ? (int)(dead * 100 / total) : 100;
}

static bool setMicSlot(i2s_std_slot_mask_t m) {
  i2s_std_slot_config_t s = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
  s.slot_mask = m;
  i2s_channel_disable(rxChan);
  const esp_err_t e = i2s_channel_reconfig_std_slot(rxChan, &s);
  i2s_channel_enable(rxChan);
  if (e != ESP_OK) { VLOGF("[MIK] Kanal degistirilemedi: %s\n", esp_err_to_name(e)); return false; }
  micSlot = m;
  return true;
}

static void micAutoSlot() {
  const i2s_std_slot_mask_t first = micSlot;
  // INMP441 acilista bir sure sifir verebiliyor: diger kanala gecmeden once ~1 sn bekle
  for (int i = 0; i < 4; i++) {
    if (micDeadPct() < 90) { VLOGF("[MIK] Mikrofon %s kanalda veri veriyor\n", micSlotName()); return; }
    delay(100);
  }
  const i2s_std_slot_mask_t other = first == I2S_STD_SLOT_LEFT ? I2S_STD_SLOT_RIGHT : I2S_STD_SLOT_LEFT;
  if (setMicSlot(other) && micDeadPct() < 90) {
    VLOGF("[MIK] Mikrofon %s kanalda bulundu, bu kanal kullanilacak.\n", micSlotName());
    return;
  }
  setMicSlot(first);
  VLOGF("[MIK] SORUN: Mikrofon iki kanalda da veri vermiyor. INMP441: SD->GPIO%d, SCK->GPIO%d, WS->GPIO%d, "
        "VDD->3.3V, GND->GND, L/R->GND.\n", PIN_I2S_DIN, PIN_I2S_BCLK, PIN_I2S_WS);
}

bool audioOn() { return txChan != nullptr; }

bool audioBegin() {
  if (audioOn()) return true;
  mulawInit();
  if (!work) work = (AudioWork*)malloc(sizeof(AudioWork));
  if (!work) { VLOGLN("[I2S] Bellek yok"); return false; }
  if (!i2sInit()) { VLOGLN("[I2S] Baslatilamadi! Pinleri kontrol et."); return false; }
  VLOGF("[I2S] Full-duplex hazir: %lu Hz, 32 bit slot | BCLK=%d WS=%d DOUT=%d DIN=%d\n",
        (unsigned long)AUDIO_RATE, PIN_I2S_BCLK, PIN_I2S_WS, PIN_I2S_DOUT, PIN_I2S_DIN);
  micAutoSlot();
  micResetFilter();
  return true;
}

void audioEnd() {
  playStop();
  i2sDeinit();
  free(work);
  work = nullptr;
}

// ======================= SES TAMPONU =======================
uint8_t* recBuf = nullptr;
size_t   recCap = 0;

bool audioBufAlloc(size_t reserve) {
  if (recBuf) return true;
  for (int half = 8; half >= 2; half--) {             // 4 sn .. 1 sn, yarim saniye adimlarla
    const size_t n = (size_t)REC_RATE * half / 2;
    if (ESP.getFreeHeap() < n + reserve) continue;
    if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < n) continue;
    recBuf = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_8BIT);
    if (!recBuf) continue;
    recCap = n;
    VLOGF("[MEM] Kayit tamponu: %.1f sn (%u KB, mu-law) | kalan heap %u KB\n", half / 2.0f, (unsigned)(n / 1024),
          (unsigned)(ESP.getFreeHeap() / 1024));
    return true;
  }
  VLOGF("[MEM] Kayit tamponu ayrilamadi! Bos heap %u KB, en buyuk blok %u KB\n", (unsigned)(ESP.getFreeHeap() / 1024),
        (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024));
  return false;
}

void audioBufFree() {
  playStop();
  free(recBuf);
  recBuf = nullptr;
  recCap = 0;
}

// ======================= HOPARLOR =======================
// Agiz: hoparlore giden sesin 10 ms'lik tepe degerleri. DMA kuyrugu (80 ms) kadar geriden okunur,
// boylece agiz o an duyulan sesle birlikte oynar.
constexpr int LVL_HIST = 32;
static volatile uint8_t  lvlHist[LVL_HIST];
static volatile uint32_t lvlBlocks = 0, lvlLastMs = 0;
static int32_t  lvlPeak = 0;
static int      lvlN = 0;
static volatile uint32_t playWritten = 0;   // calma basindan beri DMA'ya giden ornek

static void levelFeed(const int32_t* frames, size_t n) {
  for (size_t i = 0; i < n; i++) {
    const int32_t a = abs(frames[i] >> 16);
    if (a > lvlPeak) lvlPeak = a;
    if (++lvlN < DMA_FRAMES) continue;
    lvlHist[lvlBlocks % LVL_HIST] = (uint8_t)min<int32_t>(255, lvlPeak * 255 / 9000);
    lvlBlocks = lvlBlocks + 1;
    lvlPeak = 0;
    lvlN = 0;
  }
  playWritten = playWritten + n;
  lvlLastMs = millis();
}

float audioMouth() {
  const uint32_t b = lvlBlocks;
  if (b <= (uint32_t)DMA_DESC || millis() - lvlLastMs > 120) return 0.0f;
  return lvlHist[(b - DMA_DESC) % LVL_HIST] / 255.0f;
}

uint32_t playPositionMs() {
  const uint32_t w = playWritten, q = DMA_DESC * DMA_FRAMES;
  return w > q ? (w - q) * 1000 / AUDIO_RATE : 0;
}

void audioWrite(const int32_t* frames, size_t count) {
  if (!txChan || !frames) return;
  size_t written = 0;
  i2s_channel_write(txChan, frames, count * sizeof(int32_t), &written, portMAX_DELAY);
  levelFeed(frames, written / sizeof(int32_t));
}

void audioBeep(int freq, int ms) {
  if (!work) return;
  int32_t* buf = work->tx;
  const int total = (AUDIO_RATE * ms) / 1000;
  const int half  = AUDIO_RATE / (2 * freq);
  const int32_t amp = (int32_t)(2500 * VOICE_VOLUME_PCT / 100) << 16;
  int k = 0;
  for (int i = 0; i < total; i++) {
    buf[k++] = ((i / half) & 1) ? amp : -amp;
    if (k == 240) { audioWrite(buf, k); k = 0; }
  }
  if (k) audioWrite(buf, k);
}

// ------------------ TTS calma tamponu (jitter buffer) ------------------
constexpr uint32_t TTS_PREBUF_MS = 1200;   // calmaya baslamadan once biriktirilen ses
constexpr uint32_t TTS_REBUF_MS  = 1500;   // tampon bosalirsa yeniden biriktirilen ses

static bool     ringActive = false, ringPlaying = false, ringDone = false;
static size_t   ringHead = 0, ringTail = 0, ringCount = 0, ringStartAt = 0;
static uint32_t ringUnderruns = 0;
static int      directN = 0;                       // dogrudan calmada work->tx'te bekleyen ornek

static size_t msToSamples(uint32_t ms) { return (size_t)AUDIO_RATE * ms / 1000; }

uint32_t playUnderruns() { return ringUnderruns; }

bool playBegin(bool useRing) {
  ringActive = useRing && recBuf && recCap > msToSamples(500);
  ringPlaying = ringDone = false;
  ringHead = ringTail = ringCount = 0;
  ringUnderruns = 0;
  ringStartAt = min(msToSamples(TTS_PREBUF_MS), recCap * 3 / 4);
  directN = 0;
  playWritten = 0;
  lvlBlocks = 0; lvlN = 0; lvlPeak = 0;
  return ringActive;
}

// Tampondan DMA'ya sigdigi kadar ses aktarir, beklemez
void playPump() {
  if (!ringActive || !ringPlaying || !txChan || !work) return;
  int32_t* blk = work->tx;
  while (ringCount) {
    const size_t n = ringCount < 240 ? ringCount : 240;
    for (size_t i = 0; i < n; i++) blk[i] = (int32_t)mulawTab[recBuf[(ringTail + i) % recCap]] << 16;
    size_t bw = 0;
    i2s_channel_write(txChan, blk, n * sizeof(int32_t), &bw, 0);
    const size_t done = bw / sizeof(int32_t);
    if (done) levelFeed(blk, done);
    ringTail = (ringTail + done) % recCap;
    ringCount -= done;
    if (done < n) return;                          // DMA dolu
  }
  if (ringDone) return;                            // akis bitti, sadece kalan caliniyordu
  // Tampon bosaldi: ag yetisemiyor. Kesik kesik calmak yerine bir kez durup yeniden biriktir.
  ringPlaying = false;
  ringStartAt = min(msToSamples(TTS_REBUF_MS), recCap * 3 / 4);
  ringUnderruns++;
}

static void ringPush(int32_t s) {
  while (ringCount >= recCap) {                    // tampon dolu: calmaya basla, yer acilana kadar aktar
    ringPlaying = true;
    playPump();
    if (ringCount >= recCap) delay(2);
  }
  recBuf[ringHead] = mulawEnc(clip16(s));
  ringHead = (ringHead + 1) % recCap;
  ringCount++;
  if (!ringPlaying && ringCount >= ringStartAt) ringPlaying = true;
}

void playSample(int32_t s) {
  if (ringActive) { ringPush(s); return; }
  if (!work) return;
  work->tx[directN++] = (int32_t)clip16(s) << 16;
  if (directN == 256) { audioWrite(work->tx, directN); directN = 0; }
}

void playFinish(volatile bool* abort) {
  if (ringActive) {
    ringDone = ringPlaying = true;
    while (ringCount && !(abort && *abort)) { playPump(); if (ringCount) delay(5); }
    ringActive = false;
    ringCount = 0;
  }
  if (directN && work) audioWrite(work->tx, directN);
  directN = 0;
  delay(150);                                      // DMA'daki son orneklerin calinmasini bekle
}

void playStop() {
  ringActive = ringPlaying = false;
  ringCount = 0;
  directN = 0;
}

// ======================= MIKROFON =======================
// Mikrofonu 16 kHz'e indirip okur: DC engelleme + hafif alcak geciren + 24 -> 16 kHz
struct MicProc { int32_t hpX = 0, hpY = 0, f1 = 0, f2 = 0, held = 0; int phase = 0; };
static MicProc micProc;

void micResetFilter() { micProc = MicProc(); }

int micRead16(int16_t* out) {
  if (!work) return 0;
  int32_t* raw = work->rx;
  const int got = micReadRaw(raw, 240, 50);
  int n = 0;
  MicProc& m = micProc;
  for (int i = 0; i < got; i++) {
    const int32_t x = raw[i] >> MIC_SHIFT;
    const int32_t y = x - m.hpX + ((m.hpY * 255) >> 8);
    m.hpX = x; m.hpY = y;
    const int32_t f = (y + 2 * m.f1 + m.f2) >> 2;
    m.f2 = m.f1; m.f1 = y;
    if (m.phase == 0)      out[n++] = clip16(f);
    else if (m.phase == 1) m.held = f;
    else                   out[n++] = clip16((m.held + f) >> 1);
    if (++m.phase == 3) m.phase = 0;
  }
  return n;
}

void micFlush() {
  if (!work) return;
  for (int i = 0; i < 10; i++) micReadRaw(work->rx, 240, 20);
}


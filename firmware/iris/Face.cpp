#include "Face.h"
#include "IrisConfig.h"
#include "Voice.h"
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>

static Adafruit_ST7789* tft = nullptr;
static GFXcanvas16* eyeCv = nullptr;      // tek göz: 80 x 104
static GFXcanvas16* mouthCv = nullptr;    // ağız: 96 x 26

constexpr int16_t CW = 80, CH = 104;      // göz tamponu
constexpr int16_t EYE_W = 54, EYE_H = 80, EYE_R = 24, EYE_GAP = 44;
constexpr int16_t EYE_Y = 56;             // gözlerin üst kenarı (tampon konumu)
constexpr int16_t MW = 96, MH = 26, MY = 178;
constexpr uint16_t WHITE = 0xFFFF, BLACK = 0x0000, GREY = 0x7BEF;

static uint32_t lastFrame = 0, nextBlink = 2500, blinkAt = 0;
static float gx = 0, gy = 0, tgx = 0, tgy = 0;
static uint32_t nextGaze = 0;

bool faceBegin() {
  if (!PINS_TFT.present) return false;
  SPI.begin(PINS_TFT.sclk, -1, PINS_TFT.mosi, PINS_TFT.cs);
  tft = new Adafruit_ST7789(&SPI, PINS_TFT.cs, PINS_TFT.dc, PINS_TFT.rst);
  tft->init(SCREEN_W, SCREEN_H, SPI_MODE3);
  tft->setRotation(0);
  tft->fillScreen(BLACK);
  if (PINS_TFT.bl >= 0) { pinMode(PINS_TFT.bl, OUTPUT); digitalWrite(PINS_TFT.bl, HIGH); }
  eyeCv = new GFXcanvas16(CW, CH);
  mouthCv = new GFXcanvas16(MW, MH);
  return true;
}

// Bir göz: merkezi (cx, cy) tampon içinde. open 0..1 (göz kırpma), w/h ölçeği
static void drawEye(float open, float sw, float sh, int dx, int dy) {
  eyeCv->fillScreen(BLACK);
  int w = (int)(EYE_W * sw), h = (int)(EYE_H * sh * open);
  if (h < 6) h = 6;
  const int r = min((int)EYE_R, h / 2);
  eyeCv->fillRoundRect(CW / 2 - w / 2 + dx, CH / 2 - h / 2 + dy, w, h, r, WHITE);
}

void faceTick() {
  if (!tft) return;
  const uint32_t now = millis();
  if (now - lastFrame < 40) return;
  lastFrame = now;

  const VoicePhase ph = voicePhase();
  // göz kırpma
  if (now > nextBlink) { blinkAt = now; nextBlink = now + random(2200, 5200); }
  float open = 1.0f;
  const uint32_t bt = now - blinkAt;
  if (bt < 180) open = fabsf(1.0f - bt / 90.0f) < 1 ? fabsf(1.0f - bt / 90.0f) : 1.0f;
  // bakış
  if (now > nextGaze) { tgx = random(-8, 9); tgy = random(-4, 5); nextGaze = now + random(1200, 3500); }
  gx += (tgx - gx) * 0.2f;
  gy += (tgy - gy) * 0.2f;

  float sw = 1.0f, sh = 1.0f;
  int dx = (int)gx, dy = (int)gy;
  float mouth = 0;
  switch (ph) {
    case VoicePhase::Listening: {
      const float lv = voiceMicLevel();
      sh = 1.05f + lv * 0.12f; sw = 1.0f + lv * 0.06f; dx = 0; dy = 0;
      break;
    }
    case VoicePhase::Thinking:  sh = 0.7f; sw = 0.95f; dx = 8; dy = -10; break;
    case VoicePhase::Speaking:  mouth = voiceMouth(); break;
    case VoicePhase::Error:     sh = 0.45f; open = 1.0f; break;
    case VoicePhase::Connecting:
    case VoicePhase::Starting:  dx = (int)(sinf(now * 0.004f) * 10); dy = 0; break;
    default: break;
  }

  const int16_t totalW = 2 * EYE_W + EYE_GAP;
  const int16_t x0 = (SCREEN_W - totalW) / 2 - (CW - EYE_W) / 2;
  for (int e = 0; e < 2; e++) {
    drawEye(open, sw, sh, dx, dy);
    tft->drawRGBBitmap(x0 + e * (EYE_W + EYE_GAP), EYE_Y, eyeCv->getBuffer(), CW, CH);
  }
  // ağız: yalnızca konuşurken bir çubuk, diğer zamanlarda siyah
  mouthCv->fillScreen(BLACK);
  if (ph == VoicePhase::Speaking) {
    const int mh = 4 + (int)(mouth * 20.0f);
    mouthCv->fillRoundRect(MW / 2 - 30, MH / 2 - mh / 2, 60, mh, mh / 2, WHITE);
  } else if (ph == VoicePhase::Listening) {
    const int bars = 1 + (int)(voiceMicLevel() * 9.0f);
    for (int i = 0; i < 10; i++) mouthCv->fillRoundRect(8 + i * 9, MH / 2 - 2, 5, 4, 2, i < bars ? WHITE : GREY);
  }
  tft->drawRGBBitmap((SCREEN_W - MW) / 2, MY, mouthCv->getBuffer(), MW, MH);
}

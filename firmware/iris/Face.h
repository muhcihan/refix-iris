#pragma once
#include <Arduino.h>

// Sade yüz: siyah zemin, beyaz yuvarlak gözler (Refix logosundaki gibi). Ekran isteğe bağlıdır:
// JSON'da tft-st7789 modülü yoksa hiçbir şey çizilmez. Çizim doğrudan ekrana, küçük bir tamponla yapılır
// (tam ekran tamponu yok: Wi-Fi + HTTPS belleği için yer bırakılır).
bool faceBegin();      // ekranı aç (modül yoksa false)
void faceTick();       // ana döngü: ~25 kare/sn

# Refix Iris

Türkçe sesli yapay zekâ firmware'i (ESP32-C3). Mikrofona konuşursun, Iris dinler, düşünür ve hoparlörden cevap verir.
Ekran varsa siyah zeminde beyaz gözlerle yanıt verir. Açık kaynak (MIT).

> Durum: **v0.1.0, taslak.** Derleniyor; donanımda henüz denenmedi. Mikrofon olmadan denenebilen testleri var (aşağıda).

## Nasıl çalışır

```
Refix Maker sitesi ──(Web Serial)──► Ön yükleyici (loader) ──(Wi-Fi, imzalı)──► Iris firmware
 modül + pin seçimi                  Wi-Fi + JSON + OpenRouter anahtarı          bu depo
```

1. Sitede modülleri ve pinleri seçersin, Wi-Fi bilgini ve kendi **OpenRouter anahtarını** girersin.
2. Site, ön yükleyiciyi USB ile (Web Serial) karta yükler ve pin JSON'unu, Wi-Fi'yi ve anahtarı **seri porttan** cihaza verir. Hiçbiri sunucuya gitmez.
3. Ön yükleyici Wi-Fi'ye bağlanır, **imzalı** Iris firmware'ini indirir, imzayı doğrular ve kurar. İmza tutmazsa kurmaz.
4. Iris açılır, JSON'daki pinleri okur ve çalışır.

## Klasörler

| Klasör | İçerik |
|---|---|
| `loader/maker_loader/` | Ön yükleyici (Refix Maker loader'ın bu depoya uyarlanmış hali; ek olarak `apikey` alanı) |
| `firmware/iris/` | Iris firmware: ses (I2S), ağ ve sohbet (OpenRouter), sade yüz, test komutları |
| `docs/` | Ayrıntılı belgeler |

## Donanım (varsayılan pinler)

JSON yoksa bu pinler kullanılır. Normalde pinler siteden gelir.

| Modül | Sinyal | GPIO |
|---|---|---|
| INMP441 mikrofon | SCK (BCLK) / WS / SD | 7 / 10 / 21 |
| MAX98357A amfi | BCLK / LRC / DIN | 7 / 10 / 20 (BCLK ve LRC mikrofonla ortak) |
| BOOT tuşu | basılı tut, konuş, bırak | 9 |
| LED | dinlerken yanar | 8 |
| ST7789 ekran (isteğe bağlı) | JSON'daki `tft-st7789` pinleri | |

ESP32-C3 yalnızca **2.4 GHz** Wi-Fi'ye bağlanır.

## Mikrofonsuz test

Seri Monitör: 115200 baud, satır sonu Newline.

| Komut | Ne yapar |
|---|---|
| `iris pin` | JSON'dan gelen pinleri listeler, çakışma ve rezerve pin (flash, USB) denetimi yapar |
| `iris saat` | I2S saatini (BCLK/WS) 2 sn ölçer ve beklenen 24 kHz ile karşılaştırır |
| `iris ton` | Hoparlörden üç notalı test sesi |
| `iris sor <metin>` | Yazarak sor, cevabı sesli ver (mikrofon gerekmez) |
| `iris test [tam]` | Wi-Fi, DNS, HTTPS, anahtar, mikrofon, hoparlör (tam: + LLM, TTS, STT) |
| `iris yardim` | Tüm komutlar |

## Gizlilik ve maliyet

- OpenRouter anahtarı **senin**; cihazın flash'ında durur, bu depoda ve sitede yoktur. OpenRouter'da anahtara aylık düşük bir **harcama limiti** koy.
- Dinlerken konuştuğun ses cümle cümle OpenRouter'a (STT) gider; cevap için sorun ve son 3 tur (LLM), konuşma için cevap metni (TTS). Beklerken hiçbir şey gitmez.
- Wi-Fi parolası ve anahtar flash'ta **şifrelenmeden** durur. Cihaza fiziksel erişimi olan okuyabilir.

## Derleme

Arduino core `esp32:esp32` **3.3.12**, kütüphaneler: `ArduinoJson` 7.x, `Adafruit GFX Library`, `Adafruit ST7735 and ST7789 Library`.

```
arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc,PartitionScheme=default firmware/iris
```

Firmware, loader'ın bölüm tablosundaki `app1` bölümüne (yaklaşık 1,25 MB) sığmalıdır. v0.1.0: 1,235 MB (%94).
Ön yükleyici için bkz. `loader/maker_loader/` ve `docs/LOADER.md`.

## Kaynak ve teşekkür

Ses ve ağ katmanı Refix sesli asistan deneyinden (1.3.0-test) ayrılıp bu projeye uyarlandı. Refix ana firmware'ine bağımlılığı yoktur.

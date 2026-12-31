# Refix Iris

Türkçe sesli yapay zekâ firmware'i (ESP32 ailesi: C3, S3, klasik ESP32). Mikrofona konuşursun, Iris dinler, düşünür ve hoparlörden cevap verir.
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

## Desteklenen kartlar

Mantık (ses, ağ, sohbet, test komutları) her çipte aynıdır. Kart farkları tek dosyadadır: `firmware/iris/BoardProfile.h`
(varsayılan pinler ve kullanılamayan pinler). Yeni kart eklemek için oraya bir blok eklemek yeter.

| Çip | Örnek kartlar | Varsayılan BCLK / WS / amfi DIN / mikrofon SD | BOOT / LED |
|---|---|---|---|
| ESP32-C3 | SuperMini | 7 / 10 / 20 / 21 | 9 / 8 (aktif LOW) |
| ESP32-S3 | DevKitC, XIAO ESP32S3 | 4 / 5 / 7 / 6 | 0 / yok |
| ESP32 | DevKit (WROOM-32) | 26 / 25 / 27 / 32 | 0 / 2 |

Pinler normalde siteden gelen JSON'dan okunur, yukarıdakiler yalnızca JSON yokken kullanılır.
BCLK ve WS pinleri mikrofon (INMP441) ile amfi (MAX98357A) arasında ortaktır. ESP32-C3 ve ESP32-S3'te USB seri için `CDCOnBoot=cdc` kullanılır.
ESP32 klasik kartta 34-39 numaralı pinler yalnız girişdir (mikrofon SD için uygun, amfi DIN için değil).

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

## Derleme ve kartı doğrudan yükleme

Arduino core `esp32:esp32` **3.3.12**, kütüphaneler: `ArduinoJson` 7.x, `Adafruit GFX Library`, `Adafruit ST7735 and ST7789 Library`.

```
bash tools/build-all.sh            # C3, S3, ESP32: çıktı build/<çip>/
```

Tek çip: `arduino-cli compile --fqbn esp32:esp32:esp32c3:CDCOnBoot=cdc,PartitionScheme=default firmware/iris`

USB ile doğrudan yükleme (ön yükleyiciye gerek yok; kartı BOOT'a basılı tutarak bilgisayara tak):

```
esptool --chip esp32c3 --port COM5 write-flash 0x0 build/esp32c3/iris.ino.merged.bin
```

Sonra Seri Monitör (115200, Newline): `iris wifi Ağ,Şifre`, `iris anahtar sk-or-...`, `iris pin`, `iris saat`, `iris ton`, `iris sor Merhaba`.

Firmware, ön yükleyicinin bölüm tablosundaki `app1` bölümüne (yaklaşık 1,25 MB) sığmalıdır. ESP32-C3 v0.1.0: 1,235 MB (%94).
Ön yükleyici için bkz. `loader/maker_loader/` ve `docs/LOADER.md`. İmzalama: `tools/maker-sign.mjs`.

## Kaynak ve teşekkür

Ses ve ağ katmanı Refix sesli asistan deneyinden (1.3.0-test) ayrılıp bu projeye uyarlandı. Refix ana firmware'ine bağımlılığı yoktur.

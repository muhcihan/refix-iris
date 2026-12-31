# Ön yükleyici (loader) notları

Kod: `loader/maker_loader/`. Refix Maker loader'dır (şartname: refix-site `docs/maker-loader-spec.md` v1);
bu depoda aşağıdaki fark vardır.

## Iris için ek: OpenRouter anahtarı

`provision` komutuna isteğe bağlı `apikey` alanı eklendi:

```json
{"t":"provision","ssid":"…","pass":"…","apikey":"sk-or-…","config":{…},"nonce":"<16 hex>"}
```

- Biçim: `sk-or-` + `[A-Za-z0-9_-]`, 16–200 bayt. Geçersizse `cfg_invalid`.
- NVS `rfx-maker` ad alanında `aikey` anahtarına yazılır; Iris oradan okur.
- Wi-Fi parolası gibi **hiçbir çıktıya yazılmaz**, sunucuya gönderilmez, `config` JSON'una girmez (`key` anahtarı config'te hâlâ yasak).
- `forget` komutu anahtarı da siler.
- Site tarafı (Web Serial istemcisi) bu alanı henüz göndermiyor: ayrı bir değişiklik gerekir.

## Bölüm tablosu

Loader `app0`, Iris `app1` bölümüne OTA ile yazılır. Varsayılan tablo (`PartitionScheme=default`) yeterlidir:
Iris v0.1.0 1,235 MB, `app1` 1,25 MB.

## Yayın

İmza anahtarı (ECDSA P-256) **yalnızca geliştiricinin bilgisayarında** durur, depoya girmez (`.gitignore`: `*.pem`, `signing/`).
`maker_pubkey.h` yer tutucu sıfırdır; gerçek açık anahtar üretilince doldurulur. Anahtar üretimi ve yayın ayrıca onaylanır.

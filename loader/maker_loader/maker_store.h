// maker_store.h — kalıcı depolama (Wi-Fi, DeviceConfig, durum, son build).
//
// ESP32: Preferences (NVS), ad alanı "rfx-maker":
//   "ssid" (str), "pass" (str), "config" (str, JSON), "state" (u8), "build" (u32)
// ESP8266: LittleFS:
//   /maker/ssid, /maker/pass, /maker/config.json, /maker/state (1 bayt), /maker/build (4 bayt LE)
// Parola ve config AYRI anahtarlarda. Parola şifrelenmeden saklanır (şartname §5: bilinçli karar).
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace mk {

enum class DevState : uint8_t { Idle = 0, Configured = 1, Installed = 2 };

bool storeBegin();
bool storeSaveWifi(const char* ssid, const char* pass);
// ssid ≥33, pass ≥64 bayt tampon. Kayıt yoksa false.
bool storeLoadWifi(char* ssid, size_t ssidCap, char* pass, size_t passCap);
bool storeSaveConfig(const char* json, size_t len);
// Dönen: uzunluk (0 = yok). buf'a sıfır sonlu yazılır.
size_t storeLoadConfig(char* buf, size_t cap);
// Iris: OpenRouter anahtarı (isteğe bağlı). NVS "rfx-maker" / "aikey". Hiçbir çıktıya yazılmaz.
// ESP8266'da desteklenmez (false döner).
bool storeSaveAiKey(const char* key);
bool storeHasAiKey();
bool storeSetState(DevState s);
DevState storeGetState();
bool storeSetBuild(uint32_t build);
uint32_t storeGetBuild();
// Wi-Fi + config + durumu siler. "build" KALIR (sürüm geri alma koruması).
bool storeForget();

}  // namespace mk

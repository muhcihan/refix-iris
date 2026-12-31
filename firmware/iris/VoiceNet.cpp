#include "VoiceNet.h"

#include <WiFi.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include "esp_wifi.h"
#include "esp_heap_caps.h"
#include "lwip/tcpip.h"
#include "lwip/tcp.h"
#include "lwip/priv/tcp_priv.h"
#include "HalAudio.h"

// Modeller (openrouter.ai/models sayfasindan degistirilebilir)
static const char* API_HOST  = "openrouter.ai";
static const char* STT_MODEL = "openai/whisper-large-v3";
static const char* LLM_MODEL = "google/gemini-3.1-flash-lite:online";   // :online = cevaptan once web aramasi
static const char* TTS_MODEL = "microsoft/mai-voice-2.1-flash";
static const char* TTS_VOICE = "tr-TR-Aydin:MAI-Voice-2.1-Flash";

constexpr int HISTORY_TURNS = 3;   // LLM'e gonderilen onceki soru-cevap sayisi

volatile bool netCancel = false;
void (*netIdleHook)() = nullptr;

// ======================= KIMLIK BILGILERI =======================
static NetCreds creds;   // Asistan gorevinin kullandigi kopya (gorev basinda okunur)

NetCreds netReadCreds() {
  NetCreds c;
  Preferences p;
  p.begin(NVS_NS, true);
  // Öncelik: seri komutla kaydedilen (vssid/vpass/vkey) > ön yükleyicinin kaydı (ssid/pass/aikey)
  c.ssid = p.isKey("vssid") ? p.getString("vssid") : (p.isKey("ssid") ? p.getString("ssid") : String());
  c.pass = p.isKey("vpass") ? p.getString("vpass") : (p.isKey("pass") ? p.getString("pass") : String());
  c.key  = p.isKey("vkey")  ? p.getString("vkey")  : (p.isKey("aikey") ? p.getString("aikey") : String());
  p.end();
  return c;
}

void netSaveWifi(const String& ssid, const String& pass) {
  Preferences p;
  p.begin(NVS_NS, false);
  p.putString("vssid", ssid);
  p.putString("vpass", pass);
  p.end();
}

void netSaveKey(const String& key) {
  Preferences p;
  p.begin(NVS_NS, false);
  p.putString("vkey", key);
  p.end();
}

void netClearCreds() {
  Preferences p;
  p.begin(NVS_NS, false);
  p.remove("vssid");
  p.remove("vpass");
  p.remove("vkey");
  p.end();
}

String netMask(const String& s) {
  if (!s.length()) return "(yok)";
  if (s.length() <= 8) return String(s.length()) + " karakter";
  return s.substring(0, 6) + "..." + s.substring(s.length() - 4);
}

void netPrintInfo() {
  VLOGF("[SES] STT %s | LLM %s | TTS %s / %s\n", STT_MODEL, LLM_MODEL, TTS_MODEL, TTS_VOICE);
}

// ======================= WI-FI =======================
// Baglantiyi tamamen bu kod yonetir (core'un otomatik yeniden baglanmasi kapali). Boylece bir baglanti
// denemesi surerken ikinci WiFi.begin() cagrilmaz ("sta is connecting, cannot set config").
// Yuksek gucle basla (dusuk gucte telefon hotspot'u ve modem ESP'yi duyamadi, sebep 2/4);
// reddedilirse dusur (bazi C3 SuperMini kartlarin anteni yuksek gucte sorun cikarir).
static const wifi_power_t WIFI_POWER_STEPS[] = { WIFI_POWER_17dBm, WIFI_POWER_13dBm, WIFI_POWER_8_5dBm };
static const float        WIFI_POWER_DBM[]   = { 17.0f, 13.0f, 8.5f };
constexpr int WIFI_ATTEMPTS = 3;

static volatile bool     wifiSelfDisc = false;     // kendi disconnect'imizin olayini sessiz gec
static volatile uint8_t  wifiLastReason = 0;       // son kopma sebebi (wifi_err_reason_t)
static volatile uint32_t wifiLastDiscMs = 0;
static int               wifiPowerStep = 0;        // en son ise yarayan verici gucu kademesi

struct ApInfo { uint8_t bssid[6]; int32_t channel; int32_t rssi; wifi_auth_mode_t auth; };

bool netConnected() { return WiFi.status() == WL_CONNECTED; }
uint8_t netLastReason() { return wifiLastReason; }

const char* netWifiStatusText() {
  switch (WiFi.status()) {
    case WL_CONNECTED:       return "bağlı";
    case WL_NO_SSID_AVAIL:   return "ağ bulunamadı (ad yanlış ya da 5 GHz ağ)";
    case WL_CONNECT_FAILED:  return "bağlantı reddedildi (şifre yanlış olabilir)";
    case WL_CONNECTION_LOST: return "bağlantı koptu";
    case WL_DISCONNECTED:    return "bağlı değil";
    case WL_IDLE_STATUS:     return "beklemede";
    case WL_STOPPED:         return "Wi-Fi kapalı";
    default:                 return "bilinmeyen durum";
  }
}

// ESP-IDF kopma sebep kodlarinin Turkce aciklamasi
const char* netReasonText(uint8_t r) {
  switch (r) {
    case 1:   return "belirsiz hata";
    case 2:   return "kimlik doğrulama zaman aşımı (modem cevap vermedi, sinyal zayıf olabilir)";
    case 3:   return "modem oturumu kapattı";
    case 4:   return "ilişkilendirme zaman aşımı";
    case 5:   return "modeme çok fazla cihaz bağlı";
    case 6:
    case 7:
    case 9:   return "modem cihazı tanımıyor (eski oturum)";
    case 8:   return "cihaz bağlantıyı kendisi kapattı";
    case 14:  return "MIC hatası (anahtar uyuşmazlığı, şifre yanlış olabilir)";
    case 15:  return "4 yönlü el sıkışma zaman aşımı: ŞİFRE YANLIŞ olabilir";
    case 16:  return "grup anahtarı güncellenemedi";
    case 23:  return "802.1X kimlik doğrulaması başarısız";
    case 34:  return "modem paket kaybı yüzünden bağlantıyı kesti (sinyal zayıf)";
    case 36:  return "bağlantı kapatıldı (yeniden deneniyor)";
    case 200: return "modemin yayını kayboldu (sinyal koptu)";
    case 201: return "ağ bulunamadı (SSID yanlış ya da 5 GHz)";
    case 202: return "kimlik doğrulama başarısız: ŞİFRE YANLIŞ olabilir";
    case 203: return "modem ilişkilendirmeyi reddetti";
    case 204: return "el sıkışma zaman aşımı (şifre yanlış ya da sinyal zayıf)";
    case 205: return "bağlantı kurulamadı";
    case 206: return "modem yeniden başladı";
    case 207: return "başka erişim noktasına geçiliyor";
    case 208: return "modem 'sonra tekrar dene' dedi (modemde eski oturum kaldı)";
    case 209: return "PMF SA sorgusu zaman aşımı (modemde eski oturum)";
    case 210: return "uyumlu güvenlik modunda ağ yok (modemi WPA2 ya da WPA2/WPA3 yap)";
    case 211: return "ağın güvenlik modu izin verilenin altında";
    case 212: return "sinyal eşiğin altında";
    default:  return "bilinmeyen sebep";
  }
}

static const char* authText(wifi_auth_mode_t a) {
  switch (a) {
    case WIFI_AUTH_OPEN:          return "açık";
    case WIFI_AUTH_WEP:           return "WEP";
    case WIFI_AUTH_WPA_PSK:       return "WPA";
    case WIFI_AUTH_WPA2_PSK:      return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK:  return "WPA/WPA2";
    case WIFI_AUTH_WPA3_PSK:      return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
    default:                      return "diğer";
  }
}

static const char* rssiText(int r) { return r > -60 ? "iyi" : (r > -72 ? "orta" : "zayıf"); }

static String macText(const uint8_t* m) {
  char s[18];
  snprintf(s, sizeof(s), "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
  return String(s);
}

// Wi-Fi olaylari ayri bir gorevde gelir: baglanti ve kopma sebeplerini aninda yazar
static void onWiFiEvent(arduino_event_id_t ev, arduino_event_info_t info) {
  switch (ev) {
    case ARDUINO_EVENT_WIFI_STA_CONNECTED: {
      const wifi_event_sta_connected_t& c = info.wifi_sta_connected;
      VLOGF("[WiFi] Modeme bağlanıldı (BSSID %s, kanal %d, %s), IP bekleniyor...\n",
            macText(c.bssid).c_str(), (int)c.channel, authText(c.authmode));
      break;
    }
    case ARDUINO_EVENT_WIFI_STA_DISCONNECTED: {
      const wifi_event_sta_disconnected_t& d = info.wifi_sta_disconnected;
      wifiLastReason = d.reason;
      wifiLastDiscMs = millis();
      if (wifiSelfDisc) break;
      VLOGF("[WiFi] Bağlantı yok, sebep %u: %s (sinyal %d dBm)\n", (unsigned)d.reason, netReasonText(d.reason),
            (int)d.rssi);
      break;
    }
    case ARDUINO_EVENT_WIFI_STA_LOST_IP:
      VLOGLN("[WiFi] IP adresi kaybedildi");
      break;
    default:
      break;
  }
}

static void wifiSetup() {
  static bool eventsOn = false;
  if (!eventsOn) { WiFi.onEvent(onWiFiEvent); eventsOn = true; }
  if (WiFi.getMode() == WIFI_STA) return;
  WiFi.persistent(false);                          // ayarlari flash'a yazma
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(false);                    // yeniden baglanmayi netWifi() yonetir
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
}

// Suren baglanti denemesini durdurur. Ikinci cagri, core'un ilk hatadan sonra kendiliginden
// yaptigi tek seferlik tekrar denemeyi de yakalar.
static void wifiStop() {
  wifiSelfDisc = true;
  esp_wifi_disconnect();
  delay(300);
  esp_wifi_disconnect();
  delay(100);
  wifiSelfDisc = false;
}

void netWifiOff() {
  if (WiFi.getMode() == WIFI_OFF) return;
  wifiSelfDisc = true;
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);                             // esp_wifi_stop + deinit: surucunun bellegi geri gelir
  wifiSelfDisc = false;
  VLOGF("[WiFi] Kapatıldı | boş heap %u KB\n", (unsigned)(ESP.getFreeHeap() / 1024));
}

// Kapatilan HTTPS baglantilari lwIP'de 2 dk TIME_WAIT'te bekler; kucuk bloklari ekran tamponunun yerine
// dusup onun geri buyumesini engelliyordu. Wi-Fi kapandiktan sonra bu baglantilarin bir isi kalmaz:
// lwIP gorevinde silinir (TIME_WAIT RST gondermeden silinir; soketi kapanmis olanlar tcp_abort ile).
static volatile bool tcpPurged = false;
static volatile int  tcpPurgedN = 0;

static void tcpPurgeFn(void*) {
  int n = 0;
  for (struct tcp_pcb* p = tcp_tw_pcbs; p;) { struct tcp_pcb* next = p->next; tcp_abort(p); p = next; n++; }
  for (struct tcp_pcb* p = tcp_active_pcbs; p;) {
    struct tcp_pcb* next = p->next;
    if (p->state >= FIN_WAIT_1 && p->callback_arg == nullptr) { tcp_abort(p); n++; }
    p = next;
  }
  tcpPurgedN = n;
  tcpPurged = true;
}

void netPurgeTcp() {
  tcpPurged = false;
  if (tcpip_callback(tcpPurgeFn, nullptr) != ERR_OK) return;
  for (int i = 0; i < 50 && !tcpPurged; i++) delay(4);
  if (tcpPurgedN) VLOGF("[NET] Kapanmakta olan %d TCP bağlantısı temizlendi\n", (int)tcpPurgedN);
}

// Iptal edilene kadar bekler. true: iptal edildi
static bool waitOrCancel(uint32_t ms) {
  const uint32_t t0 = millis();
  while (millis() - t0 < ms) {
    if (netCancel) return true;
    delay(50);
  }
  return netCancel;
}

// Ayarlardaki aga ait erisim noktalarini sinyale gore sirali dondurur (mesh modemde birden fazla olabilir)
static int findMyAps(ApInfo* out, int maxN) {
  const int n = WiFi.scanNetworks();
  int cnt = 0;
  for (int i = 0; i < n; i++) {
    if (WiFi.SSID(i) != creds.ssid) continue;
    ApInfo ap;
    memcpy(ap.bssid, WiFi.BSSID(i), 6);
    ap.channel = WiFi.channel(i);
    ap.rssi    = WiFi.RSSI(i);
    ap.auth    = WiFi.encryptionType(i);
    int pos = cnt < maxN ? cnt : maxN - 1;         // sirali ekle
    if (cnt == maxN && ap.rssi <= out[pos].rssi) continue;
    while (pos > 0 && out[pos - 1].rssi < ap.rssi) { out[pos] = out[pos - 1]; pos--; }
    out[pos] = ap;
    if (cnt < maxN) cnt++;
  }
  WiFi.scanDelete();
  return cnt;
}

// Cevredeki aglari listeler; ayarlardaki agin gorunup gorunmedigini soyler
void netWifiScan() {
  if (!creds.ssid.length()) creds = netReadCreds();
  wifiSetup();
  VLOGLN("[WiFi] Çevredeki ağlar taranıyor...");
  const int n = WiFi.scanNetworks();
  if (n <= 0) { VLOGLN("[WiFi] Hiç ağ bulunamadı (anten/güç sorunu olabilir)"); return; }
  bool found = false;
  for (int i = 0; i < n && i < 15; i++) {
    const bool mine = (WiFi.SSID(i) == creds.ssid);
    if (mine) found = true;
    String a = WiFi.SSID(i), b = creds.ssid;
    a.trim(); b.trim(); a.toLowerCase(); b.toLowerCase();
    if (!mine && a == b)
      VLOGF("[WiFi] DİKKAT: \"%s\" ayarlardaki adla neredeyse aynı (harf/boşluk farkı). Ağ adını tam böyle yaz.\n",
            WiFi.SSID(i).c_str());
    VLOGF("[WiFi] %s %-32s kanal %2d  %4d dBm  %-9s%s\n", mine ? ">>" : "  ", WiFi.SSID(i).c_str(),
          (int)WiFi.channel(i), (int)WiFi.RSSI(i), authText(WiFi.encryptionType(i)), mine ? "  <- ayarlardaki ağ" : "");
  }
  if (!found) {
    VLOGF("[WiFi] \"%s\" listede YOK. ESP32-C3 yalnızca 2.4 GHz ağları görür; adı \"_5G\" ile biten ağa "
          "bağlanamaz.\n", creds.ssid.c_str());
  }
  WiFi.scanDelete();
}

static bool isPasswordReason(uint8_t r) { return r == 15 || r == 202; }

bool netWifi(uint32_t timeoutMs) {
  creds = netReadCreds();
  if (WiFi.status() == WL_CONNECTED) return true;
  if (!creds.ssid.length()) {
    VLOGLN("[WiFi] Ağ adı ayarlanmamış. Seri monitöre yaz: iris wifi AğAdı,Şifre");
    return false;
  }
  wifiSetup();
  const uint32_t t0 = millis();
  wifiStop();

  VLOGF("[WiFi] \"%s\" aranıyor...\n", creds.ssid.c_str());
  ApInfo aps[4];
  const int apN = findMyAps(aps, 4);
  if (apN == 0) {
    VLOGLN("[WiFi] Ağ taramada görünmüyor (gizli ağ olabilir), taramasız deneniyor. Telefon hotspot'uysa: "
           "iPhone'da 'Uyumluluğu En Üst Düzeye Çıkar' açık olsun; Android'de bant 2.4 GHz seçilsin.");
  }
  for (int i = 0; i < apN; i++)
    VLOGF("[WiFi] Erişim noktası %d: BSSID %s  kanal %d  %d dBm (%s)  %s\n", i + 1, macText(aps[i].bssid).c_str(),
          (int)aps[i].channel, (int)aps[i].rssi, rssiText(aps[i].rssi), authText(aps[i].auth));
  if (apN && (aps[0].auth == WIFI_AUTH_WEP || aps[0].auth == WIFI_AUTH_WPA_PSK))
    VLOGLN("[WiFi] UYARI: Modem eski güvenlik modunda (WEP/WPA). Modemi WPA2 ya da WPA2/WPA3 yap.");

  int passFails = 0;
  for (int attempt = 0; attempt < WIFI_ATTEMPTS && millis() - t0 < timeoutMs && !netCancel; attempt++) {
    // mesh: bir dugum reddederse digerini dene. Taramada bulunamadiysa (gizli ag) BSSID / kanal verme.
    const uint8_t* bssid = apN ? aps[attempt % apN].bssid : nullptr;
    const int32_t  chan  = apN ? aps[attempt % apN].channel : 0;
    const int step = min(wifiPowerStep + attempt, WIFI_ATTEMPTS - 1);
    VLOGF("[WiFi] Deneme %d/%d: BSSID %s, kanal %d, verici gücü %.1f dBm\n", attempt + 1, WIFI_ATTEMPTS,
          bssid ? macText(bssid).c_str() : "otomatik", (int)chan, WIFI_POWER_DBM[step]);

    // Surucu hala onceki denemeyle mesgulse ("sta is connecting") durdurup tekrar dene
    bool started = false;
    for (int k = 0; k < 3 && !started; k++) {
      if (k) { wifiStop(); delay(500); }
      wifiLastReason = 0;
      started = WiFi.begin(creds.ssid.c_str(), creds.pass.c_str(), chan, bssid) != WL_CONNECT_FAILED;
    }
    if (!started) {
      VLOGLN("[WiFi] WiFi.begin() başarısız (sürücü meşgul)");
      wifiStop();
      continue;
    }
    WiFi.setTxPower(WIFI_POWER_STEPS[step]);

    const uint32_t ta = millis();
    while (WiFi.status() != WL_CONNECTED && millis() - ta < 12000 && !netCancel) {
      const uint8_t lr = wifiLastReason;
      if (isPasswordReason(lr) && millis() - ta > 1000) break;
      // Ret geldikten sonra 3 sn icinde yeni baglanti olmadiysa beklemeyi birak
      if (lr && lr != 36 && millis() - wifiLastDiscMs > 3000) break;
      delay(100);
    }
    if (WiFi.status() == WL_CONNECTED) {
      const int r = WiFi.RSSI();
      VLOGF("[WiFi] Bağlandı  IP %s  sinyal %d dBm (%s)  kanal %d  (%lu ms) | boş heap %u KB\n",
            WiFi.localIP().toString().c_str(), r, rssiText(r), (int)WiFi.channel(), (unsigned long)(millis() - t0),
            (unsigned)(ESP.getFreeHeap() / 1024));
      wifiPowerStep = step;
      return true;
    }
    if (netCancel) break;

    const uint8_t reason = wifiLastReason;
    if (reason) VLOGF("[WiFi] Deneme %d başarısız: %s\n", attempt + 1, netReasonText(reason));
    else        VLOGF("[WiFi] Deneme %d başarısız: 12 sn içinde IP alınamadı\n", attempt + 1);
    wifiStop();
    if (isPasswordReason(reason) && ++passFails >= 2) {
      VLOGLN("[WiFi] Şifre iki kez reddedildi, denemeler durduruldu. Şifreyi kontrol et: iris wifi AğAdı,Şifre");
      break;
    }
    if (attempt + 1 < WIFI_ATTEMPTS) {
      // Modemin eski oturumu silmesi icin bekle (PMF / "Association refused")
      const uint32_t wait = 2000UL * (attempt + 1);
      VLOGF("[WiFi] %lu sn sonra tekrar denenecek\n", (unsigned long)(wait / 1000));
      if (waitOrCancel(wait)) break;
    }
  }
  if (netCancel) { wifiStop(); return false; }

  const uint8_t r = wifiLastReason;
  VLOGF("[WiFi] BAĞLANAMADI. Son sebep: %s\n", r ? netReasonText(r) : "zaman aşımı");
  if (isPasswordReason(r))           VLOGLN("[WiFi] İPUCU: Şifre büyük/küçük harf dahil modemdekiyle aynı mı?");
  else if (r == 208 || r == 209 || r == 203)
                                     VLOGLN("[WiFi] İPUCU: Modemi yeniden başlatmak ya da modemde PMF'yi 'isteğe bağlı' yapmak çözer.");
  else if (apN == 0 || r == 201)     VLOGLN("[WiFi] İPUCU: Ağ bulunamadı. Ad (büyük/küçük harf) doğru mu, 2.4 GHz mi, açık mı?");
  else if (aps[0].rssi < -75)        VLOGLN("[WiFi] İPUCU: Sinyal zayıf, Iris'i modeme yaklaştır.");
  return false;
}

// ======================= HTTP YARDIMCI =======================
struct HttpResp {
  int    status = 0;
  bool   chunked = false;
  long   contentLength = -1;
  String contentType;
  bool   connClose = false;     // sunucu baglantiyi kapatacak
};

static bool apiConnect(WiFiClientSecure& c) {
  c.setInsecure();   // Uretimde: c.setCACert(root_ca) ile sertifika dogrulamasi ekle
  c.setTimeout(15);  // saniye (zayif sinyalde el sikisma uzun surebilir)
  // Telefon hotspot'u ara sira baglantiyi sifirliyor (mbedTLS -0x0050): bir kez daha dene
  for (int attempt = 1; attempt <= 2 && !netCancel; attempt++) {
    if (c.connect(API_HOST, 443, 15000)) return true;
    char err[96] = "";
    c.lastError(err, sizeof(err));
    VLOGF("[NET] openrouter.ai'ye TLS bağlantısı kurulamadı (deneme %d/2): %s | boş heap %u KB, en büyük blok %u KB\n",
          attempt, err, (unsigned)(ESP.getFreeHeap() / 1024),
          (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) / 1024));
    c.stop();
    if (attempt == 1) delay(300);
  }
  return false;
}

constexpr long CONTENT_CHUNKED = -2;

static void sendRequestHead(WiFiClientSecure& c, const char* path, long contentLen, const char* method = "POST",
                            bool keepAlive = false) {
  String h;
  h.reserve(320);
  h += method; h += " "; h += path; h += " HTTP/1.1\r\n";
  h += "Host: "; h += API_HOST; h += "\r\n";
  h += "Authorization: Bearer "; h += creds.key; h += "\r\n";
  h += "X-Title: Refix Iris\r\n";
  if (contentLen >= 0) {
    h += "Content-Type: application/json\r\n";
    h += "Content-Length: "; h += String(contentLen); h += "\r\n";
  } else if (contentLen == CONTENT_CHUNKED) {     // uzunlugu bastan bilinmeyen akisli govde
    h += "Content-Type: application/json\r\n";
    h += "Transfer-Encoding: chunked\r\n";
  }
  h += keepAlive ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n";
  c.print(h);
}

// Veri gelene kadar bekler. >0: hazir bayt, 0: baglanti kapandi (ya da iptal), -1: zaman asimi
static int waitAvail(WiFiClientSecure& c, uint32_t timeoutMs) {
  const uint32_t t0 = millis();
  while (true) {
    if (netCancel) return 0;
    const int a = c.available();
    if (a > 0) return a;
    if (!c.connected()) return 0;
    if (millis() - t0 > timeoutMs) return -1;
    if (netIdleHook) netIdleHook();
    delay(2);
  }
}

static bool readLine(WiFiClientSecure& c, String& line, uint32_t timeoutMs) {
  line = "";
  while (true) {
    if (waitAvail(c, timeoutMs) <= 0) return false;
    const int ch = c.read();
    if (ch < 0) continue;
    if (ch == '\n') {
      if (line.endsWith("\r")) line.remove(line.length() - 1);
      return true;
    }
    if (line.length() < 1024) line += (char)ch;
  }
}

static bool readHeaders(WiFiClientSecure& c, HttpResp& r, uint32_t timeoutMs) {
  String line;
  do {                                                        // "HTTP/1.1 200 OK"
    if (!readLine(c, line, timeoutMs)) return false;
  } while (line.length() == 0);                              // acik baglantida onceki yanittan kalan bos satir
  const int sp = line.indexOf(' ');
  if (sp < 0) return false;
  r.status = line.substring(sp + 1).toInt();
  while (true) {
    if (!readLine(c, line, timeoutMs)) return false;
    if (line.length() == 0) break;                           // baslik sonu
    String low = line; low.toLowerCase();
    if (low.startsWith("transfer-encoding:") && low.indexOf("chunked") >= 0) r.chunked = true;
    else if (low.startsWith("content-length:")) r.contentLength = low.substring(15).toInt();
    else if (low.startsWith("content-type:")) { r.contentType = low.substring(13); r.contentType.trim(); }
    else if (low.startsWith("connection:") && low.indexOf("close") >= 0) r.connClose = true;
  }
  return true;
}

// Chunked veya Content-Length govdeyi seffaf okur
class BodyReader {
 public:
  BodyReader(WiFiClientSecure& c, const HttpResp& r, uint32_t timeoutMs)
    : c_(c), chunked_(r.chunked), remaining_(r.contentLength), timeout_(timeoutMs) {}

  // >0 okunan bayt, 0 govde bitti, -1 hata
  int read(uint8_t* buf, int maxLen) {
    if (done_) return 0;
    if (chunked_) {
      if (chunkLeft_ == 0) {
        String line;
        do { if (!readLine(c_, line, timeout_)) return -1; } while (line.length() == 0);
        chunkLeft_ = strtol(line.c_str(), nullptr, 16);
        if (chunkLeft_ <= 0) { done_ = true; return 0; }
      }
      const int n = rawRead(buf, (int)min((long)maxLen, chunkLeft_));
      if (n > 0) chunkLeft_ -= n;
      return n == 0 ? -1 : n;
    }
    if (remaining_ == 0) { done_ = true; return 0; }
    const int want = remaining_ > 0 ? (int)min((long)maxLen, remaining_) : maxLen;
    const int n = rawRead(buf, want);
    if (n == 0) { done_ = true; return 0; }                  // baglanti kapandi
    if (n > 0 && remaining_ > 0) remaining_ -= n;
    return n;
  }

 private:
  int rawRead(uint8_t* buf, int n) {
    const int a = waitAvail(c_, timeout_);
    if (a <= 0) return a;
    const int r = c_.read(buf, min(a, n));
    return r < 0 ? -1 : r;
  }
  WiFiClientSecure& c_;
  bool chunked_;
  long remaining_;
  long chunkLeft_ = 0;
  uint32_t timeout_;
  bool done_ = false;
};

static String readBodyString(WiFiClientSecure& c, const HttpResp& r, size_t maxLen, uint32_t timeoutMs) {
  BodyReader body(c, r, timeoutMs);
  String s;
  s.reserve(r.contentLength > 0 ? min((size_t)r.contentLength, maxLen) : 1024);
  uint8_t buf[256];
  while (true) {
    const int n = body.read(buf, sizeof(buf));
    if (n <= 0) break;
    for (int i = 0; i < n && s.length() < maxLen; i++) s += (char)buf[i];
  }
  return s;
}

// ======================= TEST / ANAHTAR =======================
bool netResolve(String& ip, uint32_t& ms) {
  IPAddress a;
  const uint32_t t0 = millis();
  const bool ok = WiFi.hostByName(API_HOST, a) && a != IPAddress(0, 0, 0, 0);
  ms = millis() - t0;
  ip = a.toString();
  return ok;
}

bool netTlsProbe(uint32_t& ms) {
  WiFiClientSecure c;
  const uint32_t t0 = millis();
  const bool ok = apiConnect(c);
  ms = millis() - t0;
  c.stop();
  return ok;
}

// GET /api/v1/key: anahtar gecerli mi, ne kadar harcandi, kalan limit
bool netCheckKey() {
  if (WiFi.status() != WL_CONNECTED) { VLOGLN("[API] Wi-Fi yok, anahtar kontrol edilemedi"); return false; }
  if (!creds.key.length()) { VLOGLN("[API] Anahtar ayarlanmamış. Seri monitöre yaz: iris anahtar sk-or-..."); return false; }
  const uint32_t t0 = millis();
  WiFiClientSecure c;
  if (!apiConnect(c)) return false;
  VLOGF("[API] openrouter.ai TLS bağlantısı tamam (%lu ms)\n", (unsigned long)(millis() - t0));
  sendRequestHead(c, "/api/v1/key", -1, "GET");
  HttpResp r;
  if (!readHeaders(c, r, 15000)) { VLOGLN("[API] Yanıt alınamadı"); return false; }
  const String body = readBodyString(c, r, 4096, 15000);
  if (r.status == 401) { VLOGLN("[API] Anahtar GEÇERSİZ (401). Yeni anahtar: iris anahtar sk-or-..."); return false; }
  if (r.status != 200) { VLOGF("[API] HTTP %d: %s\n", r.status, body.c_str()); return false; }
  JsonDocument doc;
  if (deserializeJson(doc, body)) { VLOGLN("[API] Yanıt çözülemedi"); return false; }
  JsonObject d = doc["data"];
  VLOGF("[API] Anahtar geçerli. Etiket: %s\n", (const char*)(d["label"] | "-"));
  VLOGF("[API] Harcama: toplam $%.4f, bugün $%.4f\n", (double)(d["usage"] | 0.0), (double)(d["usage_daily"] | 0.0));
  if (d["limit_remaining"].isNull()) VLOGLN("[API] Anahtar limiti: yok (hesap bakiyesi kullanılır)");
  else VLOGF("[API] Anahtarda kalan limit: $%.4f\n", d["limit_remaining"].as<double>());
  return true;
}

// ======================= STT =======================
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static size_t b64Len(size_t n) { return ((n + 2) / 3) * 4; }

static void put16(uint8_t* p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t* p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

static void makeWavHeader(uint8_t* h, uint32_t dataBytes, uint32_t rate) {
  memcpy(h, "RIFF", 4);      put32(h + 4, 36 + dataBytes);
  memcpy(h + 8, "WAVEfmt ", 8);
  put32(h + 16, 16);         put16(h + 20, 1);  put16(h + 22, 1);   // PCM, mono
  put32(h + 24, rate);       put32(h + 28, rate * 2);
  put16(h + 32, 2);          put16(h + 34, 16);                      // 16 bit
  memcpy(h + 36, "data", 4); put32(h + 40, dataBytes);
}

// G.711 mu-law WAV basligi (46 bayt): ornek basina 1 bayt, PCM'in yarisi kadar veri
static void makeWavHeaderMulaw(uint8_t* h, uint32_t dataBytes, uint32_t rate) {
  memcpy(h, "RIFF", 4);      put32(h + 4, dataBytes > 0xFFFFFFFFUL - 38 ? 0xFFFFFFFFUL : 38 + dataBytes);
  memcpy(h + 8, "WAVEfmt ", 8);
  put32(h + 16, 18);         put16(h + 20, 7);  put16(h + 22, 1);   // WAVE_FORMAT_MULAW, mono
  put32(h + 24, rate);       put32(h + 28, rate);
  put16(h + 32, 1);          put16(h + 34, 8);  put16(h + 36, 0);   // 8 bit, cbSize 0
  memcpy(h + 38, "data", 4); put32(h + 42, dataBytes);
}

static String sttPrefix() {
  String p = "{\"model\":\"";
  p += STT_MODEL;
  p += "\",\"language\":\"tr\",\"temperature\":0,\"input_audio\":{\"format\":\"wav\",\"data\":\"";
  return p;
}

// STT yanitini okur. Baglanti acik tutulacaksa ve sunucu kapatmiyorsa c acik kalir.
static String readSttResponse(WiFiClientSecure& c, bool keepAlive) {
  HttpResp r;
  if (!readHeaders(c, r, 30000)) { if (!netCancel) VLOGLN("[STT] Yanıt alınamadı (zaman aşımı)"); c.stop(); return ""; }
  const String body = readBodyString(c, r, 8192, 30000);
  if (!keepAlive || r.connClose || r.status != 200) c.stop();
  if (r.status != 200) {
    VLOGF("[STT] HTTP %d: %s\n", r.status, body.c_str());
    return "";
  }
  JsonDocument doc;
  if (deserializeJson(doc, body)) { VLOGLN("[STT] JSON çözülemedi"); return ""; }
  String text = doc["text"] | "";
  text.trim();
  return text;
}

// JSON govdesini RAM'de kurmadan, WAV'i base64'e cevirerek dogrudan sokete akitir (test: recBuf'taki ses)
String sttFromBuffer(size_t samples) {
  WiFiClientSecure c;
  if (!apiConnect(c)) return "";
  const String prefix = sttPrefix(), suffix = "\"}}";
  uint8_t hdr[44];
  const uint32_t dataBytes = samples * 2;
  makeWavHeader(hdr, dataBytes, REC_RATE);
  const size_t total = 44 + dataBytes;
  sendRequestHead(c, "/api/v1/audio/transcriptions", prefix.length() + b64Len(total) + suffix.length());
  bool ok = c.print(prefix) == prefix.length();

  // WAV: 44 bayt baslik + 16 bit little-endian PCM (mu-law tampondan acilarak)
  auto byteAt = [&](size_t i) -> uint32_t {
    if (i < 44) return hdr[i];
    const uint16_t v = (uint16_t)recAt((i - 44) >> 1);
    return ((i - 44) & 1) ? (v >> 8) : (v & 0xFF);
  };
  char* out = (char*)malloc(1024);   // 4'un kati olmali
  if (!out) return "";
  size_t o = 0;
  for (size_t i = 0; ok && i < total; i += 3) {
    const bool has1 = i + 1 < total, has2 = i + 2 < total;
    const uint32_t v = (byteAt(i) << 16) | ((has1 ? byteAt(i + 1) : 0) << 8) | (has2 ? byteAt(i + 2) : 0);
    out[o++] = B64[(v >> 18) & 63];
    out[o++] = B64[(v >> 12) & 63];
    out[o++] = has1 ? B64[(v >> 6) & 63] : '=';
    out[o++] = has2 ? B64[v & 63] : '=';
    if (o == 1024) { ok = c.write((const uint8_t*)out, o) == o; o = 0; }
  }
  if (ok && o) ok = c.write((const uint8_t*)out, o) == o;
  free(out);
  if (ok) ok = c.print(suffix) == suffix.length();
  if (!ok) { VLOGLN("[STT] Ses yüklenemedi"); return ""; }
  return readSttResponse(c, false);
}

// ---------------------- akisli STT ----------------------
// Ses, kaydedilirken parca parca (HTTP chunked) gonderilir: kayit suresi RAM'le sinirli degildir.
struct ChunkSender {
  WiFiClientSecure& c;
  char* buf;                                      // 1100 bayt (SttWork)
  bool ok = true;
  ChunkSender(WiFiClientSecure& cl, char* b) : c(cl), buf(b) {}
  void send(const char* data, size_t len) {       // tek TLS kaydi: "<hex>\r\n<veri>\r\n"
    if (!ok || !len) return;
    const int h = snprintf(buf, 16, "%X\r\n", (unsigned)len);
    memcpy(buf + h, data, len);
    buf[h + len] = '\r';
    buf[h + len + 1] = '\n';
    const size_t total = h + len + 2;
    if (c.write((const uint8_t*)buf, total) != total) ok = false;
  }
};

struct B64Stream {
  ChunkSender& out;
  uint8_t tri[3];
  int tn = 0;
  char* ob;                                       // 1024 bayt, 4'un kati (SttWork)
  size_t on = 0;
  B64Stream(ChunkSender& o, char* b) : out(o), ob(b) {}
  void flushOut() { out.send(ob, on); on = 0; }
  void put(uint8_t b) {
    tri[tn++] = b;
    if (tn < 3) return;
    const uint32_t v = ((uint32_t)tri[0] << 16) | ((uint32_t)tri[1] << 8) | tri[2];
    ob[on++] = B64[(v >> 18) & 63]; ob[on++] = B64[(v >> 12) & 63];
    ob[on++] = B64[(v >> 6) & 63];  ob[on++] = B64[v & 63];
    tn = 0;
    if (on == 1024) flushOut();
  }
  void finish() {
    if (tn) {
      const uint32_t v = ((uint32_t)tri[0] << 16) | ((uint32_t)(tn > 1 ? tri[1] : 0) << 8);
      ob[on++] = B64[(v >> 18) & 63]; ob[on++] = B64[(v >> 12) & 63];
      ob[on++] = tn > 1 ? B64[(v >> 6) & 63] : '=';
      ob[on++] = '=';
      tn = 0;
    }
    flushOut();
  }
};

// Akisli STT'nin calisma tamponlari: parca basina ayrilir (gorev yigininda ve statik bellekte degil)
struct SttWork { char chunk[1100]; char b64[1024]; int16_t s[512]; };

size_t   sttSamples = 0;
uint32_t sttWaitMs = 0;
int32_t  sttPeak = 0;

// Kaynak ilk veriyi verene kadar istek acilmaz (sessiz parca gonderilmez).
String sttStream(WiFiClientSecure& c, PullFn pull, SegResult& res, bool keepAlive) {
  sttSamples = 0;
  sttPeak = 0;
  sttWaitMs = 0;
  SttWork* w = (SttWork*)malloc(sizeof(SttWork));
  if (!w) { VLOGLN("[STT] Bellek yok"); res = SEG_FAIL; return ""; }
  int16_t* s = w->s;
  int n;
  do { n = pull(s, 512); } while (n == 0);
  if (n < 0) { free(w); res = n == -2 ? SEG_ABORT : n == -3 ? SEG_DROP : SEG_NODATA; return ""; }

  if (!c.connected()) {
    if (!apiConnect(c)) { while (pull(s, 512) >= 0) {} free(w); res = SEG_FAIL; return ""; }
    c.setNoDelay(true);
  }
  sendRequestHead(c, "/api/v1/audio/transcriptions", CONTENT_CHUNKED, "POST", keepAlive);
  ChunkSender cs(c, w->chunk);
  const String prefix = sttPrefix();
  cs.send(prefix.c_str(), prefix.length());

  B64Stream b64s(cs, w->b64);
  B64Stream* b64 = &b64s;
  // mu-law WAV: yukleme hizi ihtiyaci 16 bit PCM'in yarisi (~21 KB/s). Ses RAM'de zaten mu-law, kalite
  // kaybi yok. Uzunluk bastan bilinmedigi icin "bilinmiyor" (0xFFFFFFFF) yazilir.
  uint8_t hdr[46];
  makeWavHeaderMulaw(hdr, 0xFFFFFFFFUL, REC_RATE);
  for (int i = 0; i < 46; i++) b64->put(hdr[i]);

  while (cs.ok) {
    for (int i = 0; i < n; i++) {
      b64->put(mulawEnc(s[i]));
      const int32_t a = abs((int32_t)s[i]);
      if (a > sttPeak) sttPeak = a;
    }
    sttSamples += n;
    n = pull(s, 512);
    if (n == -1) break;
    if (n == -2 || n == -3) { free(w); c.stop(); res = n == -2 ? SEG_ABORT : SEG_DROP; return ""; }
    if (n < 0) n = 0;
  }
  if (cs.ok) {
    b64->finish();
    cs.send("\"}}", 3);
    if (cs.ok) c.print("0\r\n\r\n");                // chunked govde sonu
  }
  if (!cs.ok) {
    VLOGLN("[STT] Ses gönderilirken bağlantı koptu");
    c.stop();
    while (pull(s, 512) >= 0) {}                     // parcanin kalanini at
    free(w);
    res = SEG_FAIL;
    return "";
  }
  free(w);
  const uint32_t tUp = millis();
  const String text = readSttResponse(c, keepAlive);
  sttWaitMs = millis() - tUp;
  res = netCancel ? SEG_ABORT : SEG_OK;
  return text;
}

// ======================= LLM =======================
struct Turn { String user; String assistant; };
static Turn history[HISTORY_TURNS];
static int  historyCount = 0;
static String persona;

void llmSetPersona(const String& name) {
  persona = "Sen ";
  persona += name.length() ? name : String("Iris");
  persona += " adında, masada duran küçük, meraklı ve sıcak bir robot arkadaşsın ve Türkçe konuşursun. "
             "Cevapların hoparlörden sesli okunacak: en fazla 2-3 kısa cümle kur. "
             "Madde işareti, emoji, markdown, tablo veya kod kullanma. "
             "Sayıları, birimleri ve kısaltmaları okunacağı gibi yaz.";
}

void llmRemember(const String& u, const String& a) {
  if (historyCount == HISTORY_TURNS) {
    for (int i = 1; i < HISTORY_TURNS; i++) history[i - 1] = history[i];
    historyCount--;
  }
  history[historyCount].user = u;
  history[historyCount].assistant = a;
  historyCount++;
}

void llmForget() { historyCount = 0; }

void netRelease() {
  creds = NetCreds();
  persona = String();
  for (auto& t : history) t = Turn();
  historyCount = 0;
}
int  llmHistoryCount() { return historyCount; }

String llmAsk(const String& userText, bool withHistory) {
  String body;
  {
    JsonDocument req;
    req["model"] = LLM_MODEL;
    req["max_tokens"] = 400;
    req["temperature"] = 0.7;
    req["reasoning"]["effort"] = "low";   // dusuk gecikme icin az "dusunme"
    JsonArray msgs = req["messages"].to<JsonArray>();
    JsonObject sys = msgs.add<JsonObject>();
    sys["role"] = "system";
    sys["content"] = persona;
    for (int i = 0; withHistory && i < historyCount; i++) {
      JsonObject u = msgs.add<JsonObject>(); u["role"] = "user";      u["content"] = history[i].user;
      JsonObject a = msgs.add<JsonObject>(); a["role"] = "assistant"; a["content"] = history[i].assistant;
    }
    JsonObject u = msgs.add<JsonObject>();
    u["role"] = "user";
    u["content"] = userText;
    serializeJson(req, body);
  }

  WiFiClientSecure c;
  if (!apiConnect(c)) return "";
  sendRequestHead(c, "/api/v1/chat/completions", body.length());
  c.print(body);
  body = String();

  HttpResp r;
  if (!readHeaders(c, r, 45000)) { if (!netCancel) VLOGLN("[LLM] Yanıt alınamadı (zaman aşımı)"); return ""; }
  const String resp = readBodyString(c, r, 16384, 45000);
  c.stop();
  if (r.status != 200) {
    VLOGF("[LLM] HTTP %d: %s\n", r.status, resp.c_str());
    return "";
  }

  JsonDocument filter;
  filter["choices"][0]["message"]["content"] = true;
  filter["error"]["message"] = true;
  JsonDocument doc;
  if (deserializeJson(doc, resp, DeserializationOption::Filter(filter))) {
    VLOGLN("[LLM] JSON çözülemedi");
    return "";
  }
  if (!doc["error"].isNull()) {
    VLOGF("[LLM] Hata: %s\n", (const char*)(doc["error"]["message"] | "?"));
    return "";
  }
  String text = doc["choices"][0]["message"]["content"] | "";
  text.trim();
  return text;
}

// ======================= TTS =======================
static volatile uint32_t ttsTotal = 0;
uint32_t ttsTotalMs() { return ttsTotal; }

// Sesli okumayi bozan isaretleri temizler
String cleanForSpeech(String t) {
  const char* drop = "*#`_~>|";
  for (const char* d = drop; *d; d++) t.replace(String(*d), "");
  t.replace("\r", " ");
  t.replace("\n", " ");
  while (t.indexOf("  ") >= 0) t.replace("  ", " ");
  t.trim();
  if (t.length() > 800) t = t.substring(0, 800);
  return t;
}

bool ttsSpeak(const String& rawText, bool play, size_t* captured) {
  ttsTotal = 0;
  const String text = cleanForSpeech(rawText);
  if (text.length() == 0) return false;

  String body;
  {
    JsonDocument req;
    req["model"] = TTS_MODEL;
    req["input"] = text;
    req["voice"] = TTS_VOICE;
    req["response_format"] = "pcm";
    serializeJson(req, body);
  }

  WiFiClientSecure c;
  if (!apiConnect(c)) return false;
  sendRequestHead(c, "/api/v1/audio/speech", body.length());
  c.print(body);
  body = String();

  HttpResp r;
  if (!readHeaders(c, r, 30000)) { if (!netCancel) VLOGLN("[TTS] Yanıt alınamadı (zaman aşımı)"); return false; }
  if (r.status != 200) {
    VLOGF("[TTS] HTTP %d: %s\n", r.status, readBodyString(c, r, 2048, 10000).c_str());
    return false;
  }

  // Kaynak hiz: "audio/pcm; rate=24000" gibi bir parametre varsa onu kullan
  uint32_t srcRate = 24000;
  const int rp = r.contentType.indexOf("rate=");
  if (rp >= 0) { const long v = r.contentType.substring(rp + 5).toInt(); if (v >= 8000 && v <= 48000) srcRate = v; }
  VLOGF("[TTS] %s, kaynak %lu Hz\n", r.contentType.c_str(), (unsigned long)srcRate);

  // Dogrusal yeniden ornekleme (srcRate == AUDIO_RATE ise birebir gecer)
  const uint32_t step = (uint32_t)(((uint64_t)srcRate << 16) / AUDIO_RATE);
  uint32_t t = 0;          // 16.16 sabit nokta, prev..cur arasindaki konum
  int32_t prev = 0;
  bool havePrev = false;

  BodyReader bodyReader(c, r, 15000);
  uint8_t* in = (uint8_t*)malloc(1024);
  if (!in) { VLOGLN("[TTS] Bellek yok"); return false; }
  bool haveOdd = false, first = true;
  uint8_t oddByte = 0;
  size_t totalBytes = 0;

  size_t capN = 0;
  int capPhase = 0;
  int32_t capHeld = 0;
  auto emit = [&](int32_t s) {
    if (captured && recBuf && capN < recCap) {        // 24 kHz -> 16 kHz (3:2)
      if (capPhase == 0)      recPut(capN++, clip16(s));
      else if (capPhase == 1) capHeld = s;
      else                    recPut(capN++, clip16((capHeld + s) >> 1));
      if (++capPhase == 3) capPhase = 0;
    }
    if (play) playSample((s * VOICE_VOLUME_PCT) / 100);
  };

  // Calma tamponu: kayit tamponu bostaysa (STT testi yakalamasi yoksa) kullan
  if (play && playBegin(!captured)) netIdleHook = playPump;

  const uint32_t tStream = millis();
  while (!netCancel) {
    const int n = bodyReader.read(in, 1024);
    if (n <= 0) break;
    int i = 0;
    if (first) {   // saglayici yine de WAV basligi eklerse atla
      first = false;
      if (n >= 44 && memcmp(in, "RIFF", 4) == 0) i = 44;
    }
    totalBytes += n;
    for (; i < n; i++) {
      if (!haveOdd) { oddByte = in[i]; haveOdd = true; continue; }
      haveOdd = false;
      const int32_t cur = (int16_t)(oddByte | (in[i] << 8));
      if (!havePrev) { prev = cur; havePrev = true; emit(cur); continue; }
      while (t < 65536) {
        emit(prev + (int32_t)(((int64_t)(cur - prev) * t) >> 16));
        t += step;
      }
      t -= 65536;
      prev = cur;
    }
    playPump();
  }
  free(in);
  const uint32_t streamMs = millis() - tStream;
  const uint32_t audioMs  = (uint32_t)((uint64_t)totalBytes * 1000 / (srcRate * 2));
  if (netCancel) {                                 // araya girildi / cikildi: hemen sus
    netIdleHook = nullptr;
    playStop();
    c.stop();
    return false;
  }
  ttsTotal = audioMs;
  if (play) playFinish(&netCancel);
  netIdleHook = nullptr;
  c.stop();
  if (captured) *captured = capN;
  VLOGF("[TTS] %u bayt ses çalındı (%lu ms)\n", (unsigned)totalBytes, (unsigned long)audioMs);
  if (playUnderruns())
    VLOGF("[TTS] Ağ yetişemedi, tampon %lu kez yeniden dolduruldu (her seferinde kısa duraklama)\n",
          (unsigned long)playUnderruns());
  // Indirme gercek zamandan yavassa hoparlorde bosluklar olur
  if (play && audioMs > 1000 && streamMs > audioMs * 13 / 10)
    VLOGF("[TTS] UYARI: %lu ms'lik ses %lu ms'de indi. Ses kesik gelmiş olabilir: Wi-Fi sinyali zayıf (%d dBm).\n",
          (unsigned long)audioMs, (unsigned long)streamMs, WiFi.RSSI());
  return totalBytes > 0;
}


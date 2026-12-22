// Sparky Station per ideaspark ESP32 con LCD ST7789 1.14" (135x240)
// Un unico programma con un MENU: Sparky, Orologio, Meteo, Gioco,
// Monitor Internet e Wi-Fi. Il Monitor gira sempre in sottofondo.
// Bot Telegram per vedere tutto da fuori casa (/stato, /foto, /aiuto).
//
// Tasto BOOT:
//  - nel MENU: premi = scorri le app, tieni premuto = apri
//  - in un'app: tieni premuto = torna al menu; premi = azione
//    (Sparky: carezza · Gioco: salta · Monitor: cambia schermata)
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <SPI.h>
#include <WebServer.h>
#include <WiFi.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <qrcode.h>
#include <time.h>
#include "types.h"
#include "page.h"

constexpr int PIN_MOSI = 23, PIN_SCLK = 18, PIN_CS = 15, PIN_DC = 2, PIN_RST = 4, PIN_BL = 32;
constexpr int PIN_BOOT = 0;
constexpr int W = 240, H = 135;
constexpr uint32_t PERIOD = 5000;
constexpr int NS = 232, NLOG = 20;

Adafruit_ST7789 tft(&SPI, PIN_CS, PIN_DC, PIN_RST);
GFXcanvas16 *cv;
Preferences prefs;
WebServer server(80);
DNSServer dns;
SemaphoreHandle_t mux;

constexpr uint16_t rgb(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
const uint16_t PINK = rgb(255, 90, 140), WHITE = 0xFFFF, NIGHT = rgb(12, 12, 40), SOFT = rgb(150, 155, 200);
const uint16_t GREEN = rgb(84, 227, 155), YELLOW = rgb(255, 206, 77), RED = rgb(255, 90, 122), ORANGE = rgb(255, 157, 90), CYAN = rgb(70, 230, 255);
const uint16_t EYE[] = {CYAN, rgb(120, 255, 170), YELLOW, rgb(150, 150, 255), PINK};

// navigazione
bool inMenu = true;
int menuSel = 0;
App curApp = SPARKY;
int monSub = 0;  // 0 live, 1 registro, 2 statistiche
uint32_t lastTouch = 0;
int brightness = 200;

// Sparky
Mood mood = FELICE;
uint32_t moodUntil = 0;
float gazeX = 0, gazeY = 0, targetX = 0, targetY = 0;
uint32_t nextGaze = 0, nextBlink = 2000, blinkStart = 0, nextHeart = 0;
Star stars[36];
Heart hearts[14];
String message; uint32_t messageStart = 0;

// meteo
Weather wx = {};
String city; bool cityChanged = false;

// monitor (sottofondo)
int16_t hist[NS]; int histLen = 0;
MState curState = OFFLINE;
int curMs = 0, curRssi = 0;
uint32_t checks = 0, oks = 0, outages = 0, totalDown = 0, longest = 0;
uint64_t sumMs = 0; int okCount = 0;
uint32_t downSince = 0, downEpoch = 0; uint8_t downType = 0;
LogEntry logs[NLOG]; int logLen = 0;
uint32_t testDownUntil = 0;

// gioco
constexpr int GROUND = 118, PX = 40;
GameState game = READY;
Block blocks[3];
float py = 0, pv = 0, speed = 120, dist = 0;
int record = 0; bool newRecord = false; uint32_t overAt = 0;

// rete
Net net = AP_ONLY;
String apName, apPass, ssid, pass;
uint32_t netSince = 0;
bool apOn = false, joinFailed = false;
volatile int netReason = 0;

// Telegram
String tgToken, tgChat, tgApi = "https://api.telegram.org";
int64_t tgOffset = 0;
String alertQ[6]; int alertN = 0;
void pushAlert(const String &s) { if (alertN < 6) alertQ[alertN++] = s; }

// ---------- helper ----------
void setMood(Mood m, uint32_t ms) { mood = m; moodUntil = millis() + ms; }
bool timeOk() { return time(nullptr) > 1700000000; }
void textAt(int x, int y, int s, uint16_t c, const String &t) { cv->setTextSize(s); cv->setTextColor(c); cv->setCursor(x, y); cv->print(t); }
void textMid(int cx, int y, int s, uint16_t c, const String &t) { textAt(cx - (int)t.length() * 3 * s, y, s, c, t); }
String durStr(uint32_t s) { char b[16]; if (s < 60) snprintf(b, sizeof b, "%us", s); else if (s < 3600) snprintf(b, sizeof b, "%um%02us", s / 60, s % 60); else snprintf(b, sizeof b, "%uh%02um", s / 3600, s % 3600 / 60); return b; }

Weather getWx() { xSemaphoreTake(mux, portMAX_DELAY); Weather w = wx; xSemaphoreGive(mux); return w; }
String getCity() { xSemaphoreTake(mux, portMAX_DELAY); String c = city; xSemaphoreGive(mux); return c; }
tm localNow() { Weather w = getWx(); time_t now = time(nullptr); tm o; if (w.ok) { now += w.offset; gmtime_r(&now, &o); } else localtime_r(&now, &o); return o; }

const char *reasonText() {
  switch (netReason) {
    case WIFI_REASON_NO_AP_FOUND: return "rete non trovata";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "password errata";
    default: return "non collegato";
  }
}
void onWifi(WiFiEvent_t e, WiFiEventInfo_t info) {
  if (e != ARDUINO_EVENT_WIFI_STA_DISCONNECTED) return;
  int why = info.wifi_sta_disconnected.reason;
  if (why != WIFI_REASON_ASSOC_LEAVE && why != WIFI_REASON_AUTH_LEAVE && why != WIFI_REASON_STA_LEAVING) netReason = why;
}

String toCp437(const String &in) {
  static const struct { uint16_t u; uint8_t c; } MAP[] = {
    {0xE0,0x85},{0xE8,0x8A},{0xE9,0x82},{0xEC,0x8D},{0xF2,0x95},{0xF9,0x97},{0xC9,0x90},
    {0xE7,0x87},{0xF2,0x95},{0xB0,0xF8},{0x2019,'\''},{0x2018,'\''},{0x201C,'"'},{0x201D,'"'},{0x2764,3}};
  String out;
  for (size_t i = 0; i < in.length();) {
    uint8_t b = in[i++];
    if (b < 0x80) { if (b >= 32) out += (char)b; continue; }
    int extra = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0;
    uint32_t u = extra == 3 ? b & 7 : extra == 2 ? b & 15 : b & 31;
    for (int k = 0; k < extra && i < in.length(); k++) u = (u << 6) | (in[i++] & 63);
    if (u == 0xFE0F) continue;
    char c = '?';
    for (auto &m : MAP) if (m.u == u) c = (char)m.c;
    out += c;
  }
  return out;
}

String urlEncode(const String &s) {
  String o; char b[4];
  for (size_t i = 0; i < s.length(); i++) { uint8_t c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.') o += (char)c; else { snprintf(b, sizeof b, "%%%02X", c); o += b; } }
  return o;
}
bool httpGet(const String &url, String &out, int toMs = 12000) {
  esp_http_client_config_t c = {}; c.url = url.c_str(); c.crt_bundle_attach = esp_crt_bundle_attach; c.timeout_ms = toMs;
  auto h = esp_http_client_init(&c); if (!h) return false;
  bool ok = false;
  if (esp_http_client_open(h, 0) == ESP_OK) {
    esp_http_client_fetch_headers(h);
    if (esp_http_client_get_status_code(h) == 200) {
      char buf[512]; int n; out = "";
      while ((n = esp_http_client_read(h, buf, sizeof buf)) > 0 && out.length() < 14000) out.concat(buf, n);
      ok = n <= 0;
    }
  }
  esp_http_client_cleanup(h); return ok;
}

// ---------- disegno di Sparky ----------
void heart(int x, int y, int s, uint16_t c) {
  cv->fillCircle(x - s, y, s, c); cv->fillCircle(x + s, y, s, c);
  cv->fillTriangle(x - 2 * s, y + s / 2, x + 2 * s, y + s / 2, x, y + 3 * s, c);
  cv->fillRect(x - s / 2, y - s / 3, s | 1, s, c);
}
void addHeart(int x, int y) { for (auto &h : hearts) if (!h.on) { h = {(float)x, (float)y, random(8, 20) / 10.0f, random(628) / 100.0f, (int)random(3, 6), true}; return; } }
void pet() { setMood(INNAMORATO, 5000); for (int i = 0; i < 8; i++) addHeart(random(20, W - 20), random(90, H + 10)); }

void drawSky(float t) {
  for (int y = 0; y < H; y++) { float k = (float)y / H; cv->drawFastHLine(0, y, W, rgb(8 + 50 * k, 8 + 14 * k, 36 + 60 * k)); }
  for (auto &s : stars) { int b = 130 + 120 * sinf(t * s.speed + s.phase); uint16_t c = rgb(b, b, min(255, b + 30));
    cv->drawPixel(s.x, s.y, c); if (b > 225) { cv->drawFastHLine(s.x - 1, s.y, 3, c); cv->drawFastVLine(s.x, s.y - 1, 3, c); } }
}
float updateEyes(uint32_t now) {
  if (now > nextGaze) { targetX = random(-14, 15); targetY = random(-8, 9); nextGaze = now + random(700, 2600); }
  gazeX += (targetX - gazeX) * 0.18f; gazeY += (targetY - gazeY) * 0.18f;
  if (now > nextBlink) { blinkStart = now; nextBlink = now + (random(5) == 0 ? 320 : random(1800, 4800)); }
  float b = (now - blinkStart) / 180.0f;
  return b < 1 ? fabsf(1 - 2 * b) : 1;
}
void drawEye(int cx, int cy, bool right, float open, float t, float k, Mood m) {
  uint16_t c = EYE[m];
  if (m == INNAMORATO) { heart(cx, cy - 9 * k, max(2.0f, (11 + 2 * sinf(t * 7)) * k), c); return; }
  if (m == ASSONNATO) open *= 0.22f;
  float hh0 = m == SORPRESO ? 58 : (m == CURIOSO && right) ? 34 : 50;
  int w = 44 * k, hh = max(3, (int)(hh0 * open * k));
  cv->fillRoundRect(cx - w / 2, cy - hh / 2, w, hh, min((int)(16 * k), hh / 2), c);
  if (hh > 24 * k) { int px = cx + gazeX * 0.5f * k, py2 = cy + gazeY * 0.5f * k;
    cv->fillCircle(px, py2, max(2, (int)((m == SORPRESO ? 7 : 11) * k)), NIGHT); cv->fillCircle(px + 4 * k, py2 - 4 * k, max(1, (int)(3 * k)), WHITE); }
}
void drawFace(int cx, int cy, float k, float open, float t, Mood m) {
  drawEye(cx - 42 * k, cy, false, open, t, k, m);
  drawEye(cx + 42 * k, cy, true, open, t, k, m);
  int bw = 20 * k, bh = max(3, (int)(9 * k));
  cv->fillRoundRect(cx - 78 * k, cy + 32 * k, bw, bh, bh / 2, PINK);
  cv->fillRoundRect(cx + 58 * k, cy + 32 * k, bw, bh, bh / 2, PINK);
  int my = cy + 36 * k;
  if (m == SORPRESO) { cv->fillCircle(cx, my + 4 * k, 8 * k, WHITE); cv->fillCircle(cx, my + 4 * k, 5 * k, NIGHT); }
  else if (m == ASSONNATO) cv->fillCircle(cx, my + 3 * k, max(1.0f, (4 + 2 * sinf(t * 1.6f)) * k), WHITE);
  else if (m == CURIOSO) cv->fillRoundRect(cx - 9 * k, my + 2 * k, 18 * k, max(2, (int)(4 * k)), 1, WHITE);
  else { int r = 15 * k; for (int x = -r; x <= r; x++) cv->fillCircle(cx + x, my + 9 * k - x * x / (int)(25 * k), k > 0.7f ? 2 : 1, WHITE); }
}
void drawHearts(uint32_t now, float t) {
  if (mood == INNAMORATO && now > nextHeart) { addHeart(random(15, W - 15), H + 5); nextHeart = now + 220; }
  for (auto &h : hearts) if (h.on) { h.y -= h.vy; heart(h.x + 5 * sinf(t * 3 + h.phase), h.y, h.size, rgb(255, 70 + h.size * 12, 130)); if (h.y < -20) h.on = false; }
}
void drawMessage(uint32_t now) {
  if (message.isEmpty()) return;
  int width = message.length() * 18, x = W - (int)((now - messageStart) / 1000.0f * 75) % (W + width);
  if (now - messageStart > max(20000UL, (W + width) * 1000UL / 75)) { message = ""; return; }
  cv->fillRect(0, H - 32, W, 32, NIGHT); cv->drawFastHLine(0, H - 32, W, CYAN);
  textAt(x, H - 26, 3, YELLOW, message);
}

// ---------- app Sparky / orologio / meteo ----------
void screenSparky(uint32_t now, float t, float open) {
  drawSky(t);
  float bob = sinf(t * (mood == ASSONNATO ? 1.6f : 3)) * 3;
  drawFace(W / 2 + gazeX * 0.6f, 56 + bob + gazeY * 0.4f, 1, open, t, mood);
  if (mood == ASSONNATO) for (int i = 0; i < 3; i++) { float p = fmodf(t * 0.35f + i / 3.0f, 1);
    textAt(178 + p * 30 + 4 * sinf(p * 9), 48 - p * 44, 1 + (int)(p * 2.9f), rgb(90 + 160 * (1 - p), 90 + 160 * (1 - p), 255), "z"); }
  drawHearts(now, t);
}
Sky skyOf(int code) { if (code <= 1) return SERENO; if (code <= 3) return NUVOLE; if (code <= 48) return NEBBIA; if ((code >= 71 && code <= 77) || code == 85 || code == 86) return NEVE; if (code >= 95) return TEMPORALE; return PIOGGIA; }
const char *SKY_NAMES[] = {"Sereno", "Nuvoloso", "Nebbia", "Pioggia", "Neve", "Temporale"};
void screenClock(uint32_t now, float t, float open) {
  drawSky(t);
  if (!timeOk()) { drawFace(W / 2, 42, 0.65f, open, t, CURIOSO); textMid(W / 2, 92, 2, WHITE, "Che ore sono?"); textMid(W / 2, 116, 1, SOFT, net == NET_ONLINE ? "Chiedo l'ora..." : "Collegami al Wi-Fi"); return; }
  static const char *D[] = {"dom", "lun", "mar", "mer", "gio", "ven", "sab"};
  static const char *MO[] = {"gennaio", "febbraio", "marzo", "aprile", "maggio", "giugno", "luglio", "agosto", "settembre", "ottobre", "novembre", "dicembre"};
  tm n = localNow(); char b[32];
  snprintf(b, sizeof b, "%02d%c%02d", n.tm_hour, (now / 500) % 2 ? ':' : ' ', n.tm_min);
  textMid(W / 2 + 3, 10, 6, CYAN, b);
  snprintf(b, sizeof b, "%s %d %s", D[n.tm_wday], n.tm_mday, MO[n.tm_mon]);
  textMid(W / 2, 66, 2, WHITE, b);
  bool night = n.tm_hour >= 23 || n.tm_hour < 7;
  drawFace(52, 104, 0.45f, open, t, night ? ASSONNATO : mood);
  Weather w = getWx(); if (w.ok) textAt(130, 98, 3, YELLOW, String((int)roundf(w.temp)) + (char)0xF8 + "C");
}
void cloud(int x, int y, uint16_t c) { cv->fillCircle(x - 14, y + 4, 9, c); cv->fillCircle(x, y - 2, 13, c); cv->fillCircle(x + 15, y + 3, 10, c); cv->fillRoundRect(x - 23, y + 3, 48, 11, 5, c); }
void screenWeather(float t, float open) {
  drawSky(t); Weather w = getWx();
  if (!w.ok) { drawFace(W / 2, 42, 0.65f, open, t, CURIOSO); textMid(W / 2, 92, 2, WHITE, "Che tempo fa?");
    textMid(W / 2, 116, 1, SOFT, net != NET_ONLINE ? "Collegami al Wi-Fi" : getCity().isEmpty() ? "Scegli la citt\x85" : "Guardo fuori..."); return; }
  Sky s = skyOf(w.code); const uint16_t GREY = rgb(170, 175, 205); int cx = 62;
  if (s == SERENO) { if (w.day) { for (int i = 0; i < 8; i++) { float a = i * PI / 4 + t * 0.5f; cv->drawLine(cx + 19 * cosf(a), 26 + 19 * sinf(a), cx + 25 * cosf(a), 26 + 25 * sinf(a), YELLOW); } cv->fillCircle(cx, 26, 15, YELLOW); }
    else { cv->fillCircle(cx, 26, 16, rgb(240, 235, 200)); cv->fillCircle(cx + 8, 21, 14, rgb(17, 10, 47)); } }
  else if (s == NEBBIA) { for (int i = 0; i < 4; i++) cv->fillRoundRect(cx - 40 + 7 * sinf(t + i), 10 + i * 10, 80, 4, 2, GREY); }
  else { cloud(cx - 16 + 4 * sinf(t * 0.8f), 22, GREY); cloud(cx + 20 + 4 * sinf(t * 0.6f + 2), 26, rgb(205, 210, 235)); }
  Mood m = s == TEMPORALE ? SORPRESO : s == NEBBIA ? CURIOSO : w.day ? FELICE : ASSONNATO;
  drawFace(cx, 90, 0.62f, open, t, m);
  if (s == PIOGGIA || s == TEMPORALE) for (int i = 0; i < 16; i++) { int x = 6 + (i * 37) % 112, y = 42 + (int)(t * 130 + i * 41) % 92; cv->drawLine(x, y, x - 2, y + 6, rgb(110, 180, 255)); }
  if (s == NEVE) for (int i = 0; i < 16; i++) cv->fillCircle(6 + (i * 37) % 112 + 3 * sinf(t * 2 + i), 42 + (int)(t * 28 + i * 41) % 92, 1 + i % 2, WHITE);
  if (s == TEMPORALE && fmodf(t, 2.4f) < 0.3f) { cv->fillTriangle(cx + 6, 38, cx - 5, 56, cx + 4, 54, YELLOW); cv->fillTriangle(cx + 9, 50, cx - 2, 53, cx - 3, 70, YELLOW); }
  String c = toCp437(getCity()); if (c.length() > 15) c = c.substring(0, 14) + ".";
  textAt(126, 12, 1, SOFT, c);
  textAt(126, 28, 4, WHITE, String((int)roundf(w.temp)) + (char)0xF8);
  textAt(126, 68, 2, CYAN, SKY_NAMES[s]);
  textAt(126, 94, 1, SOFT, "min " + String((int)roundf(w.tmin)) + (char)0xF8 + "  max " + String((int)roundf(w.tmax)) + (char)0xF8);
  textAt(126, 110, 1, SOFT, "pioggia " + String(w.rain) + "%");
}

// ---------- gioco ----------
float gapAhead() { return speed * random(95, 190) / 100.0f; }
void gameStart() { py = pv = dist = 0; speed = 120; newRecord = false; float x = W + 40; for (auto &b : blocks) { b = {x, (int)random(9, 16), (int)random(14, 28)}; x += gapAhead() + 30; } game = PLAYING; }
void gameTap() { lastTouch = millis(); if (game == PLAYING) { if (py <= 0) pv = 285; } else if (game == READY || millis() - overAt > 500) gameStart(); }
void screenGame(uint32_t now, float t, float dt, float open) {
  if (game == PLAYING) {
    speed = min(250.0f, speed + 3.5f * dt); dist += speed * dt; pv -= 820 * dt; py = max(0.0f, py + pv * dt); if (py <= 0 && pv < 0) pv = 0;
    for (auto &b : blocks) { b.x -= speed * dt;
      if (b.x < -20) { float far = 0; for (auto &o : blocks) far = max(far, o.x); b = {max((float)W, far + gapAhead()), (int)random(9, 16), (int)random(14, 28)}; }
      if (b.x < PX + 11 && b.x + b.w > PX - 11 && py < b.h - 3) { game = OVER; overAt = now; int sc = dist / 20; if (sc > record) { record = sc; newRecord = true; prefs.putInt("record", record); } } }
  }
  drawSky(t);
  cv->fillRect(0, GROUND, W, H - GROUND, rgb(40, 30, 90)); cv->drawFastHLine(0, GROUND, W, CYAN);
  for (int i = 0; i < 9; i++) cv->drawFastHLine(W - ((int)dist + i * 31) % (W + 20), GROUND + 5 + i % 3 * 4, 8, rgb(90, 75, 160));
  if (game != READY) for (auto &b : blocks) { cv->fillRoundRect(b.x, GROUND - b.h, b.w, b.h, 3, rgb(90, 220, 120)); cv->drawRoundRect(b.x, GROUND - b.h, b.w, b.h, 3, rgb(30, 120, 60)); }
  int y = GROUND - 26 - (int)py;
  cv->fillRoundRect(PX - 14, y, 28, 24, 7, rgb(48, 52, 110)); cv->drawRoundRect(PX - 14, y, 28, 24, 7, CYAN);
  if (game == OVER) { textAt(PX - 9, y + 6, 1, PINK, "x"); textAt(PX + 4, y + 6, 1, PINK, "x"); }
  else { int eh = max(2, (int)(9 * open)); cv->fillRoundRect(PX - 9, y + 11 - eh / 2, 7, eh, 2, CYAN); cv->fillRoundRect(PX + 3, y + 11 - eh / 2, 7, eh, 2, CYAN); }
  textAt(8, 6, 2, WHITE, String((int)(dist / 20)));
  String r = "record " + String(record); textAt(W - 8 - r.length() * 6, 8, 1, SOFT, r);
  if (game == READY) { textMid(W / 2, 40, 3, YELLOW, "SALTA!"); textMid(W / 2, 70, 1, WHITE, "BOOT per iniziare"); }
  else if (game == OVER) { textMid(W / 2, 36, 3, newRecord ? YELLOW : PINK, newRecord ? "RECORD!" : "OPS!"); textMid(W / 2, 66, 1, WHITE, "BOOT: rigioca  tieni: menu"); }
}

// ---------- monitor ----------
bool tcpPing(IPAddress ip, uint16_t port, uint32_t to, uint32_t &ms) { WiFiClient c; uint32_t t = millis(); bool ok = c.connect(ip, port, to); ms = millis() - t; c.stop(); return ok; }
void pushSample(int16_t v) { if (histLen < NS) hist[histLen++] = v; else { memmove(hist, hist + 1, (NS - 1) * sizeof(int16_t)); hist[NS - 1] = v; } }
void probeTask(void *) {
  for (;;) {
    MState st; int16_t sample; int ms = 0;
    bool fake = (int32_t)(millis() - testDownUntil) < 0;
    if (WiFi.status() != WL_CONNECTED) { st = OFFLINE; sample = -2; }
    else { uint32_t t; if (!fake && (tcpPing(IPAddress(1, 1, 1, 1), 443, 3000, t) || tcpPing(IPAddress(8, 8, 8, 8), 53, 3000, t))) { st = ONLINE; ms = t; sample = min<uint32_t>(t, 9999); } else { st = LAN_ONLY; sample = -1; } }
    int rssi = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;
    xSemaphoreTake(mux, portMAX_DELAY);
    curState = st; curMs = ms; curRssi = rssi; checks++;
    if (st == ONLINE) { oks++; sumMs += ms; okCount++; }
    bool down = st != ONLINE;
    if (down && downSince == 0) { downSince = millis(); downEpoch = timeOk() ? time(nullptr) : 0; downType = st == OFFLINE ? 2 : 1; }
    if (!down && downSince) {
      uint32_t d = (millis() - downSince) / 1000; logs[logLen % NLOG] = {downEpoch, d, downType}; logLen++;
      outages++; totalDown += d; if (d > longest) longest = d;
      prefs.putUInt("nm_out", outages); prefs.putUInt("nm_dt", totalDown); prefs.putUInt("nm_long", longest);
      char hm[8] = "--:--"; if (downEpoch) { time_t w = downEpoch; tm tv; localtime_r(&w, &tv); snprintf(hm, sizeof hm, "%02d:%02d", tv.tm_hour, tv.tm_min); }
      pushAlert(String(downType == 2 ? "\xE2\x9C\x85 Wi-Fi tornato" : "\xE2\x9C\x85 Internet tornato") + ": caduto alle " + hm + ", durata " + durStr(d));
      downSince = 0;
    }
    pushSample(sample);
    xSemaphoreGive(mux);
    delay(PERIOD);
  }
}
void header(const char *title, MState st) {
  const char *W3[] = {"ONLINE", "SOLO LAN", "OFFLINE"};
  uint16_t c = st == ONLINE ? GREEN : st == LAN_ONLY ? YELLOW : RED;
  cv->fillRoundRect(2, 2, W - 4, 20, 5, rgb(20, 20, 50)); textAt(8, 7, 1, SOFT, title);
  cv->fillRoundRect(W - 78, 4, 74, 16, 4, c); textMid(W - 41, 8, 1, NIGHT, W3[st]);
}
void drawGraph(int x0, int y0, int w, int h, int16_t *hv, int n) {
  cv->fillRoundRect(x0, y0, w, h, 4, rgb(16, 16, 42));
  int mx = 60; for (int i = 0; i < n; i++) if (hv[i] > mx) mx = hv[i]; mx = ((mx + 19) / 20) * 20;
  for (int i = 1; i < 4; i++) cv->drawFastHLine(x0, y0 + h * i / 4, w, rgb(32, 32, 66));
  float bw = (float)(w - 2) / NS;
  for (int i = 0; i < n; i++) { int v = hv[i], bx = x0 + 1 + i * bw, ww = max(1, (int)bw);
    if (v == -2) cv->fillRect(bx, y0 + 1, ww, h - 2, RED);
    else if (v == -1) cv->fillRect(bx, y0 + 1, ww, h - 2, YELLOW);
    else if (v >= 0) { int bh = max(1, (int)((float)v / mx * (h - 2))); cv->fillRect(bx, y0 + h - 1 - bh, ww, bh, v < 80 ? GREEN : v < 200 ? YELLOW : ORANGE); } }
  textAt(x0 + 3, y0 + 2, 1, SOFT, String(mx) + "ms");
}
Mood moodFor(MState st) { return st == ONLINE ? FELICE : st == LAN_ONLY ? CURIOSO : SORPRESO; }
void screenMonitorLive(uint32_t now, float t, float open) {
  xSemaphoreTake(mux, portMAX_DELAY); MState st = curState; int ms = curMs, rssi = curRssi; uint32_t cd = downSince ? (now - downSince) / 1000 : 0;
  int16_t hv[NS]; int n = histLen; memcpy(hv, hist, n * sizeof(int16_t)); xSemaphoreGive(mux);
  drawSky(t); header("Internet", st); drawFace(34, 54, 0.6f, open, t, moodFor(st));
  int x = 72;
  if (st == ONLINE) { textAt(x, 28, 4, WHITE, String(ms)); textAt(x + (ms < 10 ? 24 : ms < 100 ? 48 : 72), 40, 2, SOFT, "ms"); }
  else textAt(x, 30, 3, st == LAN_ONLY ? YELLOW : RED, st == LAN_ONLY ? "no web" : "no wifi");
  textAt(x, 64, 1, SOFT, "segnale " + String(rssi) + " dBm");
  textAt(x, 76, 1, cd ? RED : GREEN, cd ? "caduto da " + durStr(cd) : "connessione ok");
  drawGraph(2, 92, W - 4, 41, hv, n);
}
void screenMonitorStats(float t) {
  xSemaphoreTake(mux, portMAX_DELAY); uint32_t c = checks, o = oks, out = outages, dt = totalDown, lg = longest; int avg = okCount ? sumMs / okCount : 0; MState st = curState; xSemaphoreGive(mux);
  drawSky(t); header("Statistiche", st); float up = c ? 100.0f * o / c : 0;
  textAt(8, 30, 2, up > 99 ? GREEN : up > 95 ? YELLOW : RED, "attivo " + String(up, 1) + "%");
  textAt(8, 56, 1, SOFT, "controlli: " + String(c)); textAt(8, 70, 1, SOFT, "cadute: " + String(out));
  textAt(8, 84, 1, SOFT, "offline totale: " + durStr(dt)); textAt(8, 98, 1, SOFT, "piu' lunga: " + durStr(lg));
  textAt(8, 112, 1, SOFT, "ritardo medio: " + String(avg) + " ms");
}
void screenMonitorLog(float t) {
  xSemaphoreTake(mux, portMAX_DELAY); MState st = curState; int n = min(logLen, NLOG); LogEntry e[NLOG]; for (int i = 0; i < n; i++) e[i] = logs[(logLen - 1 - i + NLOG * 4) % NLOG]; xSemaphoreGive(mux);
  drawSky(t); header("Registro cadute", st);
  if (!n) { textMid(W / 2, 60, 2, GREEN, "Nessuna caduta"); textMid(W / 2, 84, 1, SOFT, "tutto bene finora"); return; }
  for (int i = 0; i < n && i < 7; i++) { int y = 28 + i * 15; char hm[8] = "--:--";
    if (e[i].when) { time_t w = e[i].when; tm tv; localtime_r(&w, &tv); snprintf(hm, sizeof hm, "%02d:%02d", tv.tm_hour, tv.tm_min); }
    textAt(8, y, 1, e[i].type == 2 ? RED : YELLOW, (e[i].type == 2 ? "wifi " : "web  ") + String(hm));
    textAt(150, y, 1, SOFT, "durata " + durStr(e[i].dur)); }
}

// ---------- Wi-Fi con QR ----------
int qrX, qrY, qrBox;
void paintQr(esp_qrcode_handle_t q) { int n = esp_qrcode_get_size(q), k = qrBox / (n + 4), off = (qrBox - n * k) / 2;
  cv->fillRoundRect(qrX, qrY, qrBox, qrBox, 5, WHITE);
  for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) if (esp_qrcode_get_module(q, x, y)) cv->fillRect(qrX + off + x * k, qrY + off + y * k, k, k, 0); }
void screenNet(float t) {
  drawSky(t); header("Wi-Fi", curState);
  String data = net == NET_ONLINE ? "http://" + WiFi.localIP().toString() : "WIFI:T:WPA;S:" + apName + ";P:" + apPass + ";;";
  qrX = 6; qrY = 26; qrBox = 101;
  esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT(); cfg.display_func = paintQr; cfg.max_qrcode_version = 6; cfg.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
  esp_qrcode_generate(&cfg, data.c_str());
  int x = 118;
  if (net == NET_ONLINE) { textAt(x, 30, 2, GREEN, "Online!"); textAt(x, 54, 1, WHITE, "Dal telefono:"); textAt(x, 70, 1, YELLOW, "sparky.local"); textAt(x, 84, 1, YELLOW, WiFi.localIP().toString()); }
  else { textAt(x, 28, 1, WHITE, "1. Inquadra il QR"); textAt(x, 42, 1, YELLOW, apName); textAt(x, 54, 2, YELLOW, apPass); textAt(x, 78, 1, WHITE, "2. Apri nel browser"); textAt(x, 90, 1, YELLOW, "192.168.4.1"); if (joinFailed) textAt(x, 110, 1, RED, reasonText()); }
}

// ---------- menu ----------
void iconApp(int cx, int cy, App a, uint16_t c) {
  switch (a) {
    case SPARKY: cv->fillRoundRect(cx - 9, cy - 7, 7, 9, 2, c); cv->fillRoundRect(cx + 2, cy - 7, 7, 9, 2, c); cv->drawFastHLine(cx - 6, cy + 7, 12, c); break;
    case CLOCK: cv->drawCircle(cx, cy, 11, c); cv->drawLine(cx, cy, cx, cy - 7, c); cv->drawLine(cx, cy, cx + 5, cy, c); break;
    case WEATHER: cv->fillCircle(cx - 2, cy, 7, c); for (int i = 0; i < 8; i++) { float an = i * PI / 4; cv->drawLine(cx - 2 + 9 * cosf(an), cy + 9 * sinf(an), cx - 2 + 12 * cosf(an), cy + 12 * sinf(an), c); } break;
    case GAME: cv->fillRoundRect(cx - 3, cy + 2, 10, 8, 2, c); for (int i = -8; i <= 2; i++) cv->drawPixel(cx + i, cy + 2 - (i + 8) * (i + 8) / 10, c); break;
    case MONITOR: for (int i = 0; i < 4; i++) cv->fillRect(cx - 10 + i * 6, cy + 8 - (i * 3 + 4), 4, i * 3 + 4, c); break;
    case WIFI: for (int i = 1; i <= 3; i++) cv->drawCircleHelper(cx, cy + 6, i * 4, 0x03, c); cv->fillCircle(cx, cy + 6, 2, c); break;
    default: break;
  }
}
void drawMenu(uint32_t now, float t) {
  drawSky(t);
  textMid(W / 2, 6, 1, SOFT, "SPARKY STATION  -  scegli un'app");
  const char *NM[] = {"Sparky", "Orologio", "Meteo", "Gioco", "Monitor", "Wi-Fi"};
  int tw = 74, th = 44, gx = 6, gy = 20, mx = 6, my = 6;
  for (int i = 0; i < N_APPS; i++) {
    int col = i % 3, row = i / 3;
    int x = gx + col * (tw + mx), y = gy + row * (th + my);
    bool sel = i == menuSel;
    uint16_t bg = sel ? rgb(40, 44, 100) : rgb(20, 20, 48), bd = sel ? CYAN : rgb(50, 50, 90), ic = sel ? CYAN : SOFT;
    cv->fillRoundRect(x, y, tw, th, 7, bg); cv->drawRoundRect(x, y, tw, th, 7, bd);
    iconApp(x + tw / 2, y + 16, (App)i, ic);
    textMid(x + tw / 2, y + th - 11, 1, sel ? WHITE : SOFT, NM[i]);
  }
  // pallino stato connessione
  MState st = curState; uint16_t d = st == ONLINE ? GREEN : st == LAN_ONLY ? YELLOW : RED;
  cv->fillCircle(10, 9, 3, d);
  if ((now / 600) % 2 == 0) textMid(W / 2, H - 10, 1, rgb(120, 125, 170), "BOOT: scorri  -  tieni premuto: apri");
}

// ---------- meteo in sottofondo ----------
bool fetchWeather(const String &name) {
  String body; JsonDocument d;
  if (!httpGet("https://geocoding-api.open-meteo.com/v1/search?count=1&language=it&format=json&name=" + urlEncode(name), body) || deserializeJson(d, body) || d["results"][0]["latitude"].isNull()) return false;
  String at = "latitude=" + String(d["results"][0]["latitude"].as<float>(), 3) + "&longitude=" + String(d["results"][0]["longitude"].as<float>(), 3);
  if (!httpGet("https://api.open-meteo.com/v1/forecast?" + at + "&current=temperature_2m,weather_code,is_day&daily=temperature_2m_max,temperature_2m_min,precipitation_probability_max&timezone=auto&forecast_days=1", body) || deserializeJson(d, body) || d["current"]["temperature_2m"].isNull()) return false;
  Weather w; w.ok = true; w.temp = d["current"]["temperature_2m"]; w.code = d["current"]["weather_code"]; w.day = d["current"]["is_day"].as<int>() == 1;
  w.tmin = d["daily"]["temperature_2m_min"][0]; w.tmax = d["daily"]["temperature_2m_max"][0]; w.rain = d["daily"]["precipitation_probability_max"][0]; w.offset = d["utc_offset_seconds"];
  xSemaphoreTake(mux, portMAX_DELAY); if (city == name) wx = w; xSemaphoreGive(mux); return true;
}
void weatherTask(void *) {
  uint32_t next = 0;
  for (;;) { delay(1000);
    xSemaphoreTake(mux, portMAX_DELAY); if (cityChanged) { cityChanged = false; next = millis(); } String c = city; xSemaphoreGive(mux);
    if (c.isEmpty() || WiFi.status() != WL_CONNECTED || (int32_t)(millis() - next) < 0) continue;
    bool ok = fetchWeather(c); next = millis() + (ok ? 15 * 60000 : 60000);
  }
}

// ---------- Telegram ----------
constexpr int PNG_W = 160, PNG_H = 90;
size_t pngCap() { size_t rawLen = (size_t)PNG_H * (1 + PNG_W * 3); return 41 + (7 + rawLen + 4) + 4 + 12; }
void pngWrite(uint8_t *o, size_t &outLen) {
  size_t rawLen = (size_t)PNG_H * (1 + PNG_W * 3);
  auto be = [](uint8_t *d, uint32_t v) { d[0] = v >> 24; d[1] = v >> 16; d[2] = v >> 8; d[3] = v; };
  auto crc = [](const uint8_t *d, size_t n) { uint32_t c = 0xffffffff; for (size_t i = 0; i < n; i++) { c ^= d[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & (-(int)(c & 1))); } return c ^ 0xffffffff; };
  const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10}; memcpy(o, sig, 8);
  be(o + 8, 13); memcpy(o + 12, "IHDR", 4); be(o + 16, PNG_W); be(o + 20, PNG_H); o[24] = 8; o[25] = 2; o[26] = o[27] = o[28] = 0; be(o + 29, crc(o + 12, 17));
  memcpy(o + 37, "IDAT", 4);
  uint8_t *zl = o + 41; size_t zp = 0; zl[zp++] = 0x78; zl[zp++] = 0x01; zl[zp++] = 1;
  zl[zp++] = rawLen & 0xff; zl[zp++] = (rawLen >> 8) & 0xff; zl[zp++] = (~rawLen) & 0xff; zl[zp++] = ((~rawLen) >> 8) & 0xff;
  uint16_t *fb = cv->getBuffer(); uint32_t a = 1, b = 0;
  for (int y = 0; y < PNG_H; y++) { int sy = y * H / PNG_H; zl[zp++] = 0; b = (b + a) % 65521;
    for (int x = 0; x < PNG_W; x++) { uint16_t v = fb[sy * W + x * W / PNG_W];
      uint8_t r = ((v >> 11) & 31) << 3, g = ((v >> 5) & 63) << 2, bl = (v & 31) << 3;
      zl[zp++] = r; a = (a + r) % 65521; b = (b + a) % 65521; zl[zp++] = g; a = (a + g) % 65521; b = (b + a) % 65521; zl[zp++] = bl; a = (a + bl) % 65521; b = (b + a) % 65521; } }
  uint32_t ad = (b << 16) | a; zl[zp++] = ad >> 24; zl[zp++] = ad >> 16; zl[zp++] = ad >> 8; zl[zp++] = ad;
  be(o + 33, zp); be(o + 41 + zp, crc(o + 37, 4 + zp));
  size_t q = 41 + zp + 4; be(o + q, 0); memcpy(o + q + 4, "IEND", 4); be(o + q + 8, crc(o + q + 4, 4)); q += 12; outLen = q;
}
String statusText() {
  xSemaphoreTake(mux, portMAX_DELAY); MState st = curState; int ms = curMs, r = curRssi; uint32_t c = checks, o = oks, out = outages; uint32_t cd = downSince ? (millis() - downSince) / 1000 : 0; xSemaphoreGive(mux);
  const char *W3[] = {"\xF0\x9F\x9F\xA2 ONLINE", "\xF0\x9F\x9F\xA1 Solo rete locale", "\xF0\x9F\x94\xB4 OFFLINE"};
  String s = W3[st]; if (st == ONLINE) s += " \xC2\xB7 " + String(ms) + " ms";
  s += "\nSegnale Wi-Fi " + String(r) + " dBm"; float up = c ? 100.0f * o / c : 0;
  s += "\nAttivo " + String(up, 1) + "% \xC2\xB7 cadute " + String(out);
  if (cd) s += "\n\xE2\x9A\xA0\xEF\xB8\x8F adesso caduto da " + durStr(cd);
  return s;
}
void tgSend(const String &chat, const String &text) { String b; httpGet(tgApi + "/bot" + tgToken + "/sendMessage?chat_id=" + chat + "&text=" + urlEncode(text), b, 10000); }
bool tgPhoto(const String &chat) {
  String pre = "--X\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n" + chat + "\r\n--X\r\nContent-Disposition: form-data; name=\"photo\"; filename=\"schermo.png\"\r\nContent-Type: image/png\r\n\r\n";
  String post = "\r\n--X--\r\n";
  uint8_t *body = (uint8_t *)malloc(pre.length() + pngCap() + post.length()); if (!body) return false;
  memcpy(body, pre.c_str(), pre.length()); size_t n; pngWrite(body + pre.length(), n); memcpy(body + pre.length() + n, post.c_str(), post.length());
  size_t bl = pre.length() + n + post.length(); String url = tgApi + "/bot" + tgToken + "/sendPhoto";
  esp_http_client_config_t c = {}; c.url = url.c_str(); c.crt_bundle_attach = esp_crt_bundle_attach; c.timeout_ms = 25000; c.method = HTTP_METHOD_POST;
  auto h = esp_http_client_init(&c); esp_http_client_set_header(h, "Content-Type", "multipart/form-data; boundary=X"); esp_http_client_set_post_field(h, (const char *)body, bl);
  esp_err_t e = esp_http_client_perform(h); int code = esp_http_client_get_status_code(h); esp_http_client_cleanup(h); free(body);
  return e == ESP_OK && code == 200;
}
void telegramTask(void *) {
  for (;;) {
    if (tgToken.isEmpty() || WiFi.status() != WL_CONNECTED) { delay(1500); continue; }
    while (alertN > 0 && tgChat.length()) { xSemaphoreTake(mux, portMAX_DELAY); String a = alertQ[0]; for (int i = 1; i < alertN; i++) alertQ[i - 1] = alertQ[i]; alertN--; xSemaphoreGive(mux); tgSend(tgChat, a); }
    char ob[24]; snprintf(ob, sizeof ob, "%lld", (long long)tgOffset);
    String url = tgApi + "/bot" + tgToken + "/getUpdates?timeout=15&limit=4&offset=" + ob, body;
    if (!httpGet(url, body, 20000)) { delay(2000); continue; }
    JsonDocument d; if (deserializeJson(d, body)) { delay(1500); continue; }
    for (JsonObject u : d["result"].as<JsonArray>()) {
      long long id = u["update_id"] | 0LL; if (id >= tgOffset) tgOffset = id + 1;
      JsonObject m = u["message"]; if (m.isNull()) continue;
      char cb[24]; snprintf(cb, sizeof cb, "%lld", (long long)(m["chat"]["id"] | 0LL)); String chat = cb; String text = m["text"] | "";
      if (tgChat.isEmpty()) { tgChat = chat; prefs.putString("tgchat", tgChat); tgSend(chat, "Ciao! Sono la tua Sparky Station. Scrivimi /stato, /foto o /aiuto."); continue; }
      if (chat != tgChat) { tgSend(chat, "Non sei autorizzato a comandare questo dispositivo."); continue; }
      text.toLowerCase();
      if (text.startsWith("/foto")) { if (!tgPhoto(chat)) tgSend(chat, "Non riesco a inviare la foto adesso."); }
      else if (text.startsWith("/aiuto") || text.startsWith("/help")) tgSend(chat, "Comandi: /stato (i dati) \xC2\xB7 /foto (lo schermo) \xC2\xB7 /aiuto");
      else tgSend(chat, statusText());
    }
  }
}

// ---------- rete ----------
void startAp() { if (apOn) return; WiFi.mode(WIFI_AP_STA); apOn = WiFi.softAP(apName.c_str(), apPass.c_str()); dns.start(53, "*", WiFi.softAPIP()); }
void join() { WiFi.disconnect(); WiFi.begin(ssid.c_str(), pass.c_str()); net = JOINING; netReason = 0; netSince = millis(); }
void updateNet(uint32_t now) {
  if (apOn) dns.processNextRequest();
  bool up = WiFi.status() == WL_CONNECTED;
  if (net == JOINING) {
    if (up) { net = NET_ONLINE; netSince = now; joinFailed = false; MDNS.end(); if (MDNS.begin("sparky")) MDNS.addService("http", "tcp", 80); configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.google.com"); }
    else if (now - netSince > 20000) { WiFi.disconnect(); net = AP_ONLY; netSince = now; joinFailed = true; startAp(); }
  } else if (net == NET_ONLINE) {
    if (!up) join();
    else if (apOn && now - netSince > 25000) { dns.stop(); WiFi.softAPdisconnect(true); WiFi.mode(WIFI_STA); apOn = false; }
  } else if (ssid.length() && now - netSince > 30000 && WiFi.softAPgetStationNum() == 0) join();
}

// ---------- web ----------
void apiState() {
  xSemaphoreTake(mux, portMAX_DELAY);
  JsonDocument d;
  d["inmenu"] = inMenu; d["app"] = (int)curApp; d["mood"] = (int)mood; d["monsub"] = monSub; d["record"] = record;
  d["mstate"] = (int)curState; d["ms"] = curMs; d["rssi"] = curRssi;
  d["checks"] = checks; d["up"] = checks ? 100.0 * oks / checks : 0; d["outages"] = outages; d["downtotal"] = totalDown; d["longest"] = longest;
  d["avg"] = okCount ? (int)(sumMs / okCount) : 0; d["curdown"] = downSince ? (millis() - downSince) / 1000 : 0;
  JsonArray h = d["hist"].to<JsonArray>(); int from = histLen > 120 ? histLen - 120 : 0; for (int i = from; i < histLen; i++) h.add(hist[i]);
  JsonArray lg = d["log"].to<JsonArray>(); int n = min(logLen, NLOG);
  for (int i = 0; i < n; i++) { LogEntry &e = logs[(logLen - n + i + NLOG * 4) % NLOG]; JsonObject o = lg.add<JsonObject>(); o["t"] = e.when; o["d"] = e.dur; o["ty"] = e.type; }
  d["temp"] = wx.temp; d["weather"] = wx.ok; d["city"] = city;
  xSemaphoreGive(mux);
  d["bright"] = brightness; d["ssid"] = ssid; d["connected"] = net == NET_ONLINE; d["joining"] = net == JOINING; d["failed"] = joinFailed; d["why"] = reasonText(); d["ip"] = WiFi.localIP().toString();
  d["tgset"] = tgToken.length() > 0; d["tgready"] = tgChat.length() > 0;
  String out; serializeJson(d, out); server.send(200, "application/json", out);
}
void enterApp(App a) { inMenu = false; curApp = a; lastTouch = millis(); if (a == GAME) game = READY; if (a == MONITOR) monSub = 0; }
void apiCmd() {
  if (server.header("X-Sparky") != "1") { server.send(403, "text/plain", "no"); return; }
  bool reply = true;
  if (server.hasArg("app")) { int a = server.arg("app").toInt(); lastTouch = millis(); if (a < 0) inMenu = true; else if (a < N_APPS) enterApp((App)a); }
  if (server.hasArg("mood")) { setMood((Mood)constrain(server.arg("mood").toInt(), 0, N_MOODS - 1), 20000); if (!inMenu && curApp != SPARKY) enterApp(SPARKY); else if (inMenu) enterApp(SPARKY); }
  if (server.hasArg("monsub")) monSub = constrain(server.arg("monsub").toInt(), 0, 2);
  if (server.hasArg("msg")) { message = toCp437(server.arg("msg").substring(0, 240)); messageStart = millis(); }
  if (server.hasArg("jump")) { enterApp(GAME); gameTap(); }
  if (server.hasArg("bright")) { brightness = constrain(server.arg("bright").toInt(), 10, 255); ledcWrite(PIN_BL, brightness); prefs.putInt("bright", brightness); }
  if (server.hasArg("city")) { String c = server.arg("city").substring(0, 120); c.trim(); prefs.putString("city", c); xSemaphoreTake(mux, portMAX_DELAY); city = c; wx.ok = false; cityChanged = true; xSemaphoreGive(mux); }
  if (server.hasArg("reset")) { xSemaphoreTake(mux, portMAX_DELAY); checks = oks = outages = totalDown = longest = histLen = logLen = 0; sumMs = 0; okCount = 0; downSince = 0; xSemaphoreGive(mux); prefs.putUInt("nm_out", 0); prefs.putUInt("nm_dt", 0); prefs.putUInt("nm_long", 0); }
  if (server.hasArg("ssid") && server.arg("ssid").length()) { server.send(200, "text/plain", "ok"); reply = false; delay(100); ssid = server.arg("ssid"); pass = server.arg("pass"); prefs.putString("ssid", ssid); prefs.putString("pass", pass); joinFailed = false; startAp(); join(); }
  if (server.hasArg("tgtoken")) { tgToken = server.arg("tgtoken"); tgToken.trim(); tgChat = ""; tgOffset = 0; prefs.putString("tgtoken", tgToken); prefs.remove("tgchat"); }
  if (server.hasArg("tgapi")) { tgApi = server.arg("tgapi"); tgApi.trim(); prefs.putString("tgapi", tgApi); }
  if (server.hasArg("tgforget")) { tgToken = tgChat = ""; prefs.remove("tgtoken"); prefs.remove("tgchat"); }
  if (reply) server.send(200, "text/plain", "ok");
}

// ---------- comandi ----------
void openSelected() { enterApp((App)menuSel); }
void appShort() {
  if (curApp == SPARKY) { pet(); }
  else if (curApp == MONITOR) monSub = (monSub + 1) % 3;
}
void handleButton(uint32_t now) {
  static bool was = false, used = false;
  static uint32_t since = 0;
  if (now - since < 25) return;
  bool down = digitalRead(PIN_BOOT) == LOW;
  if (down && !was) { since = lastTouch = now; used = false; if (!inMenu && curApp == GAME) gameTap(); }
  if (down && !used && now - since > 700) { if (inMenu) openSelected(); else inMenu = true; used = true; lastTouch = now; }
  if (!down && was && !used) { lastTouch = now; if (inMenu) menuSel = (menuSel + 1) % N_APPS; else if (curApp != GAME) appShort(); }
  was = down;
}
void handleSerial() {
  if (!Serial.available()) return;
  int c = Serial.read(); lastTouch = millis();
  if (c == 'm') inMenu = true;
  if (c == 'o') { if (inMenu) openSelected(); else inMenu = true; }
  if (c == 'n') { if (inMenu) menuSel = (menuSel + 1) % N_APPS; else if (curApp == MONITOR) monSub = (monSub + 1) % 3; }
  if (c >= '0' && c < '0' + N_APPS) enterApp((App)(c - '0'));
  if (c == 'j') { enterApp(GAME); gameTap(); }
  if (c == 'w') { xSemaphoreTake(mux, portMAX_DELAY); static int i = 0; static const int CODES[] = {0, 3, 45, 63, 73, 95}; wx = {true, 12.8f, 4.3f, 13.0f, CODES[i++ % 6], 58, true, 3600}; if (city.isEmpty()) city = "Prova"; xSemaphoreGive(mux); }
  if (c == 'x') { testDownUntil = millis() + 20000; }
  if (c == 's') { Serial.print("FRAME"); Serial.write((uint8_t *)cv->getBuffer(), W * H * 2); Serial.flush(); }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  mux = xSemaphoreCreateMutex();
  for (int i = 0; i < NS; i++) hist[i] = -3;
  prefs.begin("sparky");
  ssid = prefs.getString("ssid", ""); pass = prefs.getString("pass", "");
  city = prefs.getString("city", ""); brightness = prefs.getInt("bright", 200);
  record = prefs.getInt("record", 0);
  outages = prefs.getUInt("nm_out", 0); totalDown = prefs.getUInt("nm_dt", 0); longest = prefs.getUInt("nm_long", 0);
  tgToken = prefs.getString("tgtoken", ""); tgChat = prefs.getString("tgchat", ""); tgApi = prefs.getString("tgapi", "https://api.telegram.org");

  ledcAttach(PIN_BL, 5000, 8); ledcWrite(PIN_BL, 0);
  SPI.begin(PIN_SCLK, -1, PIN_MOSI, PIN_CS);
  tft.init(135, 240); tft.setSPISpeed(40000000); tft.setRotation(1); tft.fillScreen(0);
  cv = new GFXcanvas16(W, H);
  if (!cv->getBuffer()) { Serial.println("ERRORE: memoria insufficiente"); while (true) delay(1000); }
  cv->cp437(true); cv->setTextWrap(false); ledcWrite(PIN_BL, brightness);

  WiFi.persistent(false); WiFi.onEvent(onWifi); WiFi.setHostname("sparky"); WiFi.setAutoReconnect(true); WiFi.mode(WIFI_AP_STA);
  randomSeed(esp_random());
  apPass = prefs.getString("appass", "");
  if (apPass.length() != 8) { static const char A[] = "abcdefghjkmnpqrstuvwxyz23456789"; apPass = ""; for (int i = 0; i < 8; i++) apPass += A[esp_random() % (sizeof A - 1)]; prefs.putString("appass", apPass); }
  char id[16]; snprintf(id, sizeof id, "Sparky-%04X", (unsigned)(ESP.getEfuseMac() >> 32) & 0xFFFF); apName = id;
  for (auto &s : stars) s = {(int16_t)random(W), (int16_t)random(H), random(628) / 100.0f, random(5, 30) / 10.0f};

  if (ssid.length()) { WiFi.mode(WIFI_STA); join(); }
  else { startAp(); inMenu = false; curApp = WIFI; }

  static const char *KEYS[] = {"X-Sparky"};
  server.collectHeaders(KEYS, 1);
  server.on("/", HTTP_GET, [] { server.send_P(200, "text/html; charset=utf-8", PAGE); });
  server.on("/api/state", HTTP_GET, apiState);
  server.on("/api/cmd", HTTP_POST, apiCmd);
  server.onNotFound([] { if (apOn) { server.sendHeader("Location", "http://192.168.4.1/"); server.send(302, "text/plain", ""); } else server.send(404, "text/plain", "non trovato"); });
  server.begin();
  xTaskCreatePinnedToCore(weatherTask, "meteo", 10240, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(probeTask, "probe", 8192, nullptr, 1, nullptr, 1);
  xTaskCreatePinnedToCore(telegramTask, "tg", 16384, nullptr, 1, nullptr, 0);
  setMood(FELICE, 8000);
  Serial.println("Sparky Station avviata");
}

void loop() {
  static uint32_t frames = 0, lastReport = 0, last = millis();
  uint32_t now = millis();
  float dt = min(0.05f, (now - last) / 1000.0f), t = now / 1000.0f; last = now;
  handleButton(now); handleSerial(); updateNet(now); server.handleClient();
  now = millis();

  if ((int32_t)(now - moodUntil) > 0) setMood(mood == FELICE ? (Mood)random(1, N_MOODS) : FELICE, random(5000, 9000));
  if (!inMenu && curApp != GAME && now - lastTouch > 120000) inMenu = true;  // torna al menu da solo

  float open = updateEyes(now);
  if (inMenu) drawMenu(now, t);
  else switch (curApp) {
    case CLOCK: screenClock(now, t, open); break;
    case WEATHER: screenWeather(t, open); break;
    case GAME: screenGame(now, t, dt, open); break;
    case MONITOR: (monSub == 1 ? screenMonitorLog(t) : monSub == 2 ? screenMonitorStats(t) : screenMonitorLive(now, t, open)); break;
    case WIFI: screenNet(t); break;
    default: screenSparky(now, t, open);
  }
  if (!inMenu && curApp != GAME && curApp != WIFI) drawMessage(now);
  tft.drawRGBBitmap(0, 0, cv->getBuffer(), W, H);

  frames++;
  if (now - lastReport >= 10000) { Serial.printf("fps %.1f heap %u\n", frames * 1000.0f / (now - lastReport), ESP.getFreeHeap()); frames = 0; lastReport = now; }
  uint32_t spent = millis() - last;
  if (spent < 28) delay(28 - spent);
}

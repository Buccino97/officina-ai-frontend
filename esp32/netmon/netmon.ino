// Monitor Internet per ideaspark ESP32 con LCD ST7789 1.14" (135x240)
// Controlla ogni pochi secondi se Internet risponde, misura il ritardo,
// registra le cadute (orario e durata) e mostra tutto con un grafico.
// Sparky fa da mascotte: sereno quando va, preoccupato quando cade.
// Riusa la rete Wi-Fi gia' salvata con lo sketch Sparky.
//
// Tasto BOOT: pressione breve = schermata successiva.
// Prove via USB: n schermata, o caduta finta 20s, r azzera, s schermo, d info.
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <ArduinoJson.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <SPI.h>
#include <WebServer.h>
#include <WiFi.h>
#include <qrcode.h>
#include <time.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include "page.h"

constexpr int PIN_MOSI = 23, PIN_SCLK = 18, PIN_CS = 15, PIN_DC = 2, PIN_RST = 4, PIN_BL = 32;
constexpr int PIN_BOOT = 0;
constexpr int W = 240, H = 135;
constexpr uint32_t PERIOD = 5000;  // un controllo ogni 5 secondi
constexpr int NS = 232;            // campioni mostrati nel grafico (~19 min)
constexpr int NLOG = 20;           // cadute tenute nel registro

enum State { ONLINE, LAN_ONLY, OFFLINE };
enum Screen { MONITOR, LOG, STATS, RETE, N_SCREENS };
enum Net { AP_ONLY, JOINING, NET_ONLINE };

Adafruit_ST7789 tft(&SPI, PIN_CS, PIN_DC, PIN_RST);
GFXcanvas16 *cv;
Preferences prefs;
WebServer server(80);
DNSServer dns;

constexpr uint16_t rgb(int r, int g, int b) { return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3); }
const uint16_t PINK = rgb(255, 90, 140), WHITE = 0xFFFF, NIGHT = rgb(12, 12, 40), SOFT = rgb(150, 155, 200);
const uint16_t GREEN = rgb(84, 227, 155), YELLOW = rgb(255, 206, 77), RED = rgb(255, 90, 122), ORANGE = rgb(255, 157, 90);
const uint16_t CYAN = rgb(70, 230, 255);

// ---------- dati condivisi col task che misura (protetti dal mutex) ----------
SemaphoreHandle_t mux;
struct LogEntry { uint32_t when; uint32_t dur; uint8_t type; };  // type: 1 internet, 2 wifi
int16_t hist[NS];        // >=0 ritardo ms; -1 internet assente; -2 wifi assente; -3 nessun dato
int histLen = 0;
State curState = OFFLINE;
int curMs = 0, curRssi = 0;
uint32_t checks = 0, oks = 0, outages = 0, totalDown = 0, longest = 0;
uint64_t sumMs = 0; int okCount = 0;
uint32_t downSince = 0, downEpoch = 0; uint8_t downType = 0;
uint32_t startedEpoch = 0;
LogEntry logs[NLOG]; int logLen = 0;
uint32_t testDownUntil = 0;  // caduta finta per le prove

// ---------- stato rete ----------
enum Net net = AP_ONLY;
String apName, apPass, ssid, pass;
uint32_t netSince = 0;
bool apOn = false, joinFailed = false;
volatile int netReason = 0;

// ---------- Telegram (accesso da fuori casa) ----------
String tgToken, tgChat, tgApi = "https://api.telegram.org";
int64_t tgOffset = 0;
String alertQ[6]; int alertN = 0;
void pushAlert(const String &s) { if (alertN < 6) alertQ[alertN++] = s; }

// ---------- schermo ----------
Screen screen = MONITOR;
uint32_t screenSince = 0, lastTouch = 0;
int brightness = 200;
struct Star { int16_t x, y; float phase, speed; } stars[36];
uint32_t nextBlink = 2000, blinkStart = 0;

void setScreen(Screen s) { screen = s; screenSince = millis(); }
bool timeOk() { return time(nullptr) > 1700000000; }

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
    {0xE0,0x85},{0xE8,0x8A},{0xE9,0x82},{0xEC,0x8D},{0xF2,0x95},{0xF9,0x97},{0xE7,0x87},
    {0xF9,0x97},{0xB0,0xF8},{0x2019,'\''},{0x2764,3}};
  String out;
  for (size_t i = 0; i < in.length();) {
    uint8_t b = in[i++];
    if (b < 0x80) { if (b >= 32) out += (char)b; continue; }
    int extra = b >= 0xF0 ? 3 : b >= 0xE0 ? 2 : b >= 0xC0 ? 1 : 0;
    uint32_t u = extra == 3 ? b & 7 : extra == 2 ? b & 15 : b & 31;
    for (int k = 0; k < extra && i < in.length(); k++) u = (u << 6) | (in[i++] & 63);
    char c = '?';
    for (auto &m : MAP) if (m.u == u) c = (char)m.c;
    out += c;
  }
  return out;
}
void textAt(int x, int y, int s, uint16_t c, const String &t) {
  cv->setTextSize(s); cv->setTextColor(c); cv->setCursor(x, y); cv->print(t);
}
void textMid(int cx, int y, int s, uint16_t c, const String &t) {
  textAt(cx - (int)t.length() * 3 * s, y, s, c, t);
}
String durStr(uint32_t s) {
  char b[16];
  if (s < 60) snprintf(b, sizeof b, "%us", s);
  else if (s < 3600) snprintf(b, sizeof b, "%um%02us", s / 60, s % 60);
  else snprintf(b, sizeof b, "%uh%02um", s / 3600, s % 3600 / 60);
  return b;
}

// ---------- misura ----------
bool tcpPing(IPAddress ip, uint16_t port, uint32_t to, uint32_t &ms) {
  WiFiClient c;
  uint32_t t = millis();
  bool ok = c.connect(ip, port, to);
  ms = millis() - t;
  c.stop();
  return ok;
}

void pushSample(int16_t v) {
  if (histLen < NS) hist[histLen++] = v;
  else { memmove(hist, hist + 1, (NS - 1) * sizeof(int16_t)); hist[NS - 1] = v; }
}

void probeTask(void *) {
  for (;;) {
    State st; int16_t sample; int ms = 0;
    bool fake = (int32_t)(millis() - testDownUntil) < 0;
    if (WiFi.status() != WL_CONNECTED) { st = OFFLINE; sample = -2; }
    else {
      uint32_t t;
      if (!fake && (tcpPing(IPAddress(1, 1, 1, 1), 443, 3000, t) || tcpPing(IPAddress(8, 8, 8, 8), 53, 3000, t))) {
        st = ONLINE; ms = t; sample = min<uint32_t>(t, 9999);
      } else { st = LAN_ONLY; sample = -1; }
    }
    int rssi = WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0;

    xSemaphoreTake(mux, portMAX_DELAY);
    curState = st; curMs = ms; curRssi = rssi;
    checks++;
    if (st == ONLINE) { oks++; sumMs += ms; okCount++; }
    bool down = st != ONLINE;
    if (down && downSince == 0) { downSince = millis(); downEpoch = timeOk() ? time(nullptr) : 0; downType = st == OFFLINE ? 2 : 1; }
    if (!down && downSince) {
      uint32_t d = (millis() - downSince) / 1000;
      logs[logLen % NLOG] = {downEpoch, d, downType};
      logLen++;
      outages++; totalDown += d; if (d > longest) longest = d;
      prefs.putUInt("nm_out", outages); prefs.putUInt("nm_dt", totalDown); prefs.putUInt("nm_long", longest);
      char hm[8] = "--:--";
      if (downEpoch) { time_t w = downEpoch; tm tv; localtime_r(&w, &tv); snprintf(hm, sizeof hm, "%02d:%02d", tv.tm_hour, tv.tm_min); }
      pushAlert(String(downType == 2 ? "\xE2\x9C\x85 Wi-Fi tornato" : "\xE2\x9C\x85 Internet tornato") + ": era caduto alle " + hm + ", durata " + durStr(d));
      downSince = 0;
    }
    pushSample(sample);
    xSemaphoreGive(mux);

    Serial.printf("stato %d ritardo %d ms rssi %d\n", st, ms, rssi);
    delay(PERIOD);
  }
}

// ---------- mascotte ----------
void drawSky(float t) {
  for (int y = 0; y < H; y++) { float k = (float)y / H; cv->drawFastHLine(0, y, W, rgb(8 + 20 * k, 8 + 8 * k, 30 + 36 * k)); }
  for (auto &s : stars) {
    int b = 120 + 110 * sinf(t * s.speed + s.phase);
    cv->drawPixel(s.x, s.y, rgb(b, b, min(255, b + 30)));
  }
}
void mascot(int cx, int cy, float k, State st, float t, bool blink) {
  uint16_t eye = st == ONLINE ? CYAN : st == LAN_ONLY ? YELLOW : RED;
  int ew = 16 * k, eh = blink ? 3 : (st == OFFLINE ? 20 : 16) * k;
  for (int s = -1; s <= 1; s += 2) {
    int ex = cx + s * 17 * k;
    cv->fillRoundRect(ex - ew / 2, cy - eh / 2, ew, eh, min(6, eh / 2), eye);
    if (!blink && eh > 10) { cv->fillCircle(ex, cy + (st == OFFLINE ? 3 * k : 0), 4 * k, NIGHT); cv->fillCircle(ex + 2 * k, cy - 2 * k, 1.5 * k, WHITE); }
  }
  cv->fillRoundRect(cx - 28 * k, cy + 14 * k, 8 * k, 4, 2, PINK);
  cv->fillRoundRect(cx + 20 * k, cy + 14 * k, 8 * k, 4, 2, PINK);
  int my = cy + 20 * k;
  if (st == ONLINE) for (int x = -8; x <= 8; x++) cv->fillCircle(cx + x * k, my + (4 - x * x / 16.0f) * k, 1.5 * k, WHITE);  // sorriso
  else if (st == LAN_ONLY) cv->fillRoundRect(cx - 8 * k, my, 16 * k, 3, 1, WHITE);  // neutro
  else { for (int x = -8; x <= 8; x++) cv->fillCircle(cx + x * k, my + (x * x / 16.0f) * k, 1.5 * k, WHITE); }  // triste
}

// ---------- schermate ----------
void header(const char *title, State st) {
  const char *W3[] = {"ONLINE", "SOLO LAN", "OFFLINE"};
  uint16_t c = st == ONLINE ? GREEN : st == LAN_ONLY ? YELLOW : RED;
  cv->fillRoundRect(2, 2, W - 4, 20, 5, rgb(20, 20, 50));
  textAt(8, 7, 1, SOFT, title);
  cv->fillRoundRect(W - 78, 4, 74, 16, 4, c);
  textMid(W - 41, 8, 1, NIGHT, W3[st]);
}

void drawGraph(int x0, int y0, int w, int h, int16_t *hv, int n) {
  cv->fillRoundRect(x0, y0, w, h, 4, rgb(16, 16, 42));
  int mx = 60;
  for (int i = 0; i < n; i++) if (hv[i] > mx) mx = hv[i];
  mx = ((mx + 19) / 20) * 20;
  for (int i = 1; i < 4; i++) cv->drawFastHLine(x0, y0 + h * i / 4, w, rgb(32, 32, 66));
  float bw = (float)(w - 2) / NS;
  for (int i = 0; i < n; i++) {
    int v = hv[i];
    int bx = x0 + 1 + i * bw, ww = max(1, (int)bw);
    if (v == -2) cv->fillRect(bx, y0 + 1, ww, h - 2, RED);
    else if (v == -1) cv->fillRect(bx, y0 + 1, ww, h - 2, YELLOW);
    else if (v >= 0) {
      int bh = max(1, (int)((float)v / mx * (h - 2)));
      cv->fillRect(bx, y0 + h - 1 - bh, ww, bh, v < 80 ? GREEN : v < 200 ? YELLOW : ORANGE);
    }
  }
  textAt(x0 + 3, y0 + 2, 1, SOFT, String(mx) + "ms");
  return;
}

void screenMonitor(uint32_t now, float t, bool blink) {
  xSemaphoreTake(mux, portMAX_DELAY);
  State st = curState; int ms = curMs, rssi = curRssi;
  uint32_t cd = downSince ? (now - downSince) / 1000 : 0;
  int16_t hv[NS]; int n = histLen; memcpy(hv, hist, n * sizeof(int16_t));
  xSemaphoreGive(mux);

  drawSky(t);
  header("Internet", st);
  mascot(34, 54, 1.0f, st, t, blink);
  int x = 72;
  if (st == ONLINE) { textAt(x, 28, 4, WHITE, String(ms)); textAt(x + (ms < 10 ? 24 : ms < 100 ? 48 : 72), 40, 2, SOFT, "ms"); }
  else { textAt(x, 30, 3, st == LAN_ONLY ? YELLOW : RED, st == LAN_ONLY ? "no web" : "no wifi"); }
  textAt(x, 64, 1, SOFT, "segnale " + String(rssi) + " dBm");
  if (cd) textAt(x, 76, 1, RED, "caduto da " + durStr(cd));
  else textAt(x, 76, 1, GREEN, "connessione ok");
  drawGraph(2, 92, W - 4, 41, hv, n);
}

void screenStats(float t) {
  xSemaphoreTake(mux, portMAX_DELAY);
  uint32_t c = checks, o = oks, out = outages, dt = totalDown, lg = longest, st0 = startedEpoch;
  int avg = okCount ? sumMs / okCount : 0;
  State st = curState;
  xSemaphoreGive(mux);
  drawSky(t);
  header("Statistiche", st);
  float up = c ? 100.0f * o / c : 0;
  textAt(8, 30, 2, up > 99 ? GREEN : up > 95 ? YELLOW : RED, "attivo " + String(up, 1) + "%");
  textAt(8, 54, 1, SOFT, "controlli: " + String(c));
  textAt(8, 68, 1, SOFT, "cadute: " + String(out));
  textAt(8, 82, 1, SOFT, "offline totale: " + durStr(dt));
  textAt(8, 96, 1, SOFT, "piu' lunga: " + durStr(lg));
  textAt(8, 110, 1, SOFT, "ritardo medio: " + String(avg) + " ms");
  textAt(8, 122, 1, rgb(90, 95, 140), "dall'accensione");
}

void screenLog(float t) {
  xSemaphoreTake(mux, portMAX_DELAY);
  State st = curState;
  int n = min(logLen, NLOG), base = logLen;
  LogEntry e[NLOG]; for (int i = 0; i < n; i++) e[i] = logs[(base - 1 - i + NLOG * 4) % NLOG];
  xSemaphoreGive(mux);
  drawSky(t);
  header("Registro cadute", st);
  if (!n) { textMid(W / 2, 60, 2, GREEN, "Nessuna caduta"); textMid(W / 2, 84, 1, SOFT, "tutto bene finora"); return; }
  for (int i = 0; i < n && i < 7; i++) {
    int y = 28 + i * 15;
    char hhmm[8] = "--:--";
    if (e[i].when) { time_t w = e[i].when; tm tmv; localtime_r(&w, &tmv); snprintf(hhmm, sizeof hhmm, "%02d:%02d", tmv.tm_hour, tmv.tm_min); }
    textAt(8, y, 1, e[i].type == 2 ? RED : YELLOW, (e[i].type == 2 ? "wifi " : "web  ") + String(hhmm));
    textAt(150, y, 1, SOFT, "durata " + durStr(e[i].dur));
  }
}

// ---------- schermata Wi-Fi con QR ----------
int qrX, qrY, qrBox;
void paintQr(esp_qrcode_handle_t q) {
  int n = esp_qrcode_get_size(q), k = qrBox / (n + 4), off = (qrBox - n * k) / 2;
  cv->fillRoundRect(qrX, qrY, qrBox, qrBox, 5, WHITE);
  for (int y = 0; y < n; y++) for (int x = 0; x < n; x++)
    if (esp_qrcode_get_module(q, x, y)) cv->fillRect(qrX + off + x * k, qrY + off + y * k, k, k, 0);
}
void screenNet(float t) {
  drawSky(t);
  header("Wi-Fi", curState);
  String data = net == NET_ONLINE ? "http://" + WiFi.localIP().toString() : "WIFI:T:WPA;S:" + apName + ";P:" + apPass + ";;";
  qrX = 6; qrY = 26; qrBox = 101;
  esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
  cfg.display_func = paintQr; cfg.max_qrcode_version = 6; cfg.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
  esp_qrcode_generate(&cfg, data.c_str());
  int x = 118;
  if (net == NET_ONLINE) {
    textAt(x, 30, 2, GREEN, "Online!");
    textAt(x, 54, 1, WHITE, "Dal telefono:");
    textAt(x, 70, 1, YELLOW, "netmon.local");
    textAt(x, 84, 1, YELLOW, WiFi.localIP().toString());
  } else {
    textAt(x, 28, 1, WHITE, "1. Inquadra il QR");
    textAt(x, 42, 1, YELLOW, apName);
    textAt(x, 54, 2, YELLOW, apPass);
    textAt(x, 78, 1, WHITE, "2. Apri nel browser");
    textAt(x, 90, 1, YELLOW, "192.168.4.1");
    if (joinFailed) textAt(x, 110, 1, RED, reasonText());
  }
}

// ---------- Telegram: funzioni ----------
String urlEncode(const String &s) {
  String o; char b[4];
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (isalnum(c) || c == '-' || c == '_' || c == '.') o += (char)c;
    else { snprintf(b, sizeof b, "%%%02X", c); o += b; }
  }
  return o;
}
bool httpGet(const String &url, String &out, int toMs = 15000) {
  esp_http_client_config_t c = {};
  c.url = url.c_str(); c.crt_bundle_attach = esp_crt_bundle_attach; c.timeout_ms = toMs;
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
String statusText() {
  xSemaphoreTake(mux, portMAX_DELAY);
  State st = curState; int ms = curMs, r = curRssi; uint32_t c = checks, o = oks, out = outages;
  uint32_t cd = downSince ? (millis() - downSince) / 1000 : 0;
  xSemaphoreGive(mux);
  const char *W3[] = {"\xF0\x9F\x9F\xA2 ONLINE", "\xF0\x9F\x9F\xA1 Solo rete locale", "\xF0\x9F\x94\xB4 OFFLINE"};
  String s = W3[st];
  if (st == ONLINE) s += " \xC2\xB7 " + String(ms) + " ms di ritardo";
  s += "\nSegnale Wi-Fi " + String(r) + " dBm";
  float up = c ? 100.0f * o / c : 0;
  s += "\nAttivo " + String(up, 1) + "% \xC2\xB7 cadute " + String(out);
  if (cd) s += "\n\xE2\x9A\xA0\xEF\xB8\x8F adesso caduto da " + durStr(cd);
  return s;
}
// genera un PNG (160x90) del display in UN SOLO buffer (niente frammentazione)
constexpr int PNG_W = 160, PNG_H = 90;
size_t pngCap() { size_t rawLen = (size_t)PNG_H * (1 + PNG_W * 3); return 41 + (7 + rawLen + 4) + 4 + 12; }
void pngWrite(uint8_t *o, size_t &outLen) {
  size_t rawLen = (size_t)PNG_H * (1 + PNG_W * 3);
  auto be = [](uint8_t *d, uint32_t v) { d[0] = v >> 24; d[1] = v >> 16; d[2] = v >> 8; d[3] = v; };
  auto crc = [](const uint8_t *d, size_t n) { uint32_t c = 0xffffffff; for (size_t i = 0; i < n; i++) { c ^= d[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320 & (-(int)(c & 1))); } return c ^ 0xffffffff; };
  const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10}; memcpy(o, sig, 8);
  be(o + 8, 13); memcpy(o + 12, "IHDR", 4);
  be(o + 16, PNG_W); be(o + 20, PNG_H); o[24] = 8; o[25] = 2; o[26] = o[27] = o[28] = 0;
  be(o + 29, crc(o + 12, 17));
  memcpy(o + 37, "IDAT", 4);
  uint8_t *zl = o + 41; size_t zp = 0;
  zl[zp++] = 0x78; zl[zp++] = 0x01; zl[zp++] = 1;  // zlib, unico blocco "stored"
  zl[zp++] = rawLen & 0xff; zl[zp++] = (rawLen >> 8) & 0xff; zl[zp++] = (~rawLen) & 0xff; zl[zp++] = ((~rawLen) >> 8) & 0xff;
  uint16_t *fb = cv->getBuffer(); uint32_t a = 1, b = 0;
  for (int y = 0; y < PNG_H; y++) {
    int sy = y * H / PNG_H;
    zl[zp++] = 0; b = (b + a) % 65521;  // byte di filtro 0
    for (int x = 0; x < PNG_W; x++) {
      uint16_t v = fb[sy * W + x * W / PNG_W];
      uint8_t r = ((v >> 11) & 31) << 3, g = ((v >> 5) & 63) << 2, bl = (v & 31) << 3;
      zl[zp++] = r; a = (a + r) % 65521; b = (b + a) % 65521;
      zl[zp++] = g; a = (a + g) % 65521; b = (b + a) % 65521;
      zl[zp++] = bl; a = (a + bl) % 65521; b = (b + a) % 65521;
    }
  }
  uint32_t ad = (b << 16) | a; zl[zp++] = ad >> 24; zl[zp++] = ad >> 16; zl[zp++] = ad >> 8; zl[zp++] = ad;
  be(o + 33, zp);
  be(o + 41 + zp, crc(o + 37, 4 + zp));
  size_t q = 41 + zp + 4;
  be(o + q, 0); memcpy(o + q + 4, "IEND", 4); be(o + q + 8, crc(o + q + 4, 4)); q += 12;
  outLen = q;
}
uint8_t *makePng(size_t &outLen) { uint8_t *o = (uint8_t *)malloc(pngCap()); if (!o) return nullptr; pngWrite(o, outLen); return o; }
void tgSend(const String &chat, const String &text) {
  String b; httpGet(tgApi + "/bot" + tgToken + "/sendMessage?chat_id=" + chat + "&text=" + urlEncode(text), b, 10000);
}
bool tgPhoto(const String &chat) {
  String pre = "--X\r\nContent-Disposition: form-data; name=\"chat_id\"\r\n\r\n" + chat +
               "\r\n--X\r\nContent-Disposition: form-data; name=\"photo\"; filename=\"schermo.png\"\r\nContent-Type: image/png\r\n\r\n";
  String post = "\r\n--X--\r\n";
  uint8_t *body = (uint8_t *)malloc(pre.length() + pngCap() + post.length()); if (!body) return false;
  memcpy(body, pre.c_str(), pre.length());
  size_t n; pngWrite(body + pre.length(), n);
  memcpy(body + pre.length() + n, post.c_str(), post.length());
  size_t bl = pre.length() + n + post.length();
  String url = tgApi + "/bot" + tgToken + "/sendPhoto";
  esp_http_client_config_t c = {}; c.url = url.c_str(); c.crt_bundle_attach = esp_crt_bundle_attach; c.timeout_ms = 25000; c.method = HTTP_METHOD_POST;
  auto h = esp_http_client_init(&c);
  esp_http_client_set_header(h, "Content-Type", "multipart/form-data; boundary=X");
  esp_http_client_set_post_field(h, (const char *)body, bl);
  esp_err_t e = esp_http_client_perform(h); int code = esp_http_client_get_status_code(h);
  esp_http_client_cleanup(h); free(body);
  return e == ESP_OK && code == 200;
}
void telegramTask(void *) {
  for (;;) {
    if (tgToken.isEmpty() || WiFi.status() != WL_CONNECTED) { delay(1500); continue; }
    while (alertN > 0 && tgChat.length()) {
      xSemaphoreTake(mux, portMAX_DELAY);
      String a = alertQ[0]; for (int i = 1; i < alertN; i++) alertQ[i - 1] = alertQ[i]; alertN--;
      xSemaphoreGive(mux);
      tgSend(tgChat, a);
    }
    char ob[24]; snprintf(ob, sizeof ob, "%lld", (long long)tgOffset);
    String url = tgApi + "/bot" + tgToken + "/getUpdates?timeout=15&limit=4&offset=" + ob, body;
    if (!httpGet(url, body, 20000)) { delay(2000); continue; }
    JsonDocument d;
    if (deserializeJson(d, body)) { delay(1500); continue; }
    for (JsonObject u : d["result"].as<JsonArray>()) {
      long long id = u["update_id"] | 0LL; if (id >= tgOffset) tgOffset = id + 1;
      JsonObject m = u["message"]; if (m.isNull()) continue;
      char cb[24]; snprintf(cb, sizeof cb, "%lld", (long long)(m["chat"]["id"] | 0LL)); String chat = cb;
      String text = m["text"] | "";
      if (tgChat.isEmpty()) { tgChat = chat; prefs.putString("tgchat", tgChat); tgSend(chat, "Ciao! Sono il tuo Monitor Internet. Scrivimi /stato, /foto o /aiuto."); continue; }
      if (chat != tgChat) { tgSend(chat, "Non sei autorizzato a comandare questo dispositivo."); continue; }
      text.toLowerCase();
      if (text.startsWith("/foto")) { if (!tgPhoto(chat)) tgSend(chat, "Non riesco a inviare la foto adesso."); }
      else if (text.startsWith("/aiuto") || text.startsWith("/help")) tgSend(chat, "Comandi: /stato (i dati) \xC2\xB7 /foto (lo schermo) \xC2\xB7 /aiuto");
      else tgSend(chat, statusText());
    }
  }
}

// ---------- rete (come nello sketch Sparky) ----------
void startAp() {
  if (apOn) return;
  WiFi.mode(WIFI_AP_STA);
  apOn = WiFi.softAP(apName.c_str(), apPass.c_str());
  dns.start(53, "*", WiFi.softAPIP());
}
void join() {
  WiFi.disconnect();
  WiFi.begin(ssid.c_str(), pass.c_str());
  net = JOINING; netReason = 0; netSince = millis();
}
void updateNet(uint32_t now) {
  if (apOn) dns.processNextRequest();
  bool up = WiFi.status() == WL_CONNECTED;
  if (net == JOINING) {
    if (up) {
      net = NET_ONLINE; netSince = now; joinFailed = false;
      MDNS.end(); if (MDNS.begin("netmon")) MDNS.addService("http", "tcp", 80);
      configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.google.com");
      if (!startedEpoch && timeOk()) startedEpoch = time(nullptr);
      Serial.printf("online: %s\n", WiFi.localIP().toString().c_str());
    } else if (now - netSince > 20000) {
      WiFi.disconnect(); net = AP_ONLY; netSince = now; joinFailed = true; startAp();
    }
  } else if (net == NET_ONLINE) {
    if (!up) join();
    else if (apOn && now - netSince > 25000) { dns.stop(); WiFi.softAPdisconnect(true); WiFi.mode(WIFI_STA); apOn = false; }
  } else if (ssid.length() && now - netSince > 30000 && WiFi.softAPgetStationNum() == 0) {
    join();
  }
}

// ---------- web ----------
void apiState() {
  xSemaphoreTake(mux, portMAX_DELAY);
  JsonDocument d;
  d["state"] = (int)curState; d["ms"] = curMs; d["rssi"] = curRssi; d["period"] = PERIOD / 1000;
  d["checks"] = checks; d["up"] = checks ? 100.0 * oks / checks : 0;
  d["outages"] = outages; d["downtotal"] = totalDown; d["longest"] = longest;
  d["avg"] = okCount ? (int)(sumMs / okCount) : 0;
  d["curdown"] = downSince ? (millis() - downSince) / 1000 : 0;
  d["screen"] = (int)screen;
  JsonArray h = d["hist"].to<JsonArray>();
  int from = histLen > 120 ? histLen - 120 : 0;  // al telefono mando al piu' 120 punti
  for (int i = from; i < histLen; i++) h.add(hist[i]);
  JsonArray lg = d["log"].to<JsonArray>();
  int n = min(logLen, NLOG);
  for (int i = 0; i < n; i++) { LogEntry &e = logs[(logLen - n + i + NLOG * 4) % NLOG]; JsonObject o = lg.add<JsonObject>(); o["t"] = e.when; o["d"] = e.dur; o["ty"] = e.type; }
  xSemaphoreGive(mux);
  d["ssid"] = ssid; d["connected"] = net == NET_ONLINE; d["joining"] = net == JOINING;
  d["failed"] = joinFailed; d["why"] = reasonText(); d["ip"] = WiFi.localIP().toString();
  d["tgset"] = tgToken.length() > 0; d["tgready"] = tgChat.length() > 0;
  String out; serializeJson(d, out);
  server.send(200, "application/json", out);
}
void apiCmd() {
  if (server.header("X-Sparky") != "1") { server.send(403, "text/plain", "no"); return; }
  bool reply = true;
  if (server.hasArg("screen")) { setScreen((Screen)constrain(server.arg("screen").toInt(), 0, N_SCREENS - 1)); lastTouch = millis(); }
  if (server.hasArg("reset")) {
    xSemaphoreTake(mux, portMAX_DELAY);
    checks = oks = outages = totalDown = longest = 0; sumMs = 0; okCount = 0; histLen = 0; logLen = 0; downSince = 0;
    startedEpoch = timeOk() ? time(nullptr) : 0;
    xSemaphoreGive(mux);
    prefs.putUInt("nm_out", 0); prefs.putUInt("nm_dt", 0); prefs.putUInt("nm_long", 0);
  }
  if (server.hasArg("ssid") && server.arg("ssid").length()) {
    server.send(200, "text/plain", "ok"); reply = false; delay(100);
    ssid = server.arg("ssid"); pass = server.arg("pass");
    prefs.putString("ssid", ssid); prefs.putString("pass", pass);
    joinFailed = false; startAp(); join(); setScreen(RETE);
  }
  if (server.hasArg("tgtoken")) {
    tgToken = server.arg("tgtoken"); tgToken.trim();
    tgChat = ""; tgOffset = 0;
    prefs.putString("tgtoken", tgToken); prefs.remove("tgchat");
  }
  if (server.hasArg("tgapi")) { tgApi = server.arg("tgapi"); tgApi.trim(); prefs.putString("tgapi", tgApi); }
  if (server.hasArg("tgforget")) { tgToken = tgChat = ""; prefs.remove("tgtoken"); prefs.remove("tgchat"); }
  if (reply) server.send(200, "text/plain", "ok");
}

// ---------- comandi ----------
void nextScreen() { setScreen((Screen)((screen + 1) % N_SCREENS)); }
void handleButton(uint32_t now) {
  static bool was = false, used = false;
  static uint32_t since = 0;
  if (now - since < 25) return;
  bool down = digitalRead(PIN_BOOT) == LOW;
  if (down && !was) { since = lastTouch = now; used = false; }
  if (down && !used && now - since > 700) { nextScreen(); used = true; }
  if (!down && was && !used) nextScreen();
  was = down;
}
void handleSerial() {
  if (!Serial.available()) return;
  int c = Serial.read();
  lastTouch = millis();
  if (c == 'n') { nextScreen(); Serial.printf("schermata %d\n", screen); }
  if (c == 'o') { testDownUntil = millis() + 20000; Serial.println("caduta finta 20s"); }
  if (c == 'r') { xSemaphoreTake(mux, portMAX_DELAY); checks = oks = outages = totalDown = longest = histLen = logLen = 0; sumMs = 0; okCount = 0; xSemaphoreGive(mux); Serial.println("azzerato"); }
  if (c == 'd') Serial.printf("rete '%s' pass %u car, online %d\n", ssid.c_str(), pass.length(), net == NET_ONLINE);
  if (c == 's') { Serial.print("FRAME"); Serial.write((uint8_t *)cv->getBuffer(), W * H * 2); Serial.flush(); }
  if (c == 'p') { size_t n; uint8_t *png = makePng(n); if (png) { Serial.printf("PNG%u\n", (unsigned)n); Serial.write(png, n); Serial.flush(); free(png); } else Serial.println("png fallito"); }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  mux = xSemaphoreCreateMutex();
  for (int i = 0; i < NS; i++) hist[i] = -3;
  prefs.begin("sparky");  // riusa la rete salvata da Sparky
  ssid = prefs.getString("ssid", "");
  pass = prefs.getString("pass", "");
  outages = prefs.getUInt("nm_out", 0);
  totalDown = prefs.getUInt("nm_dt", 0);
  longest = prefs.getUInt("nm_long", 0);
  brightness = prefs.getInt("bright", 200);
  tgToken = prefs.getString("tgtoken", "");
  tgChat = prefs.getString("tgchat", "");
  tgApi = prefs.getString("tgapi", "https://api.telegram.org");

  ledcAttach(PIN_BL, 5000, 8);
  ledcWrite(PIN_BL, 0);
  SPI.begin(PIN_SCLK, -1, PIN_MOSI, PIN_CS);
  tft.init(135, 240);
  tft.setSPISpeed(40000000);
  tft.setRotation(1);
  tft.fillScreen(0);
  cv = new GFXcanvas16(W, H);
  if (!cv->getBuffer()) { Serial.println("ERRORE: memoria insufficiente"); while (true) delay(1000); }
  cv->cp437(true); cv->setTextWrap(false);
  ledcWrite(PIN_BL, brightness);

  WiFi.persistent(false);
  WiFi.onEvent(onWifi);
  WiFi.setHostname("netmon");
  WiFi.setAutoReconnect(true);
  WiFi.mode(WIFI_AP_STA);
  randomSeed(esp_random());
  apPass = prefs.getString("appass", "");
  if (apPass.length() != 8) {
    static const char A[] = "abcdefghjkmnpqrstuvwxyz23456789";
    apPass = ""; for (int i = 0; i < 8; i++) apPass += A[esp_random() % (sizeof A - 1)];
    prefs.putString("appass", apPass);
  }
  char id[16]; snprintf(id, sizeof id, "NetMon-%04X", (unsigned)(ESP.getEfuseMac() >> 32) & 0xFFFF);
  apName = id;
  for (auto &s : stars) s = {(int16_t)random(W), (int16_t)random(H), random(628) / 100.0f, random(5, 30) / 10.0f};

  if (ssid.length()) { WiFi.mode(WIFI_STA); join(); }
  else { startAp(); setScreen(RETE); }

  static const char *KEYS[] = {"X-Sparky"};
  server.collectHeaders(KEYS, 1);
  server.on("/", HTTP_GET, [] { server.send_P(200, "text/html; charset=utf-8", PAGE); });
  server.on("/api/state", HTTP_GET, apiState);
  server.on("/api/cmd", HTTP_POST, apiCmd);
  server.onNotFound([] {
    if (apOn) { server.sendHeader("Location", "http://192.168.4.1/"); server.send(302, "text/plain", ""); }
    else server.send(404, "text/plain", "non trovato");
  });
  server.begin();
  xTaskCreatePinnedToCore(probeTask, "probe", 8192, nullptr, 1, nullptr, 1);
  xTaskCreatePinnedToCore(telegramTask, "tg", 16384, nullptr, 1, nullptr, 0);
  Serial.println("Monitor Internet avviato");
}

void loop() {
  static uint32_t frames = 0, lastReport = 0, last = millis();
  uint32_t now = millis();
  float t = now / 1000.0f;
  handleButton(now);
  handleSerial();
  updateNet(now);
  server.handleClient();
  now = millis();

  if (now > nextBlink) { blinkStart = now; nextBlink = now + random(2200, 5200); }
  bool blink = now - blinkStart < 150;

  switch (screen) {
    case STATS: screenStats(t); break;
    case LOG: screenLog(t); break;
    case RETE: screenNet(t); break;
    default: screenMonitor(now, t, blink);
  }
  if (net != NET_ONLINE && screen != RETE && (now / 600) % 2 == 0)
    textMid(W / 2, 2, 1, YELLOW, "premi BOOT per il Wi-Fi");
  tft.drawRGBBitmap(0, 0, cv->getBuffer(), W, H);

  frames++;
  if (now - lastReport >= 10000) {
    Serial.printf("fps %.1f heap %u\n", frames * 1000.0f / (now - lastReport), ESP.getFreeHeap());
    frames = 0; lastReport = now;
  }
  uint32_t spent = millis() - last; last = millis();
  if (spent < 33) delay(33 - spent);  // ~30 fotogrammi al secondo
}

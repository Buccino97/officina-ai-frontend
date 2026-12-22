// Sparky 2.0 per ideaspark ESP32 con LCD ST7789 1.14" (135x240)
// Tasto BOOT: breve = carezza (nel gioco: salta), lungo = schermata successiva.
// Telefono: inquadra il QR nella schermata Wi-Fi, poi apri http://192.168.4.1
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
#include "page.h"

constexpr int PIN_MOSI = 23, PIN_SCLK = 18, PIN_CS = 15, PIN_DC = 2, PIN_RST = 4, PIN_BL = 32;
constexpr int PIN_BOOT = 0;
constexpr int W = 240, H = 135;

enum Mood { FELICE, CURIOSO, SORPRESO, ASSONNATO, INNAMORATO, N_MOODS };
enum Screen { FACCIA, ORA, METEO, GIOCO, RETE, N_SCREENS };
enum Sky { SERENO, NUVOLE, NEBBIA, PIOGGIA, NEVE, TEMPORALE };
enum Net { AP_ONLY, JOINING, ONLINE };
struct Weather { bool ok; float temp, tmin, tmax; int code, rain; bool day; int32_t offset; };
struct Star { int16_t x, y; float phase, speed; };
struct Heart { float x, y, vy, phase; int size; bool on; };
struct Block { float x; int w, h; };

Adafruit_ST7789 tft(&SPI, PIN_CS, PIN_DC, PIN_RST);
GFXcanvas16 *cv;
Preferences prefs;
WebServer server(80);
DNSServer dns;

constexpr uint16_t rgb(int r, int g, int b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
const uint16_t PINK = rgb(255, 90, 140), WHITE = 0xFFFF, NIGHT = rgb(12, 12, 40);
const uint16_t CYAN = rgb(70, 230, 255), YELLOW = rgb(255, 215, 80), SOFT = rgb(185, 187, 224);
const uint16_t EYE[] = {CYAN, rgb(120, 255, 170), YELLOW, rgb(150, 150, 255), PINK};

Mood mood = FELICE;
Screen screen = FACCIA;
uint32_t moodUntil = 0, screenSince = 0, lastTouch = 0;
bool autoRotate = true;
int brightness = 200;
String message;       // gia' convertito nei caratteri del display (CP437)
uint32_t messageStart = 0;

Star stars[40];
Heart hearts[14];
float gazeX = 0, gazeY = 0, targetX = 0, targetY = 0;
uint32_t nextGaze = 0, nextBlink = 2000, blinkStart = 0, nextHeart = 0;

// Rete
Net net = AP_ONLY;
String apName, apPass, ssid, pass;
uint32_t netSince = 0;
bool apOn = false, joinFailed = false;
bool saveOnSuccess = false;  // rete ricevuta via cavo: si salva solo se funziona
int homeRssi = 0;            // segnale della rete di casa all'ultimo tentativo fallito (0 = non vista)
volatile int netReason = 0;  // ultimo motivo di rifiuto dato dal Wi-Fi

// Dati condivisi con il task del meteo (protetti da mux)
SemaphoreHandle_t mux;
Weather wx = {};
String city;
bool cityChanged = false;

// ---------- utilita' ----------
void setMood(Mood m, uint32_t ms) { mood = m; moodUntil = millis() + ms; }

void setScreen(Screen s) {
  screen = s;
  screenSince = millis();
}

bool timeOk() { return time(nullptr) > 1700000000; }

Weather getWx() {
  xSemaphoreTake(mux, portMAX_DELAY);
  Weather w = wx;
  xSemaphoreGive(mux);
  return w;
}
String getCity() {
  xSemaphoreTake(mux, portMAX_DELAY);
  String c = city;
  xSemaphoreGive(mux);
  return c;
}

tm localNow() {
  Weather w = getWx();
  time_t now = time(nullptr);
  tm out;
  if (w.ok) { now += w.offset; gmtime_r(&now, &out); }  // fuso della citta' scelta
  else localtime_r(&now, &out);                         // altrimenti ora italiana
  return out;
}

// UTF-8 -> CP437, il set di caratteri del font interno
String toCp437(const String &in) {
  static const struct { uint16_t u; uint8_t c; } MAP[] = {
    {0xE0,0x85},{0xE8,0x8A},{0xE9,0x82},{0xEC,0x8D},{0xF2,0x95},{0xF9,0x97},{0xC9,0x90},
    {0xE1,0xA0},{0xED,0xA1},{0xF3,0xA2},{0xFA,0xA3},{0xF1,0xA4},{0xE7,0x87},{0xFC,0x81},
    {0xF6,0x94},{0xE4,0x84},{0xB0,0xF8},{0xA3,0x9C},{0xC0,'A'},{0xC8,'E'},{0xCC,'I'},
    {0xD2,'O'},{0xD9,'U'},{0x2019,'\''},{0x2018,'\''},{0x201C,'"'},{0x201D,'"'},{0x2764,3}};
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

void textAt(int x, int y, int size, uint16_t c, const String &s) {
  cv->setTextSize(size);
  cv->setTextColor(c);
  cv->setCursor(x, y);
  cv->print(s);
}
void textMid(int cx, int y, int size, uint16_t c, const String &s) {
  textAt(cx - (int)s.length() * 3 * size, y, size, c, s);
}

// ---------- disegno di Sparky ----------
void heart(int x, int y, int s, uint16_t c) {
  cv->fillCircle(x - s, y, s, c);
  cv->fillCircle(x + s, y, s, c);
  cv->fillTriangle(x - 2 * s, y + s / 2, x + 2 * s, y + s / 2, x, y + 3 * s, c);
  cv->fillRect(x - s / 2, y - s / 3, s | 1, s, c);
}

void addHeart(int x, int y) {
  for (auto &h : hearts)
    if (!h.on) {
      h = {(float)x, (float)y, random(8, 20) / 10.0f, random(628) / 100.0f, (int)random(3, 6), true};
      return;
    }
}

void pet() {
  setMood(INNAMORATO, 5000);
  for (int i = 0; i < 8; i++) addHeart(random(20, W - 20), random(90, H + 10));
}

void drawSky(float t) {
  for (int y = 0; y < H; y++) {
    float k = (float)y / H;
    cv->drawFastHLine(0, y, W, rgb(8 + 50 * k, 8 + 14 * k, 36 + 60 * k));
  }
  for (auto &s : stars) {
    int b = 130 + 120 * sinf(t * s.speed + s.phase);
    uint16_t c = rgb(b, b, min(255, b + 30));
    cv->drawPixel(s.x, s.y, c);
    if (b > 225) {
      cv->drawFastHLine(s.x - 1, s.y, 3, c);
      cv->drawFastVLine(s.x, s.y - 1, 3, c);
    }
  }
}

float updateEyes(uint32_t now) {  // sguardo e palpebre; restituisce l'apertura 0..1
  if (now > nextGaze) {
    targetX = random(-14, 15);
    targetY = random(-8, 9);
    nextGaze = now + random(700, 2600);
  }
  gazeX += (targetX - gazeX) * 0.18f;
  gazeY += (targetY - gazeY) * 0.18f;
  if (now > nextBlink) {
    blinkStart = now;
    nextBlink = now + (random(5) == 0 ? 320 : random(1800, 4800));
  }
  float b = (now - blinkStart) / 180.0f;
  return b < 1 ? fabsf(1 - 2 * b) : 1;
}

void drawEye(int cx, int cy, bool right, float open, float t, float k, Mood m) {
  uint16_t c = EYE[m];
  if (m == INNAMORATO) { heart(cx, cy - 9 * k, max(2.0f, (11 + 2 * sinf(t * 7)) * k), c); return; }
  if (m == ASSONNATO) open *= 0.22f;
  float h = m == SORPRESO ? 58 : (m == CURIOSO && right) ? 34 : 50;
  int w = 44 * k, hh = max(3, (int)(h * open * k));
  cv->fillRoundRect(cx - w / 2, cy - hh / 2, w, hh, min((int)(16 * k), hh / 2), c);
  if (hh > 24 * k) {
    int px = cx + gazeX * 0.5f * k, py = cy + gazeY * 0.5f * k;
    cv->fillCircle(px, py, max(2, (int)((m == SORPRESO ? 7 : 11) * k)), NIGHT);
    cv->fillCircle(px + 4 * k, py - 4 * k, max(1, (int)(3 * k)), WHITE);
  }
}

void drawFace(int cx, int cy, float k, float open, float t, Mood m) {
  drawEye(cx - 42 * k, cy, false, open, t, k, m);
  drawEye(cx + 42 * k, cy, true, open, t, k, m);
  int bw = 20 * k, bh = max(3, (int)(9 * k));
  cv->fillRoundRect(cx - 78 * k, cy + 32 * k, bw, bh, bh / 2, PINK);
  cv->fillRoundRect(cx + 58 * k, cy + 32 * k, bw, bh, bh / 2, PINK);
  int my = cy + 36 * k;
  if (m == SORPRESO) {
    cv->fillCircle(cx, my + 4 * k, 8 * k, WHITE);
    cv->fillCircle(cx, my + 4 * k, 5 * k, NIGHT);
  } else if (m == ASSONNATO) {
    cv->fillCircle(cx, my + 3 * k, max(1.0f, (4 + 2 * sinf(t * 1.6f)) * k), WHITE);
  } else if (m == CURIOSO) {
    cv->fillRoundRect(cx - 9 * k, my + 2 * k, 18 * k, max(2, (int)(4 * k)), 1, WHITE);
  } else {
    int r = 15 * k;
    for (int x = -r; x <= r; x++)
      cv->fillCircle(cx + x, my + 9 * k - x * x / (25 * k), k > 0.7f ? 2 : 1, WHITE);
  }
}

void drawHearts(uint32_t now, float t) {
  if (mood == INNAMORATO && now > nextHeart) {
    addHeart(random(15, W - 15), H + 5);
    nextHeart = now + 220;
  }
  for (auto &h : hearts)
    if (h.on) {
      h.y -= h.vy;
      heart(h.x + 5 * sinf(t * 3 + h.phase), h.y, h.size, rgb(255, 70 + h.size * 12, 130));
      if (h.y < -20) h.on = false;
    }
}

// ---------- schermate ----------
void screenFace(uint32_t now, float t, float open) {
  drawSky(t);
  float bob = sinf(t * (mood == ASSONNATO ? 1.6f : 3)) * 3;
  drawFace(W / 2 + gazeX * 0.6f, 56 + bob + gazeY * 0.4f, 1, open, t, mood);
  if (mood == ASSONNATO)
    for (int i = 0; i < 3; i++) {
      float p = fmodf(t * 0.35f + i / 3.0f, 1);
      textAt(178 + p * 30 + 4 * sinf(p * 9), 48 - p * 44, 1 + (int)(p * 2.9f),
             rgb(90 + 160 * (1 - p), 90 + 160 * (1 - p), 255), "z");
    }
  drawHearts(now, t);
}

Sky skyOf(int code) {
  if (code <= 1) return SERENO;
  if (code <= 3) return NUVOLE;
  if (code <= 48) return NEBBIA;
  if ((code >= 71 && code <= 77) || code == 85 || code == 86) return NEVE;
  if (code >= 95) return TEMPORALE;
  return PIOGGIA;
}
const char *SKY_NAMES[] = {"Sereno", "Nuvoloso", "Nebbia", "Pioggia", "Neve", "Temporale"};

void screenClock(uint32_t now, float t, float open) {
  drawSky(t);
  if (!timeOk()) {
    drawFace(W / 2, 42, 0.65f, open, t, CURIOSO);
    textMid(W / 2, 92, 2, WHITE, "Che ore sono?");
    textMid(W / 2, 116, 1, SOFT, net == ONLINE ? "Chiedo l'ora..." : "Collegami al Wi-Fi di casa");
    return;
  }
  static const char *DAYS[] = {"dom", "lun", "mar", "mer", "gio", "ven", "sab"};
  static const char *MONTHS[] = {"gennaio", "febbraio", "marzo", "aprile", "maggio", "giugno", "luglio",
                                 "agosto", "settembre", "ottobre", "novembre", "dicembre"};
  tm n = localNow();
  char b[32];
  snprintf(b, sizeof b, "%02d%c%02d", n.tm_hour, (now / 500) % 2 ? ':' : ' ', n.tm_min);
  textMid(W / 2 + 3, 10, 6, CYAN, b);
  snprintf(b, sizeof b, "%s %d %s", DAYS[n.tm_wday], n.tm_mday, MONTHS[n.tm_mon]);
  textMid(W / 2, 66, 2, WHITE, b);
  bool night = n.tm_hour >= 23 || n.tm_hour < 7;
  drawFace(52, 104, 0.45f, open, t, night ? ASSONNATO : mood);
  Weather w = getWx();
  if (w.ok) textAt(130, 98, 3, YELLOW, String((int)roundf(w.temp)) + (char)0xF8 + "C");
}

void cloud(int x, int y, uint16_t c) {
  cv->fillCircle(x - 14, y + 4, 9, c);
  cv->fillCircle(x, y - 2, 13, c);
  cv->fillCircle(x + 15, y + 3, 10, c);
  cv->fillRoundRect(x - 23, y + 3, 48, 11, 5, c);
}

void screenWeather(float t, float open) {
  drawSky(t);
  Weather w = getWx();
  if (!w.ok) {
    drawFace(W / 2, 42, 0.65f, open, t, CURIOSO);
    textMid(W / 2, 92, 2, WHITE, "Che tempo fa?");
    textMid(W / 2, 116, 1, SOFT, net != ONLINE ? "Collegami al Wi-Fi di casa"
                                 : getCity().isEmpty() ? "Scegli la citt\x85 dal telefono" : "Guardo fuori...");
    return;
  }
  Sky s = skyOf(w.code);
  const uint16_t GREY = rgb(170, 175, 205);
  int cx = 62;
  if (s == SERENO) {
    if (w.day) {
      for (int i = 0; i < 8; i++) {
        float a = i * PI / 4 + t * 0.5f;
        cv->drawLine(cx + 19 * cosf(a), 26 + 19 * sinf(a), cx + 25 * cosf(a), 26 + 25 * sinf(a), YELLOW);
      }
      cv->fillCircle(cx, 26, 15, YELLOW);
    } else {
      cv->fillCircle(cx, 26, 16, rgb(240, 235, 200));
      cv->fillCircle(cx + 8, 21, 14, rgb(17, 10, 47));
    }
  } else if (s == NEBBIA) {
    for (int i = 0; i < 4; i++)
      cv->fillRoundRect(cx - 40 + 7 * sinf(t + i), 10 + i * 10, 80, 4, 2, GREY);
  } else {
    cloud(cx - 16 + 4 * sinf(t * 0.8f), 22, GREY);
    cloud(cx + 20 + 4 * sinf(t * 0.6f + 2), 26, rgb(205, 210, 235));
  }
  Mood m = s == TEMPORALE ? SORPRESO : s == NEBBIA ? CURIOSO : w.day ? FELICE : ASSONNATO;
  drawFace(cx, 90, 0.62f, open, t, m);
  if (s == PIOGGIA || s == TEMPORALE)
    for (int i = 0; i < 16; i++) {
      int x = 6 + (i * 37) % 112, y = 42 + (int)(t * 130 + i * 41) % 92;
      cv->drawLine(x, y, x - 2, y + 6, rgb(110, 180, 255));
    }
  if (s == NEVE)
    for (int i = 0; i < 16; i++)
      cv->fillCircle(6 + (i * 37) % 112 + 3 * sinf(t * 2 + i), 42 + (int)(t * 28 + i * 41) % 92, 1 + i % 2, WHITE);
  if (s == TEMPORALE && fmodf(t, 2.4f) < 0.3f) {
    cv->fillTriangle(cx + 6, 38, cx - 5, 56, cx + 4, 54, YELLOW);
    cv->fillTriangle(cx + 9, 50, cx - 2, 53, cx - 3, 70, YELLOW);
  }
  String c = toCp437(getCity());
  if (c.length() > 17) c = c.substring(0, 16) + ".";
  textAt(126, 12, 1, SOFT, c);
  textAt(126, 28, 4, WHITE, String((int)roundf(w.temp)) + (char)0xF8);
  textAt(126, 68, 2, CYAN, SKY_NAMES[s]);
  textAt(126, 94, 1, SOFT, "min " + String((int)roundf(w.tmin)) + (char)0xF8 + "  max " + String((int)roundf(w.tmax)) + (char)0xF8);
  textAt(126, 110, 1, SOFT, "pioggia " + String(w.rain) + "%");
}

// ---------- gioco: salta gli ostacoli ----------
constexpr int GROUND = 114, PX = 38;
enum GameState { READY, PLAYING, OVER } game = READY;
Block blocks[3];
float py = 0, pv = 0, speed = 120, dist = 0;
int record = 0;
bool newRecord = false;
uint32_t overAt = 0;

float gapAhead() { return speed * random(95, 190) / 100.0f; }

void gameStart() {
  py = pv = dist = 0;
  speed = 120;
  newRecord = false;
  float x = W + 40;
  for (auto &b : blocks) { b = {x, (int)random(9, 16), (int)random(14, 28)}; x += gapAhead() + 30; }
  game = PLAYING;
}

void gameTap() {
  lastTouch = millis();
  if (game == PLAYING) { if (py <= 0) pv = 275; }
  else if (game == READY || millis() - overAt > 500) gameStart();
}

void screenGame(uint32_t now, float t, float dt, float open) {
  if (game == PLAYING) {
    speed = min(250.0f, speed + 3.5f * dt);
    dist += speed * dt;
    pv -= 800 * dt;
    py = max(0.0f, py + pv * dt);
    if (py <= 0 && pv < 0) pv = 0;
    for (auto &b : blocks) {
      b.x -= speed * dt;
      if (b.x < -20) {
        float far = 0;
        for (auto &o : blocks) far = max(far, o.x);
        b = {max((float)W, far + gapAhead()), (int)random(9, 16), (int)random(14, 28)};
      }
      if (b.x < PX + 11 && b.x + b.w > PX - 11 && py < b.h - 3) {
        game = OVER;
        overAt = now;
        int score = dist / 20;
        if (score > record) {
          record = score;
          newRecord = true;
          prefs.putInt("record", record);
        }
        Serial.printf("partita finita: %d\n", score);
      }
    }
  }
  drawSky(t);
  cv->fillRect(0, GROUND, W, H - GROUND, rgb(40, 30, 90));
  cv->drawFastHLine(0, GROUND, W, CYAN);
  for (int i = 0; i < 9; i++)
    cv->drawFastHLine(W - ((int)dist + i * 31) % (W + 20), GROUND + 6 + i % 3 * 5, 8, rgb(90, 75, 160));
  if (game != READY)
    for (auto &b : blocks) {
      cv->fillRoundRect(b.x, GROUND - b.h, b.w, b.h, 3, rgb(90, 220, 120));
      cv->drawRoundRect(b.x, GROUND - b.h, b.w, b.h, 3, rgb(30, 120, 60));
    }
  int y = GROUND - 26 - (int)py;
  cv->fillRoundRect(PX - 14, y, 28, 24, 7, rgb(48, 52, 110));
  cv->drawRoundRect(PX - 14, y, 28, 24, 7, CYAN);
  if (game == OVER) {
    textAt(PX - 9, y + 6, 1, PINK, "x");
    textAt(PX + 4, y + 6, 1, PINK, "x");
  } else {
    int eh = max(2, (int)(9 * open));
    cv->fillRoundRect(PX - 9, y + 11 - eh / 2, 7, eh, 2, CYAN);
    cv->fillRoundRect(PX + 3, y + 11 - eh / 2, 7, eh, 2, CYAN);
  }
  int step = game == PLAYING && py <= 0 ? ((now / 90) % 2) * 2 : 0;
  cv->fillRect(PX - 8, y + 24, 5, 2 - step, CYAN);
  cv->fillRect(PX + 4, y + 24, 5, step, CYAN);

  textAt(8, 6, 2, WHITE, String((int)(dist / 20)));
  String r = "record " + String(record);
  textAt(W - 8 - r.length() * 6, 8, 1, SOFT, r);
  if (game == READY) {
    textMid(W / 2, 36, 3, YELLOW, "SALTA!");
    textMid(W / 2, 66, 1, WHITE, "Premi BOOT per iniziare");
  } else if (game == OVER) {
    textMid(W / 2, 32, 3, newRecord ? YELLOW : PINK, newRecord ? "RECORD!" : "OPS!");
    textMid(W / 2, 62, 1, WHITE, "BOOT: rigioca");
    textMid(W / 2, 74, 1, SOFT, "tieni premuto: esci");
  }
}

// ---------- schermata Wi-Fi con QR ----------
int qrX, qrY, qrBox;
void paintQr(esp_qrcode_handle_t q) {
  int n = esp_qrcode_get_size(q), k = qrBox / (n + 4), off = (qrBox - n * k) / 2;
  cv->fillRoundRect(qrX, qrY, qrBox, qrBox, 5, WHITE);
  for (int y = 0; y < n; y++)
    for (int x = 0; x < n; x++)
      if (esp_qrcode_get_module(q, x, y)) cv->fillRect(qrX + off + x * k, qrY + off + y * k, k, k, 0);
}

void screenNet(float t) {
  static GFXcanvas1 *cache = nullptr;  // il QR si calcola una volta sola
  static String cached;
  drawSky(t);
  String url = "http://" + WiFi.localIP().toString();
  String data = net == ONLINE ? url : "WIFI:T:WPA;S:" + apName + ";P:" + apPass + ";;";
  qrX = 6; qrY = 7; qrBox = 121;
  if (!cache) cache = new GFXcanvas1(qrBox, qrBox);
  if (cached != data) {
    esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
    cfg.display_func = paintQr;
    cfg.max_qrcode_version = 6;
    cfg.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
    esp_qrcode_generate(&cfg, data.c_str());
    for (int y = 0; y < qrBox; y++)
      for (int x = 0; x < qrBox; x++) cache->drawPixel(x, y, cv->getPixel(qrX + x, qrY + y) == WHITE);
    cached = data;
  }
  cv->drawBitmap(qrX, qrY, cache->getBuffer(), qrBox, qrBox, WHITE, 0);
  int x = 134;
  if (net == ONLINE) {
    textAt(x, 12, 2, CYAN, "Online!");
    textAt(x, 40, 1, WHITE, "Dal telefono in");
    textAt(x, 52, 1, WHITE, "casa inquadra o");
    textAt(x, 64, 1, WHITE, "apri:");
    textAt(x, 82, 1, YELLOW, "sparky.local");
    textAt(x, 98, 1, YELLOW, WiFi.localIP().toString());
  } else {
    textAt(x, 8, 2, CYAN, "Wi-Fi");
    textAt(x, 32, 1, WHITE, "1.Inquadra il QR");
    textAt(x, 48, 1, YELLOW, apName);
    textAt(x, 60, 2, YELLOW, apPass);
    textAt(x, 84, 1, WHITE, "2.Apri sul web");
    textAt(x, 96, 1, YELLOW, "192.168.4.1");
    if (joinFailed) textAt(x, 108, 1, homeRssi < -80 || !homeRssi ? PINK : YELLOW,
                           homeRssi ? "segnale " + String(homeRssi) + "dBm" : String("rete non vista"));
    textAt(x, 121, 1, net == JOINING ? CYAN : joinFailed ? PINK : SOFT,
           net == JOINING ? "mi collego..." : joinFailed ? reasonText() : "");
  }
}

void drawMessage(uint32_t now) {
  if (message.isEmpty()) return;
  int width = message.length() * 18, x = W - (int)((now - messageStart) / 1000.0f * 75) % (W + width);
  if (now - messageStart > max(20000UL, (W + width) * 1000UL / 75)) { message = ""; return; }
  cv->fillRect(0, H - 32, W, 32, NIGHT);
  cv->drawFastHLine(0, H - 32, W, CYAN);
  textAt(x, H - 26, 3, YELLOW, message);
}

// ---------- meteo (gira sull'altro core, cosi' l'animazione non si ferma) ----------
bool httpsGet(const String &url, String &out) {
  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.timeout_ms = 10000;
  auto c = esp_http_client_init(&cfg);
  if (!c) return false;
  bool ok = false;
  if (esp_http_client_open(c, 0) == ESP_OK) {
    esp_http_client_fetch_headers(c);
    if (esp_http_client_get_status_code(c) == 200) {
      char buf[512];
      int n;
      out = "";
      while ((n = esp_http_client_read(c, buf, sizeof buf)) > 0 && out.length() < 8000) out.concat(buf, n);
      ok = n == 0;
    }
  }
  esp_http_client_cleanup(c);
  return ok;
}

String urlEncode(const String &s) {
  String o;
  char b[4];
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = s[i];
    if (isalnum(c) || c == '-') o += (char)c;
    else { snprintf(b, sizeof b, "%%%02X", c); o += b; }
  }
  return o;
}

bool fetchWeather(const String &name) {
  String body;
  JsonDocument d;
  if (!httpsGet("https://geocoding-api.open-meteo.com/v1/search?count=1&language=it&format=json&name=" + urlEncode(name), body) ||
      deserializeJson(d, body) || d["results"][0]["latitude"].isNull()) return false;
  String at = "latitude=" + String(d["results"][0]["latitude"].as<float>(), 3) +
              "&longitude=" + String(d["results"][0]["longitude"].as<float>(), 3);
  if (!httpsGet("https://api.open-meteo.com/v1/forecast?" + at +
                "&current=temperature_2m,weather_code,is_day&daily=temperature_2m_max,temperature_2m_min,"
                "precipitation_probability_max&timezone=auto&forecast_days=1", body) ||
      deserializeJson(d, body) || d["current"]["temperature_2m"].isNull()) return false;
  Weather w;
  w.ok = true;
  w.temp = d["current"]["temperature_2m"];
  w.code = d["current"]["weather_code"];
  w.day = d["current"]["is_day"].as<int>() == 1;
  w.tmin = d["daily"]["temperature_2m_min"][0];
  w.tmax = d["daily"]["temperature_2m_max"][0];
  w.rain = d["daily"]["precipitation_probability_max"][0];
  w.offset = d["utc_offset_seconds"];
  xSemaphoreTake(mux, portMAX_DELAY);
  if (city == name) wx = w;  // la citta' potrebbe essere cambiata nel frattempo
  xSemaphoreGive(mux);
  return true;
}

void weatherTask(void *) {
  uint32_t next = 0;
  for (;;) {
    delay(1000);
    xSemaphoreTake(mux, portMAX_DELAY);
    if (cityChanged) { cityChanged = false; next = millis(); }
    String c = city;
    xSemaphoreGive(mux);
    if (c.isEmpty() || WiFi.status() != WL_CONNECTED || (int32_t)(millis() - next) < 0) continue;
    bool ok = fetchWeather(c);
    Serial.println(ok ? "meteo aggiornato" : "meteo non disponibile, riprovo tra un minuto");
    next = millis() + (ok ? 15 * 60000 : 60000);
  }
}

// ---------- rete ----------
void startAp() {
  if (apOn) return;
  WiFi.mode(WIFI_AP_STA);
  apOn = WiFi.softAP(apName.c_str(), apPass.c_str());
  dns.start(53, "*", WiFi.softAPIP());
}

const char *reasonText() {
  if (homeRssi && homeRssi < -80) return "segnale debole";
  switch (netReason) {
    case WIFI_REASON_NO_AP_FOUND: return "rete non trovata";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE: return "password errata";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD: return "sicurezza diversa";
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD: return "segnale debole";
    default: return "non collegato";
  }
}

void onWifi(WiFiEvent_t e, WiFiEventInfo_t info) {
  if (e == ARDUINO_EVENT_WIFI_STA_CONNECTED) Serial.println("wifi: associato, chiedo l'indirizzo");
  if (e != ARDUINO_EVENT_WIFI_STA_DISCONNECTED) return;
  int why = info.wifi_sta_disconnected.reason;
  if (why != WIFI_REASON_ASSOC_LEAVE && why != WIFI_REASON_AUTH_LEAVE && why != WIFI_REASON_STA_LEAVING)
    netReason = why;  // gli altri tre: ci siamo scollegati noi
  Serial.printf("wifi: rifiutato, motivo %d %s\n", why, WiFi.disconnectReasonName((wifi_err_reason_t)why));
}

// Descrive la rete salvata cosi' come la vede la scheda; mai la password
void diagnose() {
  bool edge = ssid.length() && (isspace(ssid[0]) || isspace(ssid[ssid.length() - 1]));
  bool pedge = pass.length() && (isspace(pass[0]) || isspace(pass[pass.length() - 1]));
  Serial.printf("rete salvata: '%s' (%u byte, spazi ai bordi %d), password %u caratteri, spazi ai bordi %d\n",
                ssid.c_str(), ssid.length(), edge, pass.length(), pedge);
  WiFi.disconnect();
  int n = WiFi.scanNetworks(), same = 0;
  for (int i = 0; i < n; i++) {
    if (WiFi.SSID(i) == ssid) {
      same++;
      Serial.printf("vista: canale %d segnale %d dBm sicurezza %d\n", WiFi.channel(i), WiFi.RSSI(i), WiFi.encryptionType(i));
    } else if (WiFi.SSID(i).equalsIgnoreCase(ssid)) Serial.println("vista una rete uguale ma con maiuscole diverse");
  }
  Serial.printf("reti 2,4 GHz visibili %d, corrispondenti %d\n", n, same);
  WiFi.scanDelete();
  if (ssid.length()) join();
}

void join() {
  WiFi.disconnect();
  WiFi.begin(ssid.c_str(), pass.c_str());
  net = JOINING;
  netReason = 0;
  netSince = millis();
}

void updateNet(uint32_t now) {
  if (apOn) dns.processNextRequest();
  bool up = WiFi.status() == WL_CONNECTED;
  if (net == JOINING) {
    if (up) {
      net = ONLINE;
      netSince = now;
      joinFailed = false;
      homeRssi = 0;
      if (saveOnSuccess) {
        prefs.putString("ssid", ssid);
        prefs.putString("pass", pass);
        saveOnSuccess = false;
        setScreen(RETE);
      }
      MDNS.end();
      if (MDNS.begin("sparky")) MDNS.addService("http", "tcp", 80);
      configTzTime("CET-1CEST,M3.5.0,M10.5.0/3", "pool.ntp.org", "time.google.com");
      Serial.printf("online: %s\n", WiFi.localIP().toString().c_str());
      if (apOn) setScreen(RETE);
    } else if (now - netSince > 20000) {
      WiFi.disconnect();
      homeRssi = 0;
      int n = WiFi.scanNetworks();  // ferma l'animazione un paio di secondi
      for (int i = 0; i < n; i++)
        if (WiFi.SSID(i) == ssid && (!homeRssi || WiFi.RSSI(i) > homeRssi)) homeRssi = WiFi.RSSI(i);
      WiFi.scanDelete();
      net = AP_ONLY;
      netSince = millis();
      if (!joinFailed && !(screen == GIOCO && game == PLAYING)) setScreen(RETE);  // primo errore: mostra il QR
      joinFailed = true;
      startAp();
      Serial.printf("collegamento non riuscito: %s, segnale %d dBm\n", reasonText(), homeRssi);
    }
  } else if (net == ONLINE) {
    if (!up) join();
    else if (apOn && now - netSince > 25000) {  // lascia al telefono il tempo di leggere l'esito
      dns.stop();
      WiFi.softAPdisconnect(true);
      WiFi.mode(WIFI_STA);
      apOn = false;
    }
  } else if (ssid.length() && now - netSince > 60000 && WiFi.softAPgetStationNum() == 0) {
    join();  // riprova ogni tanto, ma non mentre qualcuno sta configurando
  }
}

void apiState() {
  Weather w = getWx();
  JsonDocument d;
  d["mood"] = (int)mood;
  d["screen"] = (int)screen;
  d["auto"] = autoRotate;
  d["bright"] = brightness;
  d["record"] = record;
  d["ssid"] = ssid;
  d["connected"] = net == ONLINE;
  d["joining"] = net == JOINING;
  d["failed"] = joinFailed;
  d["why"] = reasonText();
  d["ip"] = WiFi.localIP().toString();
  d["city"] = getCity();
  d["weather"] = w.ok;
  d["temp"] = w.temp;
  String out;
  serializeJson(d, out);
  server.send(200, "application/json", out);
}

void apiScan() {
  JsonDocument d;
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) WiFi.scanNetworks(true);
  d["done"] = n >= 0;
  JsonArray a = d["nets"].to<JsonArray>();
  for (int i = 0; i < n && a.size() < 12; i++) {
    String s = WiFi.SSID(i);
    bool dup = s.isEmpty();
    for (JsonVariant v : a) dup |= v.as<String>() == s;
    if (!dup) a.add(s);
  }
  if (n >= 0) WiFi.scanDelete();
  String out;
  serializeJson(d, out);
  server.send(200, "application/json", out);
}

void apiCmd() {
  // Un altro sito aperto nel browser non puo' inviare questa intestazione
  if (server.header("X-Sparky") != "1") { server.send(403, "text/plain", "no"); return; }
  uint32_t now = millis();
  bool reply = true;
  if (server.hasArg("mood")) { setMood((Mood)constrain(server.arg("mood").toInt(), 0, N_MOODS - 1), 20000); setScreen(FACCIA); lastTouch = now; }
  if (server.hasArg("screen")) { setScreen((Screen)constrain(server.arg("screen").toInt(), 0, N_SCREENS - 1)); lastTouch = now; }
  if (server.hasArg("auto")) { autoRotate = server.arg("auto") == "1"; prefs.putBool("auto", autoRotate); }
  if (server.hasArg("bright")) { brightness = constrain(server.arg("bright").toInt(), 10, 255); ledcWrite(PIN_BL, brightness); prefs.putInt("bright", brightness); }
  if (server.hasArg("jump")) { if (screen != GIOCO) { setScreen(GIOCO); game = READY; } gameTap(); }
  if (server.hasArg("msg")) { message = toCp437(server.arg("msg").substring(0, 240)); messageStart = now; }
  if (server.hasArg("city")) {
    String c = server.arg("city").substring(0, 120);
    c.trim();
    prefs.putString("city", c);
    xSemaphoreTake(mux, portMAX_DELAY);
    city = c;
    wx.ok = false;
    cityChanged = true;
    xSemaphoreGive(mux);
  }
  if (server.hasArg("ssid") && server.arg("ssid").length()) {
    server.send(200, "text/plain", "ok");
    reply = false;
    delay(100);
    ssid = server.arg("ssid");
    pass = server.arg("pass");
    saveOnSuccess = false;
    prefs.putString("ssid", ssid);
    prefs.putString("pass", pass);
    joinFailed = false;
    homeRssi = 0;
    startAp();
    join();
    setScreen(RETE);
  }
  if (server.hasArg("forget")) {
    server.send(200, "text/plain", "ok");
    reply = false;
    delay(100);
    ssid = pass = "";
    saveOnSuccess = false;
    prefs.remove("ssid");
    prefs.remove("pass");
    WiFi.disconnect();
    net = AP_ONLY;
    joinFailed = false;
    startAp();
    setScreen(RETE);
  }
  if (reply) server.send(200, "text/plain", "ok");
}

// ---------- comandi ----------
void nextScreen() { setScreen((Screen)((screen + 1) % N_SCREENS)); if (screen == GIOCO) game = READY; }

void handleButton(uint32_t now) {
  static bool was = false, used = false;
  static uint32_t since = 0;
  if (now - since < 25) return;  // antirimbalzo
  bool down = digitalRead(PIN_BOOT) == LOW;
  if (down && !was) {
    since = lastTouch = now;
    used = false;
    if (screen == GIOCO && game == PLAYING) { gameTap(); used = true; }  // salto immediato
  }
  if (down && !used && now - since > 700) { nextScreen(); used = true; }
  if (!down && was) {
    if (!used) {
      if (screen == GIOCO) gameTap();
      else { pet(); if (screen != FACCIA) setScreen(FACCIA); }
    }
    since = now;
  }
  was = down;
}

// Prove via USB: 0-4 umore, n schermata, j salto, w meteo finto, m messaggio, s cattura schermo
void handleSerial() {
  if (!Serial.available()) return;
  int c = Serial.read();
  lastTouch = millis();
  if (c >= '0' && c < '0' + N_MOODS) { setMood((Mood)(c - '0'), 15000); setScreen(FACCIA); }
  if (c == 'n') { nextScreen(); Serial.printf("schermata %d\n", screen); }
  if (c == 'j') gameTap();
  if (c == 'd') diagnose();
  if (c == 'c') {  // rete via cavo: c<nome>\n<password>\n (vedi collega_wifi.py)
    String s = Serial.readStringUntil('\n'), p = Serial.readStringUntil('\n');
    if (s.isEmpty() || s.length() > 32 || p.length() > 63) { Serial.println("dati non validi"); return; }
    ssid = s;
    pass = p;
    saveOnSuccess = true;
    joinFailed = false;
    homeRssi = 0;
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    apOn = false;
    Serial.printf("ricevuti: nome %u byte, password %u caratteri\n", ssid.length(), pass.length());
    join();
    setScreen(RETE);
  }
  if (c == 'm') { message = toCp437("Ciao! Perché no? È così \u2764"); messageStart = millis() - 3500; }
  if (c == 'w') {
    static int i = 0;
    static const int CODES[] = {0, 3, 45, 63, 73, 95};
    xSemaphoreTake(mux, portMAX_DELAY);
    wx = {true, 12.8f, 4.3f, 13.0f, CODES[i++ % 6], 58, true, 3600};
    if (city.isEmpty()) city = "Prova";
    xSemaphoreGive(mux);
  }
  if (c == 's') {
    Serial.print("FRAME");
    Serial.write((uint8_t *)cv->getBuffer(), W * H * 2);
    Serial.flush();
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  mux = xSemaphoreCreateMutex();
  prefs.begin("sparky");
  record = prefs.getInt("record", 0);
  autoRotate = prefs.getBool("auto", true);
  brightness = prefs.getInt("bright", 200);
  city = prefs.getString("city", "");
  ssid = prefs.getString("ssid", "");
  pass = prefs.getString("pass", "");

  ledcAttach(PIN_BL, 5000, 8);
  ledcWrite(PIN_BL, 0);
  SPI.begin(PIN_SCLK, -1, PIN_MOSI, PIN_CS);
  tft.init(135, 240);
  tft.setSPISpeed(40000000);
  tft.setRotation(1);
  tft.fillScreen(0);
  cv = new GFXcanvas16(W, H);
  if (!cv->getBuffer()) {
    Serial.println("ERRORE: memoria insufficiente");
    while (true) delay(1000);
  }
  cv->cp437(true);
  cv->setTextWrap(false);
  ledcWrite(PIN_BL, brightness);

  WiFi.onEvent(onWifi);
  WiFi.persistent(false);
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);  // piu' lento ma trova anche reti deboli
  WiFi.setHostname("sparky");
  WiFi.mode(WIFI_AP_STA);  // radio accesa: esp_random() e' davvero casuale
  randomSeed(esp_random());
  apPass = prefs.getString("appass", "");
  if (apPass.length() != 8) {  // password propria di questa scheda, senza caratteri ambigui
    static const char A[] = "abcdefghjkmnpqrstuvwxyz23456789";
    apPass = "";
    for (int i = 0; i < 8; i++) apPass += A[esp_random() % (sizeof A - 1)];
    prefs.putString("appass", apPass);
  }
  char id[16];
  snprintf(id, sizeof id, "Sparky-%04X", (unsigned)(ESP.getEfuseMac() >> 32) & 0xFFFF);
  apName = id;
  for (auto &s : stars) s = {(int16_t)random(W), (int16_t)random(H), random(628) / 100.0f, random(5, 30) / 10.0f};

  if (ssid.length()) { WiFi.mode(WIFI_STA); join(); }
  else { startAp(); setScreen(RETE); }

  static const char *KEYS[] = {"X-Sparky"};
  server.collectHeaders(KEYS, 1);
  server.on("/", HTTP_GET, [] { server.send_P(200, "text/html; charset=utf-8", PAGE); });
  server.on("/api/state", HTTP_GET, apiState);
  server.on("/api/scan", HTTP_GET, apiScan);
  server.on("/api/cmd", HTTP_POST, apiCmd);
  server.onNotFound([] {
    if (apOn) { server.sendHeader("Location", "http://192.168.4.1/"); server.send(302, "text/plain", ""); }
    else server.send(404, "text/plain", "non trovato");
  });
  server.begin();
  xTaskCreatePinnedToCore(weatherTask, "meteo", 10240, nullptr, 1, nullptr, 0);
  Serial.println("Ciao, sono Sparky 2.0!");
  setMood(FELICE, 8000);
}

void loop() {
  static uint32_t frames = 0, lastReport = 0, last = millis();
  uint32_t now = millis();
  float dt = min(0.05f, (now - last) / 1000.0f), t = now / 1000.0f;
  last = now;
  handleButton(now);
  handleSerial();
  updateNet(now);
  server.handleClient();
  now = millis();

  if ((int32_t)(now - moodUntil) > 0)
    setMood(mood == FELICE ? (Mood)random(1, N_MOODS) : FELICE, random(5000, 9000));

  // Da solo alterna faccia (30 s), ora e meteo (10 s l'uno)
  if (autoRotate && now - lastTouch > 30000) {
    uint32_t shown = now - screenSince;
    bool wOk = getWx().ok;
    if (screen == FACCIA && shown > 30000 && timeOk()) setScreen(ORA);
    else if (screen == ORA && shown > 10000) setScreen(wOk ? METEO : FACCIA);
    else if (screen == METEO && shown > 10000) setScreen(FACCIA);
    else if (screen == GIOCO && game != PLAYING) setScreen(FACCIA);
    else if (screen == RETE && net == ONLINE && shown > 30000) setScreen(FACCIA);
  }

  float open = updateEyes(now);
  switch (screen) {
    case ORA: screenClock(now, t, open); break;
    case METEO: screenWeather(t, open); break;
    case GIOCO: screenGame(now, t, dt, open); break;
    case RETE: screenNet(t); break;
    default: screenFace(now, t, open);
  }
  if (screen != GIOCO) drawMessage(now);
  tft.drawRGBBitmap(0, 0, cv->getBuffer(), W, H);

  frames++;
  if (now - lastReport >= 5000) {
    Serial.printf("fps %.1f heap %u min %u\n", frames * 1000.0f / (now - lastReport), ESP.getFreeHeap(), ESP.getMinFreeHeap());
    frames = 0;
    lastReport = now;
  }
  uint32_t spent = millis() - last;
  if (spent < 25) delay(25 - spent);
}

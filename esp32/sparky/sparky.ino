// Sparky: un robottino che vive nella ideaspark ESP32 con LCD ST7789 1.14" (135x240).
// Tasto BOOT: una carezza (cuoricini!). Tasto tenuto premuto: cambia umore.
#include <Adafruit_GFX.h>
#include <Adafruit_ST7789.h>
#include <SPI.h>

// Pin del display saldato sulla scheda
constexpr int PIN_MOSI = 23, PIN_SCLK = 18, PIN_CS = 15, PIN_DC = 2, PIN_RST = 4, PIN_BL = 32;
constexpr int PIN_BOOT = 0;
constexpr int W = 240, H = 135;

Adafruit_ST7789 tft(&SPI, PIN_CS, PIN_DC, PIN_RST);
GFXcanvas16 *cv;

enum Mood { FELICE, CURIOSO, SORPRESO, ASSONNATO, INNAMORATO, N_MOODS };
const char *NAMES[] = {"felice", "curioso", "sorpreso", "assonnato", "innamorato"};
Mood mood = FELICE;
uint32_t moodUntil = 0;

constexpr uint16_t rgb(int r, int g, int b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
const uint16_t PINK = rgb(255, 90, 140), WHITE = 0xFFFF, NIGHT = rgb(12, 12, 40);
const uint16_t EYE[] = {rgb(70, 230, 255), rgb(120, 255, 170), rgb(255, 215, 80),
                        rgb(150, 150, 255), PINK};

struct Star { int16_t x, y; float phase, speed; } stars[40];
struct Heart { float x, y, vy, phase; int size; bool on; } hearts[14];

float gazeX = 0, gazeY = 0, targetX = 0, targetY = 0;
uint32_t nextGaze = 0, nextBlink = 2000, blinkStart = 0, nextHeart = 0;

void setMood(Mood m, uint32_t ms) {
  mood = m;
  moodUntil = millis() + ms;
  Serial.printf("umore: %s\n", NAMES[m]);
}

void heart(int x, int y, int s, uint16_t c) {  // s = raggio dei due lobi
  cv->fillCircle(x - s, y, s, c);
  cv->fillCircle(x + s, y, s, c);
  cv->fillTriangle(x - 2 * s, y + s / 2, x + 2 * s, y + s / 2, x, y + 3 * s, c);
}

void addHeart(int x, int y) {
  for (auto &h : hearts)
    if (!h.on) {
      h = {(float)x, (float)y, random(8, 20) / 10.0f, random(628) / 100.0f, (int)random(3, 6), true};
      return;
    }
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
    if (b > 225) {  // le stelle piu' luminose scintillano a croce
      cv->drawFastHLine(s.x - 1, s.y, 3, c);
      cv->drawFastVLine(s.x, s.y - 1, 3, c);
    }
  }
}

void drawEye(int cx, int cy, float open, float t) {
  uint16_t c = EYE[mood];
  if (mood == INNAMORATO) {
    heart(cx, cy - 9, 11 + 2 * sinf(t * 7), c);
    return;
  }
  if (mood == ASSONNATO) open *= 0.22f;
  int w = 44, h = mood == SORPRESO ? 58 : 50;
  if (mood == CURIOSO && cx > W / 2) h = 34;  // un occhio piu' piccolo: "hmm?"
  h = max(4, (int)(h * open));
  cv->fillRoundRect(cx - w / 2, cy - h / 2, w, h, min(16, h / 2), c);
  if (h > 24) {
    int px = cx + gazeX * 0.5f, py = cy + gazeY * 0.5f;
    cv->fillCircle(px, py, mood == SORPRESO ? 7 : 11, NIGHT);
    cv->fillCircle(px + 4, py - 4, 3, WHITE);
  }
}

void drawMouth(int cx, int cy, float t) {
  if (mood == SORPRESO) {
    cv->fillCircle(cx, cy + 4, 8, WHITE);
    cv->fillCircle(cx, cy + 4, 5, NIGHT);
  } else if (mood == ASSONNATO) {
    cv->fillCircle(cx, cy + 3, 4 + 2 * sinf(t * 1.6f), WHITE);
  } else if (mood == CURIOSO) {
    cv->fillRoundRect(cx - 9, cy + 2, 18, 4, 2, WHITE);
  } else {  // sorriso
    for (int x = -15; x <= 15; x++) cv->fillCircle(cx + x, cy + 9 - x * x / 25, 2, WHITE);
  }
}

void drawFrame(uint32_t now) {
  float t = now / 1000.0f;
  drawSky(t);

  if (now > nextGaze) {
    targetX = random(-14, 15);
    targetY = random(-8, 9);
    nextGaze = now + random(700, 2600);
  }
  gazeX += (targetX - gazeX) * 0.18f;
  gazeY += (targetY - gazeY) * 0.18f;

  if (now > nextBlink) {
    blinkStart = now;
    nextBlink = now + (random(5) == 0 ? 320 : random(1800, 4800));  // a volte doppio
  }
  float b = (now - blinkStart) / 180.0f;
  float open = b < 1 ? fabsf(1 - 2 * b) : 1;

  float bob = sinf(t * (mood == ASSONNATO ? 1.6f : 3)) * 3;
  int cx = W / 2 + gazeX * 0.6f, cy = 56 + bob + gazeY * 0.4f;
  drawEye(cx - 42, cy, open, t);
  drawEye(cx + 42, cy, open, t);
  cv->fillRoundRect(cx - 78, cy + 32, 20, 9, 4, PINK);
  cv->fillRoundRect(cx + 58, cy + 32, 20, 9, 4, PINK);
  drawMouth(cx, cy + 36, t);

  if (mood == ASSONNATO) {
    for (int i = 0; i < 3; i++) {
      float p = fmodf(t * 0.35f + i / 3.0f, 1);
      cv->setTextSize(1 + (int)(p * 2.9f));
      cv->setTextColor(rgb(90 + 160 * (1 - p), 90 + 160 * (1 - p), 255));
      cv->setCursor(178 + p * 30 + 4 * sinf(p * 9), 48 - p * 44);
      cv->print("z");
    }
  }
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

void handleButton(uint32_t now) {
  static bool was = false, longDone = false;
  static uint32_t since = 0;
  bool down = digitalRead(PIN_BOOT) == LOW;
  if (down && !was) { since = now; longDone = false; }
  if (down && !longDone && now - since > 700) {
    setMood((Mood)((mood + 1) % N_MOODS), 15000);
    longDone = true;
  }
  if (!down && was && !longDone && now - since > 25) {
    setMood(INNAMORATO, 5000);
    for (int i = 0; i < 8; i++) addHeart(random(20, W - 20), random(90, H + 10));
  }
  was = down;
}

// Comandi seriali: 0-4 sceglie l'umore, 's' invia l'immagine corrente (RGB565)
void handleSerial() {
  if (!Serial.available()) return;
  int c = Serial.read();
  if (c >= '0' && c < '0' + N_MOODS) setMood((Mood)(c - '0'), 15000);
  if (c == 's') {
    Serial.print("FRAME");
    Serial.write((uint8_t *)cv->getBuffer(), W * H * 2);
    Serial.flush();
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  pinMode(PIN_BL, OUTPUT);
  digitalWrite(PIN_BL, LOW);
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
  randomSeed(esp_random());
  for (auto &s : stars) s = {(int16_t)random(W), (int16_t)random(H), random(628) / 100.0f, random(5, 30) / 10.0f};
  digitalWrite(PIN_BL, HIGH);
  Serial.println("Ciao, sono Sparky!");
  setMood(FELICE, 8000);
}

void loop() {
  static uint32_t frames = 0, lastReport = 0;
  uint32_t now = millis();
  handleButton(now);
  handleSerial();
  if ((int32_t)(now - moodUntil) > 0) {  // per lo piu' felice, ogni tanto altro
    Mood m = mood == FELICE ? (Mood)random(1, N_MOODS) : FELICE;
    setMood(m, random(5000, 9000));
  }
  drawFrame(now);
  tft.drawRGBBitmap(0, 0, cv->getBuffer(), W, H);
  frames++;
  if (now - lastReport >= 5000) {
    Serial.printf("fps: %.1f  heap: %u\n", frames * 1000.0f / (now - lastReport), ESP.getFreeHeap());
    frames = 0;
    lastReport = now;
  }
  uint32_t spent = millis() - now;
  if (spent < 25) delay(25 - spent);  // massimo 40 fotogrammi al secondo
}

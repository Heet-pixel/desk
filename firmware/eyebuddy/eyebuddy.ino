/*
 * EyeBuddy firmware  -  ESP32 Super Mini + SSD1306 128x64 OLED + touch sensor
 *
 * Libraries (Library Manager): Adafruit SSD1306, Adafruit GFX, ArduinoJson (v7)
 * Board: "ESP32C3 Dev Module" (Super Mini), USB CDC On Boot: Enabled
 *
 * First start:
 *   1. The OLED shows a 6-character PAIRING CODE. Type it in the web app (Pair device).
 *   2. No WiFi saved yet, so it opens a network called EyeBuddy-<code>.
 *      Join it with your phone, open http://192.168.4.1, enter WiFi + server address.
 *   To change WiFi later: hold the touch sensor while plugging the device in.
 *
 * Touch:  tap = next action from your list | 3+ quick taps = angry | hold = sad
 */
#include <Wire.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ======================= CONFIG =======================
#define DEFAULT_SERVER "http://192.168.1.50:3000"   // your backend (can also be set in the setup page)
#define POLL_MS        8000UL                       // how often to ask the server for changes

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDR 0x3C
#define SDA_PIN 8
#define SCL_PIN 9
#define TOUCH_PIN 4

#define HOLD_MS    900     // hold this long = sad
#define TAP_GAP_MS 350     // pause after last tap before counting taps
#define SCREEN_MS  10000   // time / weather / countdown stay this long
// ======================================================

#define WH SSD1306_WHITE
#define BK SSD1306_BLACK
#define MAX_MSGS 20
#define MSG_LEN 62
#define MAX_TAPS 10

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
Preferences prefs;
char CODE[7];
String wifiSsid, wifiPass, serverUrl;

// ---------- settings (same fields as the web app) ----------
enum { A_HAPPY, A_SAD, A_ANGRY, A_GIGGLE, A_HEART, A_WINK, A_DIZZY, A_SLEEPY, A_CAT, A_ROBOT,
       A_MSG, A_PIC, A_TIME, A_WX, A_CD, A_COUNT };
const char* ANAMES[A_COUNT] = { "happy", "sad", "angry", "giggle", "heart", "wink", "dizzy", "sleepy",
                                "cat", "robot", "msg", "pic", "time", "wx", "cd" };

struct Cfg {
  uint8_t eye = 0, anim = 0, speed = 5;
  bool showName = false; char name[16] = ""; uint8_t nameMode = 0;   // 0 startup, 1 often, 2 always
  bool time = true, h24 = false, date = true, weather = true;
  char unit = 'C'; bool humidity = true, wind = true;
  bool countdown = false; char cdLabel[18] = "";
  bool message = false; char msg[44] = "";
  bool night = false, cute = true, angry = true, sad = true;
  uint16_t every = 60;
  uint8_t nMsgs = 0; char msgs[MAX_MSGS][MSG_LEN];
  uint8_t nTaps = 2; uint8_t taps[MAX_TAPS] = { A_HAPPY, A_SAD };
  bool hasImg = false;
};
Cfg cfg;
bool cfgLoaded = false;

struct Wx { bool valid = false; int t = 0, h = 0, w = 0, icon = 3; char desc[24] = ""; } wx;
bool cdValid = false; int cdDays = 0;
long tzOff = 19800;
uint8_t imgBuf[1024]; bool imgLoaded = false;

// ---------- data handed over from the network task ----------
struct NetData {
  Cfg cfg; bool cfgReady = false;
  uint8_t img[1024]; bool imgReady = false;
  bool wValid = false; int wt = 0, wh = 0, ww = 0, wi = 3; char wd[24] = "";
  bool cdValid = false; int cdDays = 0;
  long now = 0, tz = 19800;
};
NetData nd;
volatile bool pending = false;     // true = nd holds fresh data for the main loop
long haveRev = -1;

// ---------- overlay: a temporary eye style / screen, like the preview in the web app ----------
enum { SC_NONE, SC_TIME, SC_WX, SC_CD, SC_NAME, SC_TEXT, SC_PIC, SC_CODE };
struct Overlay { bool on = false; uint32_t until = 0; int8_t eye = -1, anim = -1; uint8_t screen = SC_NONE; char text[64] = ""; };
Overlay ov;

uint8_t snapOld[1024], snapNew[1024];
float T = 0;
int tapIdx = 0, msgIdx = 0;
uint32_t lastMsg = 0, lastName = 0, lastReconn = 0;
bool startupName = false;

// ======================= HELPERS =======================
void setStr(char* d, size_t n, const char* s) { strlcpy(d, s ? s : "", n); }

void centerText(const char* s, int y, int size) {
  int16_t x1, y1; uint16_t w, h;
  display.setTextSize(size);
  display.getTextBounds(s, 0, y, &x1, &y1, &w, &h);
  display.setCursor((SCREEN_WIDTH - (int)w) / 2, y);
  display.print(s);
}

void showMsg2(const char* a, const char* b) {
  display.clearDisplay();
  display.setTextColor(WH);
  centerText(a, 22, 1);
  if (b) centerText(b, 36, 1);
  display.display();
}

void makeCode() {
  const char* A = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
  uint64_t h = ESP.getEfuseMac() * 0x9E3779B97F4A7C15ULL;
  h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ULL; h ^= h >> 32;
  for (int i = 0; i < 6; i++) { CODE[i] = A[h & 31]; h >>= 5; }
  CODE[6] = 0;
}

bool localTm(struct tm* t) {
  time_t n = time(nullptr);
  if (n < 1700000000) return false;
  n += tzOff;
  gmtime_r(&n, t);
  return true;
}

bool isNight() {
  struct tm t;
  if (!cfg.night || !localTm(&t)) return false;
  return t.tm_hour >= 22 || t.tm_hour < 6;
}

// ======================= SETTINGS PARSING (network task) =======================
void parseCfg(JsonVariantConst s) {
  Cfg& c = nd.cfg;
  c.eye = s["eye"] | 0;
  c.anim = s["anim"] | 0;
  c.speed = s["speed"] | 5;
  c.showName = s["showName"] | false;
  setStr(c.name, sizeof c.name, s["name"] | "");
  const char* nm = s["nameMode"] | "startup";
  c.nameMode = !strcmp(nm, "always") ? 2 : (!strcmp(nm, "often") ? 1 : 0);
  c.time = s["time"] | true;
  c.h24 = s["h24"] | false;
  c.date = s["date"] | true;
  c.weather = s["weather"] | true;
  const char* u = s["unit"] | "C";
  c.unit = (u[0] == 'F') ? 'F' : 'C';
  c.humidity = s["humidity"] | true;
  c.wind = s["wind"] | true;
  c.countdown = s["countdown"] | false;
  setStr(c.cdLabel, sizeof c.cdLabel, s["cdLabel"] | "");
  c.message = s["message"] | false;
  setStr(c.msg, sizeof c.msg, s["msg"] | "");
  c.night = s["night"] | false;
  c.cute = s["cute"] | true;
  c.angry = s["angry"] | true;
  c.sad = s["sad"] | true;
  int ev = atoi(s["every"] | "60");
  c.every = ev > 0 ? ev : 60;
  c.hasImg = s["hasImg"] | false;
  c.nMsgs = 0;
  for (JsonVariantConst v : s["msgs"].as<JsonArrayConst>()) {
    if (c.nMsgs >= MAX_MSGS) break;
    setStr(c.msgs[c.nMsgs++], MSG_LEN, v | "");
  }
  c.nTaps = 0;
  for (JsonVariantConst v : s["taps"].as<JsonArrayConst>()) {
    if (c.nTaps >= MAX_TAPS) break;
    const char* k = v | "";
    for (int i = 0; i < A_COUNT; i++) if (!strcmp(k, ANAMES[i])) { c.taps[c.nTaps++] = i; break; }
  }
}

// ======================= NETWORK TASK =======================
bool httpFetch(const String& path, String* body, uint8_t* bin, size_t binLen) {
  String url = serverUrl + path;
  HTTPClient http;
  WiFiClientSecure sc;
  WiFiClient pc;
  bool ok;
  if (url.startsWith("https")) { sc.setInsecure(); ok = http.begin(sc, url); }
  else ok = http.begin(pc, url);
  if (!ok) return false;
  http.setConnectTimeout(5000);
  http.setTimeout(6000);
  int code = http.GET();
  bool res = false;
  if (code == 200) {
    if (body) { *body = http.getString(); res = true; }
    else if (bin) {
      WiFiClient* st = http.getStreamPtr();
      size_t got = 0; uint32_t t0 = millis();
      while (got < binLen && (http.connected() || st->available()) && millis() - t0 < 6000) {
        int n = st->readBytes(bin + got, binLen - got);
        if (n > 0) got += n; else delay(5);
      }
      res = (got == binLen);
    }
  }
  http.end();
  return res;
}

void pollOnce() {
  String body;
  if (!httpFetch(String("/api/device/") + CODE + "?rev=" + haveRev, &body, nullptr, 0)) return;
  JsonDocument doc;
  if (deserializeJson(doc, body)) return;

  nd.now = doc["now"] | 0L;
  nd.tz = doc["tz"] | 19800L;
  nd.wValid = !doc["w"].isNull();
  if (nd.wValid) {
    nd.wt = doc["w"]["t"] | 0; nd.wh = doc["w"]["h"] | 0; nd.ww = doc["w"]["w"] | 0; nd.wi = doc["w"]["i"] | 3;
    setStr(nd.wd, sizeof nd.wd, doc["w"]["d"] | "");
  }
  nd.cdValid = !doc["cd"].isNull();
  nd.cdDays = doc["cd"]["days"] | 0;

  nd.cfgReady = false; nd.imgReady = false;
  long rev = doc["rev"] | 0L;
  if (!doc["settings"].isNull()) {
    parseCfg(doc["settings"]);
    nd.cfgReady = true;
    if (nd.cfg.hasImg) {
      if (!httpFetch(String("/api/device/") + CODE + "/img", nullptr, nd.img, 1024)) return;  // retry next poll
      nd.imgReady = true;
    }
  }
  haveRev = rev;
  pending = true;
}

void netTask(void*) {
  for (;;) {
    if (WiFi.status() == WL_CONNECTED && !pending && serverUrl.length()) pollOnce();
    vTaskDelay(pdMS_TO_TICKS(POLL_MS));
  }
}

void applyNet() {
  if (nd.cfgReady) {
    cfg = nd.cfg;
    if (!cfgLoaded) { cfgLoaded = true; startupName = true; lastMsg = lastName = millis(); }
  }
  if (nd.imgReady) { memcpy(imgBuf, nd.img, 1024); imgLoaded = true; }
  wx.valid = nd.wValid;
  if (wx.valid) { wx.t = nd.wt; wx.h = nd.wh; wx.w = nd.ww; wx.icon = nd.wi; setStr(wx.desc, sizeof wx.desc, nd.wd); }
  cdValid = nd.cdValid; cdDays = nd.cdDays;
  tzOff = nd.tz;
  if (time(nullptr) < 1700000000 && nd.now > 1700000000) {   // NTP not ready yet: use the server's clock
    struct timeval tv = { (time_t)nd.now, 0 };
    settimeofday(&tv, nullptr);
  }
  nd.cfgReady = false; nd.imgReady = false;
  pending = false;
}

// ======================= EYES (port of the web preview) =======================
void rr(int x, int y, int w, int h, int r) {
  if (h < 1) h = 1;
  if (r > h / 2) r = h / 2;
  if (r > w / 2) r = w / 2;
  display.fillRoundRect(x, y, w, h, r, WH);
}
void dot(int x, int y, int r, uint16_t c) { display.fillCircle(x, y, r, c); }
void fillEll(int cx, int cy, int rx, int ry, uint16_t c) {
  if (ry < 1) ry = 1;
  for (int dy = -ry; dy <= ry; dy++) {
    int w = (int)(rx * sqrtf(1.0f - (float)(dy * dy) / (float)(ry * ry)));
    display.drawFastHLine(cx - w, cy + dy, 2 * w + 1, c);
  }
}

void eyeDraw(int st, int cx, int cy, float hf, float pxf, float pyf, int sd) {
  int h = (int)hf; if (h < 2) h = 2;
  int px = (int)lroundf(pxf), py = (int)lroundf(pyf);
  switch (st) {
    case 0:
      rr(cx - 18, cy - h / 2, 36, h, 10);
      if (h > 24) { dot(cx + px, cy + py, 7, BK); dot(cx + px + 2, cy + py - 2, 2, WH); }
      break;
    case 1: {
      int q = (int)(h * 0.9f);
      rr(cx - 18, cy - q / 2, 36, q, 18);
      if (q > 22) { dot(cx + px, cy + py, 10, BK); dot(cx + px - 3, cy + py - 3, 3, WH); }
      break; }
    case 2:
      if (h > 16) {
        float ax = cx + pxf / 2, ay = cy + 8 + pyf / 2;
        for (float a = PI * 1.08f; a <= PI * 1.92f; a += 0.06f)
          dot((int)(ax + cosf(a) * 13), (int)(ay + sinf(a) * 13), 3, WH);
      } else rr(cx - 14, cy - 1, 28, 5, 2);
      break;
    case 3: {
      int q = (int)(h * 0.85f), t = cy + 4 - q / 2;
      rr(cx - 18, t, 36, q, 12);
      if (q > 18) dot(cx + px / 2, cy + 4 + (int)(q * 0.1f), 6, BK);
      display.fillRect(cx - 19, t - 1, 38, (int)(q * 0.45f) + 1, BK);
      break; }
    case 4: {
      int q = (int)(h * 1.05f);
      rr(cx - 15, cy - q / 2, 30, q, 14);
      if (q > 24) {
        int a = cx + (int)(px * 0.6f), b = cy + (int)(py * 0.6f);
        dot(a, b + 2, 11, BK); dot(a - 4, b - 3, 4, WH); dot(a + 4, b + 6, 2, WH);
      }
      break; }
    case 5: {
      int q = (int)(h * 0.85f), t = cy - q / 2;
      rr(cx - 18, t, 36, q, 6);
      if (q > 20) dot(cx - sd * 3 + px, cy + py + 4, 5, BK);
      display.fillTriangle(cx - 19, t - 1, cx + 19, t - 1, sd < 0 ? cx + 19 : cx - 19, t + q / 2, BK);
      break; }
    case 6: {
      int q = (int)(h * 0.85f), t = cy - q / 2;
      rr(cx - 18, t, 36, q, 8);
      if (q > 20) dot(cx + px, cy + py + 5, 7, BK);
      display.fillTriangle(cx - 19, t - 1, cx + 19, t - 1, sd < 0 ? cx - 19 : cx + 19, t + q / 2, BK);
      if (h > 24) dot(cx + sd * 10, cy + q / 2 + 4 + (int)fmodf(T * 18, 10), 2, WH);
      break; }
    case 7: {
      float s = (h / 40.0f) * (1 + 0.08f * sinf(T * 8));
      int r = (int)(10 * s);
      if (r < 1) break;
      int hy = cy + 2;
      dot(cx - (int)(9.5f * s), hy - (int)(8 * s), r, WH);
      dot(cx + (int)(9.5f * s), hy - (int)(8 * s), r, WH);
      display.fillTriangle(cx - (int)(19 * s), hy - (int)(5 * s), cx + (int)(19 * s), hy - (int)(5 * s), cx, hy + (int)(13 * s), WH);
      break; }
    case 8:
      rr(cx - 18, cy - h / 2, 36, h, 16);
      if (h > 20) fillEll(cx + px, cy + py, 3, (int)(h * 0.36f), BK);
      break;
    default:
      display.fillRect(cx - 17, cy - h / 2, 34, h, WH);
      if (h > 20) {
        display.fillRect(cx + px - 5, cy + py - 5, 10, 10, BK);
        display.fillRect(cx - 17, cy - h / 2 + (int)fmodf(T * 30, (float)h), 34, 2, BK);
      }
  }
}

// o[0]=left height, o[1]=right height, o[2]=pupil x, o[3]=pupil y, o[4]=body y offset
void pose(int a, float t0, float* o) {
  float t = t0 * (0.5f + cfg.speed / 5.0f);
  float px = sinf(t * 0.9f) * 5, py = sinf(t * 0.6f) * 3, oy = 0;
  const float per = 3.2f;
  float ph = fmodf(t, per);
  float b = ph > per - 0.3f ? (ph - (per - 0.3f)) / 0.3f : -1;
  float bh = 4 + 36 * (b < 0 ? 1 : fabsf(1 - 2 * b));
  float hl = bh, hr = bh;
  if (a == 1) hr = fmodf(t, 4) > 3.3f ? 6 : bh;
  if (a == 2) { hl = hr = 40; px = cosf(t * 5) * 6; py = sinf(t * 5) * 4; }
  if (a == 3) oy = -fabsf(sinf(t * 3)) * 5;
  if (a == 4) { hl = hr = 40; px = sinf(t * 2.2f) * 7; py = 0; }
  if (a == 5) { hl = hr = 24 + 14 * sinf(t * 0.8f); px *= 0.4f; py = 3; }
  o[0] = hl; o[1] = hr; o[2] = px; o[3] = py; o[4] = oy;
}

void drawEyesScene() {
  int eyeIdx = cfg.eye, animIdx = cfg.anim;
  if (ov.on && ov.screen == SC_NONE) {
    if (ov.eye >= 0) eyeIdx = ov.eye;
    if (ov.anim >= 0) animIdx = ov.anim;
  } else if (isNight()) { eyeIdx = 3; animIdx = 5; }
  bool nameUnder = cfg.showName && cfg.nameMode == 2 && cfg.name[0];
  float p[5];
  pose(animIdx, T, p);
  int cy = 32 + (int)lroundf(p[4]) - (nameUnder ? 6 : 0);
  eyeDraw(eyeIdx, 38, cy, p[0], p[2], p[3], -1);
  eyeDraw(eyeIdx, 90, cy, p[1], p[2], p[3], 1);
  if (nameUnder) { display.setTextColor(WH); centerText(cfg.name, 55, 1); }
}

// ======================= SCREENS =======================
void drawCloud(int x, int y) {
  display.fillCircle(x + 10, y + 18, 6, WH);
  display.fillCircle(x + 18, y + 14, 8, WH);
  display.fillCircle(x + 25, y + 19, 5, WH);
  display.fillRoundRect(x + 4, y + 18, 26, 8, 4, WH);
}

// 0 sun, 1 moon, 2 partly cloudy, 3 cloud, 4 rain, 5 snow, 6 thunder, 7 mist
void drawIcon(int icon, int x, int y) {
  switch (icon) {
    case 0:
      display.fillCircle(x + 16, y + 16, 7, WH);
      for (int i = 0; i < 8; i++) {
        float a = i * PI / 4;
        display.drawLine(x + 16 + cos(a) * 10, y + 16 + sin(a) * 10, x + 16 + cos(a) * 14, y + 16 + sin(a) * 14, WH);
      }
      break;
    case 1:
      display.fillCircle(x + 16, y + 16, 11, WH);
      display.fillCircle(x + 22, y + 12, 9, BK);
      break;
    case 2:
      display.fillCircle(x + 22, y + 8, 5, WH);
      for (int i = 0; i < 8; i++) {
        float a = i * PI / 4;
        display.drawLine(x + 22 + cos(a) * 7, y + 8 + sin(a) * 7, x + 22 + cos(a) * 10, y + 8 + sin(a) * 10, WH);
      }
      display.fillRect(x + 2, y + 10, 30, 20, BK);
      drawCloud(x, y + 2);
      break;
    case 3: drawCloud(x, y + 4); break;
    case 4:
      drawCloud(x, y);
      for (int i = 0; i < 3; i++) display.drawLine(x + 9 + i * 7, y + 29, x + 7 + i * 7, y + 34, WH);
      break;
    case 5:
      drawCloud(x, y);
      for (int i = 0; i < 3; i++) display.fillCircle(x + 9 + i * 7, y + 31, 1, WH);
      break;
    case 6:
      drawCloud(x, y);
      display.drawLine(x + 17, y + 27, x + 12, y + 32, WH);
      display.drawLine(x + 12, y + 32, x + 19, y + 32, WH);
      display.drawLine(x + 19, y + 32, x + 14, y + 37, WH);
      break;
    default:
      for (int i = 0; i < 3; i++) display.drawFastHLine(x + 4, y + 10 + i * 7, 26, WH);
  }
}

void drawTimeScr() {
  struct tm t;
  if (!localTm(&t)) {
    if (WiFi.status() == WL_CONNECTED) centerText("Syncing time...", 28, 1);
    else { centerText("No WiFi connection", 22, 1); centerText("Time needs internet", 36, 1); }
    return;
  }
  char buf[28];
  int hour = t.tm_hour;
  if (!cfg.h24) { hour %= 12; if (hour == 0) hour = 12; }
  snprintf(buf, sizeof buf, cfg.h24 ? "%02d%c%02d" : "%d%c%02d", hour, (t.tm_sec % 2 == 0) ? ':' : ' ', t.tm_min);
  centerText(buf, 6, 3);
  if (cfg.date) { strftime(buf, sizeof buf, "%a, %d %b %Y", &t); centerText(buf, 40, 1); }
  if (cfg.h24) snprintf(buf, sizeof buf, "%02d sec", t.tm_sec);
  else { char ap[4]; strftime(ap, sizeof ap, "%p", &t); snprintf(buf, sizeof buf, "%02d sec  %s", t.tm_sec, ap); }
  centerText(buf, 54, 1);
}

void drawWeatherScr() {
  if (!wx.valid) {
    if (WiFi.status() != WL_CONNECTED) { centerText("No WiFi connection", 22, 1); centerText("Needs internet", 36, 1); }
    else { centerText("Weather unavailable", 22, 1); centerText("Try again soon", 36, 1); }
    return;
  }
  drawIcon(wx.icon, 6, 2);
  char b[12];
  snprintf(b, sizeof b, "%d", wx.t);
  display.setTextSize(3);
  display.setCursor(50, 8);
  display.print(b);
  int cx = display.getCursorX();
  display.drawCircle(cx + 4, 10, 2, WH);
  display.setTextSize(2);
  display.setCursor(cx + 9, 14);
  display.print(cfg.unit);
  centerText(wx.desc, 40, 1);
  char line[34] = "";
  if (cfg.humidity && cfg.wind) snprintf(line, sizeof line, "Hum %d%%  Wind %dkm/h", wx.h, wx.w);
  else if (cfg.humidity) snprintf(line, sizeof line, "Humidity %d%%", wx.h);
  else if (cfg.wind) snprintf(line, sizeof line, "Wind %d km/h", wx.w);
  if (line[0]) centerText(line, 53, 1);
}

void drawCdScr() {
  if (!cdValid) {
    if (WiFi.status() != WL_CONNECTED) { centerText("No WiFi connection", 22, 1); centerText("Needs internet", 36, 1); }
    else centerText("Pick a date in the app", 28, 1);
    return;
  }
  centerText(cfg.cdLabel[0] ? cfg.cdLabel : "Countdown", 4, 1);
  char b[12];
  if (cdDays == 0) snprintf(b, sizeof b, "Today!");
  else snprintf(b, sizeof b, "%d", cdDays < 0 ? -cdDays : cdDays);
  centerText(b, 20, cdDays == 0 ? 2 : 3);
  if (cdDays != 0) centerText(cdDays > 0 ? (cdDays == 1 ? "day to go" : "days to go") : "days ago", 52, 1);
}

void drawNameScr() {
  const char* n = cfg.name[0] ? cfg.name : "Friend";
  int l = strlen(n);
  int sz = l <= 7 ? 3 : (l <= 10 ? 2 : 1);
  centerText("Hello,", 6, 2);
  centerText(n, sz == 3 ? 30 : (sz == 2 ? 34 : 38), sz);
}

void drawTextScr(const char* s) {
  int len = strlen(s);
  int sz = len <= 20 ? 2 : 1;
  int maxc = sz == 2 ? 10 : 21, lh = sz == 2 ? 16 : 10, maxl = 64 / lh;
  char lines[6][24];
  int n = 0, cl = 0;
  char cur[24] = "";
  const char* p = s;
  while (*p && n < maxl) {
    while (*p == ' ') p++;
    if (!*p) break;
    char w[24]; int wl = 0;
    while (*p && *p != ' ' && wl < maxc) w[wl++] = *p++;
    while (*p && *p != ' ') p++;          // drop the part of a very long word
    w[wl] = 0;
    if (cl > 0 && cl + 1 + wl > maxc) { strcpy(lines[n++], cur); cur[0] = 0; cl = 0; if (n >= maxl) break; }
    if (cl > 0) { strcat(cur, " "); cl++; }
    strcat(cur, w); cl += wl;
  }
  if (cl > 0 && n < maxl) strcpy(lines[n++], cur);
  int y0 = (64 - n * lh) / 2 + (sz == 2 ? 0 : 1);
  for (int i = 0; i < n; i++) centerText(lines[i], y0 + i * lh, sz);
}

void drawPicScr() {
  if (cfg.hasImg && imgLoaded) display.drawBitmap(0, 0, imgBuf, 128, 64, WH, BK);
  else centerText("No picture yet", 28, 1);
}

void drawCodeScr() {
  centerText("Pairing code", 4, 1);
  centerText(CODE, 18, 3);
  centerText(WiFi.status() == WL_CONNECTED ? "WiFi connected" : "Connecting WiFi...", 48, 1);
  centerText("Type it in the app", 56, 1);
}

void renderFrame() {
  T = (millis() % 3600000UL) / 1000.0f;
  display.clearDisplay();
  display.setTextColor(WH);
  if (!ov.on || ov.screen == SC_NONE) { drawEyesScene(); return; }
  switch (ov.screen) {
    case SC_TIME: drawTimeScr(); break;
    case SC_WX:   drawWeatherScr(); break;
    case SC_CD:   drawCdScr(); break;
    case SC_NAME: drawNameScr(); break;
    case SC_TEXT: drawTextScr(ov.text); break;
    case SC_PIC:  drawPicScr(); break;
    default:      drawCodeScr();
  }
}

// ======================= TRANSITIONS =======================
void pushTransition(const uint8_t* from, const uint8_t* to) {
  uint8_t* buf = display.getBuffer();
  const int steps = 10;
  for (int i = 1; i <= steps; i++) {
    float t = (float)i / steps;
    t = 1.0f - (1.0f - t) * (1.0f - t);
    int s = (int)(SCREEN_WIDTH * t);
    for (int p = 0; p < SCREEN_HEIGHT / 8; p++) {
      uint8_t* row = buf + p * SCREEN_WIDTH;
      memcpy(row, from + p * SCREEN_WIDTH + s, SCREEN_WIDTH - s);
      memcpy(row + (SCREEN_WIDTH - s), to + p * SCREEN_WIDTH, s);
    }
    display.display();
    delay(18);
  }
}

void startOverlay(int eye, int anim, int screen, const char* text, uint32_t ms) {
  bool wasEyes = !ov.on || ov.screen == SC_NONE;
  renderFrame();
  memcpy(snapOld, display.getBuffer(), 1024);
  ov.on = true; ov.eye = eye; ov.anim = anim; ov.screen = screen;
  ov.until = millis() + ms;
  setStr(ov.text, sizeof ov.text, text);
  if (!(wasEyes && screen == SC_NONE)) {
    renderFrame();
    memcpy(snapNew, display.getBuffer(), 1024);
    pushTransition(snapOld, snapNew);
  }
}

void endOverlay() {
  bool wasEyes = ov.screen == SC_NONE;
  renderFrame();
  memcpy(snapOld, display.getBuffer(), 1024);
  ov.on = false;
  if (!wasEyes) {
    renderFrame();
    memcpy(snapNew, display.getBuffer(), 1024);
    pushTransition(snapOld, snapNew);
  }
}

// ======================= ACTIONS & TOUCH =======================
int nTotalMsgs() { return cfg.nMsgs + ((cfg.message && cfg.msg[0]) ? 1 : 0); }

const char* nextMsg() {
  int n = nTotalMsgs();
  if (!n) return "Hello!";
  int base = (cfg.message && cfg.msg[0]) ? 1 : 0;
  int i = msgIdx++ % n;
  return (base && i == 0) ? cfg.msg : cfg.msgs[i - base];
}

bool actionOk(int a) {
  if (a == A_TIME) return cfg.time;
  if (a == A_WX)   return cfg.weather;
  if (a == A_CD)   return cfg.countdown;
  if (a == A_MSG)  return nTotalMsgs() > 0 || true;
  return true;
}

void runAction(int a) {
  const uint32_t EYE_MS = 4000;
  switch (a) {
    case A_HAPPY:  startOverlay(2, -1, SC_NONE, "", EYE_MS); break;
    case A_SAD:    startOverlay(6, -1, SC_NONE, "", EYE_MS); break;
    case A_ANGRY:  startOverlay(5, -1, SC_NONE, "", EYE_MS); break;
    case A_GIGGLE: startOverlay(4, -1, SC_NONE, "", EYE_MS); break;
    case A_HEART:  startOverlay(7, -1, SC_NONE, "", EYE_MS); break;
    case A_SLEEPY: startOverlay(3, -1, SC_NONE, "", EYE_MS); break;
    case A_CAT:    startOverlay(8, -1, SC_NONE, "", EYE_MS); break;
    case A_ROBOT:  startOverlay(9, -1, SC_NONE, "", EYE_MS); break;
    case A_WINK:   startOverlay(-1, 1, SC_NONE, "", 4500); break;
    case A_DIZZY:  startOverlay(-1, 2, SC_NONE, "", EYE_MS); break;
    case A_MSG:    lastMsg = millis(); startOverlay(-1, -1, SC_TEXT, nextMsg(), 5000); break;
    case A_PIC:    startOverlay(-1, -1, SC_PIC, "", 6000); break;
    case A_TIME:   startOverlay(-1, -1, SC_TIME, "", SCREEN_MS); break;
    case A_WX:     startOverlay(-1, -1, SC_WX, "", SCREEN_MS); break;
    case A_CD:     startOverlay(-1, -1, SC_CD, "", SCREEN_MS); break;
  }
}

void nextAction() {
  if (cfg.nTaps == 0) { if (cfg.cute) runAction(A_GIGGLE); return; }
  for (int i = 0; i < cfg.nTaps; i++) {
    int a = cfg.taps[tapIdx % cfg.nTaps];
    tapIdx = (tapIdx + 1) % cfg.nTaps;
    if (actionOk(a)) { runAction(a); return; }
  }
}

bool tDown = false, holdFired = false;
uint32_t downSince = 0, lastEdge = 0, lastTapEnd = 0;
int tapCount = 0;

void pollTouch() {
  uint32_t now = millis();
  bool t = digitalRead(TOUCH_PIN) == HIGH;
  if (t != tDown && now - lastEdge > 30) {
    lastEdge = now; tDown = t;
    if (t) { downSince = now; holdFired = false; }
    else if (!holdFired) { tapCount++; lastTapEnd = now; }
  }
  if (tDown && !holdFired && now - downSince >= HOLD_MS) {
    holdFired = true; tapCount = 0;
    if (ov.on && ov.screen != SC_NONE) endOverlay();
    else if (cfg.sad) runAction(A_SAD);
  } else if (!tDown && tapCount > 0 && now - lastTapEnd >= TAP_GAP_MS) {
    int n = tapCount; tapCount = 0;
    if (n >= 3) { if (cfg.angry) runAction(A_ANGRY); }
    else nextAction();
  }
}

void autoEvents(uint32_t now) {
  if (ov.on || !cfgLoaded) return;
  bool hasName = cfg.showName && cfg.name[0];
  if (startupName) {
    startupName = false;
    if (hasName && cfg.nameMode == 0) { startOverlay(-1, -1, SC_NAME, "", 4000); return; }
  }
  if (hasName && cfg.nameMode == 1 && now - lastName > 300000UL) {
    lastName = now; startOverlay(-1, -1, SC_NAME, "", 4000); return;
  }
  if (nTotalMsgs() > 0 && now - lastMsg >= (uint32_t)cfg.every * 1000UL) runAction(A_MSG);
}

// ======================= WIFI + SETUP PORTAL =======================
void startWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  // WiFi.setTxPower(WIFI_POWER_8_5dBm);   // uncomment if your Super Mini struggles to connect
  WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
}

String esc(String s) {
  s.replace("&", "&amp;"); s.replace("\"", "&quot;"); s.replace("<", "&lt;");
  return s;
}

void runPortal() {
  WiFi.mode(WIFI_STA);
  int n = WiFi.scanNetworks();
  String opts;
  for (int i = 0; i < n && i < 15; i++) opts += "<option value=\"" + esc(WiFi.SSID(i)) + "\">";
  String ap = String("EyeBuddy-") + CODE;
  WiFi.mode(WIFI_AP);
  WiFi.softAP(ap.c_str());

  display.clearDisplay();
  display.setTextColor(WH);
  centerText("WiFi setup", 2, 1);
  centerText("Join this WiFi:", 16, 1);
  centerText(ap.c_str(), 28, 1);
  centerText("then open", 42, 1);
  centerText("192.168.4.1", 53, 1);
  display.display();

  WebServer web(80);
  bool saved = false;
  web.on("/", HTTP_GET, [&]() {
    String h = "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>"
               "<body style='font:16px system-ui;max-width:420px;margin:20px auto;padding:0 14px'>"
               "<h2>EyeBuddy setup</h2><p>Pairing code: <b>" + String(CODE) + "</b></p>"
               "<form method=post action=/save>"
               "<p>WiFi name (2.4 GHz)<br><input name=s list=n value=\"" + esc(wifiSsid) + "\" style='width:100%;padding:10px'></p>"
               "<datalist id=n>" + opts + "</datalist>"
               "<p>WiFi password<br><input name=p type=password style='width:100%;padding:10px'></p>"
               "<p>Server address<br><input name=u value=\"" + esc(serverUrl) + "\" style='width:100%;padding:10px'></p>"
               "<button style='padding:12px 20px'>Save and restart</button></form></body>";
    web.send(200, "text/html", h);
  });
  web.on("/save", HTTP_POST, [&]() {
    String s = web.arg("s"), p = web.arg("p"), u = web.arg("u");
    u.trim(); s.trim();
    while (u.endsWith("/")) u.remove(u.length() - 1);
    if (!s.length()) { web.send(400, "text/plain", "WiFi name is required"); return; }
    prefs.putString("ssid", s);
    prefs.putString("pass", p);
    if (u.length()) prefs.putString("srv", u);
    web.send(200, "text/html", "<body style='font:18px system-ui;padding:20px'>Saved. Your EyeBuddy is restarting.</body>");
    saved = true;
  });
  web.begin();
  while (!saved) { web.handleClient(); delay(5); }
  delay(800);
  showMsg2("Saved!", "Restarting...");
  delay(1200);
  ESP.restart();
}

// ======================= SETUP / LOOP =======================
void setup() {
  pinMode(TOUCH_PIN, INPUT);
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) { while (true) delay(1000); }
  display.setTextWrap(false);
  makeCode();

  prefs.begin("eyebuddy", false);
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  serverUrl = prefs.getString("srv", DEFAULT_SERVER);

  bool portal = !wifiSsid.length();
  if (digitalRead(TOUCH_PIN) == HIGH) {
    showMsg2("Keep holding for", "WiFi setup...");
    delay(1500);
    if (digitalRead(TOUCH_PIN) == HIGH) portal = true;
  }
  if (portal) runPortal();          // never returns: restarts after saving

  startWifi();
  configTime(0, 0, "pool.ntp.org", "time.google.com");
  randomSeed(analogRead(0));

  ov.on = true; ov.screen = SC_CODE; ov.until = millis() + 10000;   // show the pairing code first
  xTaskCreate(netTask, "net", 12288, nullptr, 1, nullptr);
}

void loop() {
  uint32_t now = millis();
  if (pending) applyNet();
  pollTouch();
  if (ov.on && (int32_t)(now - ov.until) >= 0) endOverlay();
  autoEvents(now);
  if (WiFi.status() != WL_CONNECTED && now - lastReconn > 20000UL) {
    lastReconn = now;
    WiFi.disconnect();
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  }
  renderFrame();
  display.display();
  delay(4);
}

/*
 * Buddy (EyeBuddy) firmware  -  ESP32-C3 Super Mini + SSD1306 128x64 OLED + touch sensor
 *
 * Libraries (Library Manager): Adafruit SSD1306, Adafruit GFX, ArduinoJson (v7)
 * Nothing else to install: the QR code generator is built into this file.
 * Board: "ESP32C3 Dev Module" (Super Mini), USB CDC On Boot: Enabled, ESP32 Arduino core 3.x
 *
 * FIRST START (WiFi setup with a QR code):
 *   1. Choose "Online" on the Buddy screen. A QR code appears on the OLED.
 *   2. Scan it with your phone's normal CAMERA app (or Google Lens). Your phone joins "Buddy-<code>".
 *   3. The setup page opens by itself (if not, open http://192.168.4.1). Pick your 2.4 GHz WiFi,
 *      type the password, tap Connect. Buddy tests the WiFi, saves it and restarts.
 *   4. On the website tap "Pair device" and enter the 6-character pairing code shown on Buddy.
 *   Change WiFi later: Menu > Settings > QR WiFi setup, or hold the touch sensor while plugging in power.
 *   Bluetooth setup (Android Chrome) is still available in Settings as a backup.
 *
 * Touch:  tap = next action from your list | 3+ quick taps = angry | hold = games menu
 */

#include <Wire.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ======================= CONFIG =======================
#define DEFAULT_SERVER "https://desk-buddy-5iss.onrender.com"   // your backend (can also be set in the setup page)
#define POLL_MS        8000UL                       // how often to ask the server for changes

#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDR 0x3C
#define SDA_PIN 8
#define SCL_PIN 9
#define TOUCH_PIN 4

#define LONG_MS 600
#define VLONG_MS 2000
#define MENU_TIMEOUT 30000
#define FRAME_MS 33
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
  uint8_t home = 1;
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
  const char* hm = s["home"] | "photo";
  c.home = !strcmp(hm,"eyes") ? 0 : (!strcmp(hm,"message") ? 2 : 1);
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
    prefs.putUChar("home", cfg.home);
    if (!cfg.hasImg) { imgLoaded = false; prefs.remove("photo"); }
    if (cfg.home == 2) prefs.putString("homeMsg", cfg.msg);
    if (!cfgLoaded) { cfgLoaded = true; startupName = true; lastMsg = lastName = millis(); }
  }
  if (nd.imgReady) { memcpy(imgBuf, nd.img, 1024); imgLoaded = true; prefs.putBytes("photo", imgBuf, 1024); }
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

extern const uint8_t photoBitmap[] PROGMEM;
void drawPicScr() {
  if (imgLoaded) display.drawBitmap(0, 0, imgBuf, 128, 64, WH, BK);
  else display.drawBitmap(0, 0, photoBitmap, 128, 64, WH, BK);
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
  if (!ov.on) {
    if (cfg.home == 1) { if (imgLoaded) display.drawBitmap(0,0,imgBuf,128,64,WH); else display.drawBitmap(0,0,photoBitmap,128,64,WH); }
    else if (cfg.home == 2) drawTextScr(cfg.msg[0] ? cfg.msg : "Hello!");
    else drawEyesScene();
    return;
  }
  if (ov.screen == SC_NONE) { drawEyesScene(); return; }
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

/* GAME ENGINE */
enum { S_HOME, S_MENU, S_DINO, S_FLAPPY, S_SHOOTER, S_CAR, S_BALL, S_PONG, S_STOPWATCH, S_TIMER, S_SETTINGS };
int state = S_HOME;

// ---------------------------------------------------------------
// Touch handling  (tap / long / very long)
// ---------------------------------------------------------------
bool tDown = false, swallow = false, longFlag = false, vlongFlag = false;
uint32_t tStart = 0;
bool evPress = false, evTap = false, evLong = false, evVLong = false;

void clearEvents() { evPress = evTap = evLong = evVLong = false; }

void updateTouch() {
  bool rPress = false, rRelease = false, rTap = false, rLong = false, rVLong = false;
  bool nowDown = (digitalRead(TOUCH_PIN) == HIGH);
  uint32_t t = millis();
  static bool raw = false; static uint32_t edge = 0;
  if (nowDown != raw) { raw = nowDown; edge = t; }
  if (t - edge < 25) nowDown = tDown;

  if (nowDown && !tDown) {
    tDown = true; tStart = t; longFlag = false; vlongFlag = false; rPress = true;
  } else if (!nowDown && tDown) {
    tDown = false; rRelease = true;
    if (!longFlag) rTap = true;
  }
  if (tDown) {
    uint32_t h = t - tStart;
    if (!longFlag && h >= LONG_MS)   { longFlag = true;  rLong = true; }
    if (!vlongFlag && h >= VLONG_MS) { vlongFlag = true; rVLong = true; }
  }

  // after a screen change, ignore the finger until it is released
  if (swallow) {
    if (rRelease) swallow = false;
    return;
  }
  evPress |= rPress; evTap |= rTap; evLong |= rLong; evVLong |= rVLong;
}

// ---------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------
float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

void printCentered(const char* s, int y, int size) {
  display.setTextSize(size);
  int w = strlen(s) * 6 * size;
  display.setCursor((SCREEN_WIDTH - w) / 2, y);
  display.print(s);
}

// shared game variables
int score = 0;
bool over = false;
uint32_t overAt = 0, readyUntil = 0;
int best[6] = {0, 0, 0, 0, 0, 0};

void endGame() {
  if (over) return;
  over = true; overAt = millis();
  int g = state - S_DINO;
  if (g >= 0 && g < 6 && score > best[g]) best[g] = score;
}

void hudScore() {
  char b[16];
  snprintf(b, sizeof b, "Score %d", score);
  int w = strlen(b) * 6;
  display.fillRect(128 - w - 3, 0, w + 3, 9, BLACK);
  display.setTextSize(1);
  display.setTextColor(WHITE);
  display.setCursor(128 - w, 0);
  display.print(b);
}

const char* gameNames[] = {"DINO RUN", "FLAPPY BIRD", "SPACE SHOOTER", "CAR RACING", "JUMPING BALL", "PING PONG"};
const char* gameHints[] = {"Tap = Jump", "Tap = Flap", "Tap = Fire", "Hold=Right Free=Left", "Tap = Turn around", "Hold=Up Release=Down"};

void drawReady(int g) {
  printCentered(gameNames[g], 8, 1);
  printCentered("GET READY", 24, 2);
  printCentered(gameHints[g], 50, 1);
}

void drawGameOver(int g) {
  char b[24];
  printCentered("GAME OVER", 4, 2);
  snprintf(b, sizeof b, "Score: %d", score);
  printCentered(b, 28, 2);
  snprintf(b, sizeof b, "Best: %d", best[g]);
  printCentered(b, 52, 1);
}

// ---------------------------------------------------------------
// PHOTO
// ---------------------------------------------------------------

void changeState(int s);
int sel = 0, menuTop = 0;

extern const uint8_t photoBitmap[] PROGMEM = {
  0xFB, 0xFF, 0xE0, 0x00, 0x07, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
  0xFB, 0xFF, 0xE0, 0x00, 0x01, 0xFD, 0xDD, 0xDD, 0xEE, 0xDD, 0xDD, 0xFB, 0xBD, 0xB6, 0xDB, 0x55,
  0xDF, 0xFF, 0xC1, 0x00, 0x00, 0xDF, 0xF7, 0xF7, 0xBF, 0xF7, 0xF7, 0xAF, 0xF7, 0xFF, 0xFD, 0xFF,
  0xFF, 0xEF, 0x80, 0x00, 0x00, 0x76, 0xDF, 0x7F, 0xF6, 0xDE, 0xDF, 0xFE, 0xDE, 0xDB, 0x57, 0xBB,
  0xFF, 0xFF, 0x80, 0x08, 0x00, 0x3F, 0xFD, 0xDB, 0x7F, 0xFF, 0xFD, 0xBF, 0xFF, 0xFF, 0xFE, 0xEE,
  0xFF, 0x7F, 0x80, 0x2A, 0xA0, 0x7E, 0xF7, 0xFF, 0xDB, 0x6B, 0x6F, 0xF6, 0xEB, 0x6D, 0xBB, 0xFF,
  0xFB, 0xFF, 0x80, 0x2A, 0x94, 0xF7, 0xBF, 0x6D, 0xFF, 0xFF, 0xFD, 0xDF, 0xBF, 0xFF, 0xEF, 0x5B,
  0xFF, 0xFF, 0x80, 0xB6, 0xA4, 0xFF, 0xF7, 0xFF, 0xF5, 0x6D, 0xB7, 0x7B, 0xFF, 0xDA, 0xFD, 0xFD,
  0xBF, 0xFF, 0xC0, 0xDA, 0xA8, 0x7B, 0x7D, 0xBC, 0x1F, 0xFF, 0xFF, 0xFE, 0xFE, 0xFF, 0xB7, 0xD7,
  0xFF, 0xFF, 0x81, 0xED, 0x52, 0xEF, 0xDF, 0xF0, 0x07, 0xB6, 0xDD, 0xDB, 0xF0, 0x1E, 0xFE, 0xFE,
  0xFF, 0xBF, 0xC4, 0x3D, 0xD4, 0xFE, 0xF6, 0xE0, 0x01, 0xFF, 0xF7, 0xFF, 0xA0, 0x03, 0xDB, 0xB7,
  0xFF, 0xFF, 0xC9, 0x06, 0x80, 0x7B, 0xFF, 0xC0, 0x20, 0xED, 0xDF, 0x6D, 0xE0, 0x01, 0xFE, 0xFD,
  0xFF, 0xFF, 0xC6, 0xC0, 0x40, 0xEF, 0xBB, 0x87, 0xD0, 0xFF, 0x7D, 0xFF, 0xC0, 0x00, 0xD7, 0xD7,
  0x7F, 0xFF, 0xE4, 0x0A, 0x16, 0xFF, 0xEF, 0x15, 0x6C, 0x6D, 0xF7, 0xB7, 0x80, 0x00, 0xFD, 0xFD,
  0xFB, 0xFF, 0xD7, 0xAF, 0x00, 0x6D, 0xFF, 0x1F, 0xB4, 0x7F, 0xDE, 0xFD, 0x00, 0x00, 0x77, 0x5F,
  0xEF, 0xBF, 0xC5, 0xB2, 0x52, 0xFF, 0x7A, 0x2B, 0xEA, 0x5B, 0x7F, 0xDF, 0x00, 0x00, 0x7F, 0xF5,
  0xFE, 0xFE, 0xF7, 0xEF, 0x6C, 0xED, 0xEE, 0x36, 0xB5, 0x3F, 0xF5, 0xF7, 0x1C, 0x10, 0x2A, 0xDF,
  0xB7, 0xF6, 0xD3, 0x9E, 0x38, 0xFF, 0xFB, 0x1F, 0xBE, 0x36, 0xDF, 0x5E, 0x17, 0xD4, 0x3F, 0xF6,
  0x91, 0x5B, 0xE5, 0x73, 0x5C, 0xD6, 0xDE, 0x2F, 0xB8, 0xBF, 0xFB, 0xF6, 0x2E, 0xD4, 0x3B, 0x5F,
  0xF6, 0xFD, 0xFB, 0x70, 0x48, 0xFF, 0xFA, 0x71, 0xA1, 0x3B, 0x6E, 0xBA, 0x61, 0xAA, 0x7F, 0xF5,
  0xBD, 0x7B, 0xFA, 0x02, 0x09, 0xDB, 0x6F, 0x54, 0x64, 0x9F, 0xFB, 0xD6, 0x14, 0xB4, 0x6A, 0xBF,
  0xBB, 0xFD, 0xF9, 0x1D, 0x05, 0xFF, 0xFB, 0x6A, 0x88, 0x16, 0xAE, 0xB9, 0x4E, 0x40, 0x7F, 0xEA,
  0x7E, 0xAF, 0xFD, 0xEF, 0xAB, 0x6D, 0xAE, 0x01, 0x09, 0xAF, 0xFB, 0xD6, 0x73, 0x38, 0xED, 0x7F,
  0x9D, 0x5D, 0xD4, 0xB6, 0xB3, 0xFF, 0x7A, 0x5A, 0xAE, 0xBB, 0x6D, 0x6D, 0x4C, 0xB4, 0xFB, 0xD5,
  0xEF, 0x7F, 0x68, 0xD9, 0x47, 0x6B, 0xEF, 0x6F, 0x67, 0x6F, 0xDE, 0xB5, 0x75, 0x92, 0xDF, 0x7F,
  0xB7, 0xFD, 0xCE, 0x75, 0x27, 0xFE, 0xFD, 0xBE, 0xFA, 0xBF, 0x75, 0xD6, 0xBB, 0xAA, 0xED, 0xD5,
  0xDB, 0x57, 0x2A, 0x3F, 0xC1, 0xDF, 0xDC, 0x75, 0x57, 0x81, 0xFB, 0x6A, 0xAC, 0xA8, 0xFB, 0xFF,
  0xAF, 0xF8, 0x4D, 0x9D, 0x04, 0x7F, 0x80, 0x3F, 0xFA, 0xC0, 0x36, 0xB6, 0xD5, 0x3B, 0xAE, 0xAB,
  0xF9, 0xE9, 0x4A, 0x81, 0x12, 0x38, 0x00, 0x2A, 0xD3, 0x80, 0x1F, 0xDA, 0x67, 0x4B, 0xFB, 0xFD,
  0x7F, 0x4B, 0xAD, 0x60, 0x24, 0x90, 0x00, 0x1D, 0x55, 0x02, 0x06, 0x57, 0x5F, 0x11, 0xAF, 0x57,
  0x3B, 0xD8, 0xB4, 0xA8, 0x04, 0x44, 0x10, 0x1F, 0xAF, 0x08, 0x03, 0xF8, 0x72, 0xAC, 0xFB, 0xFB,
  0x0A, 0x2B, 0x9C, 0xAA, 0xAB, 0xDA, 0x01, 0x07, 0xF4, 0x00, 0x20, 0x01, 0x1D, 0x45, 0x3D, 0x5D,
  0x2B, 0x64, 0x24, 0x52, 0x44, 0x53, 0x80, 0x02, 0xFD, 0x20, 0x80, 0x05, 0x9F, 0x64, 0xB7, 0xEF,
  0x16, 0xC9, 0xB6, 0x08, 0x8A, 0x4A, 0x40, 0x83, 0x6A, 0x00, 0x00, 0x7A, 0x8A, 0x30, 0xBA, 0xB5,
  0x17, 0x2E, 0x94, 0x42, 0x11, 0x90, 0xA2, 0x11, 0x16, 0x04, 0x00, 0xC9, 0x61, 0x76, 0x5F, 0xFF,
  0x0A, 0x64, 0x0E, 0x91, 0x34, 0x5B, 0x40, 0x01, 0x54, 0x40, 0x83, 0xED, 0xAA, 0x36, 0x2A, 0xAA,
  0x09, 0xA5, 0xE9, 0x4A, 0x75, 0x8A, 0xB0, 0x00, 0xD4, 0x02, 0x07, 0xE4, 0xA4, 0x7E, 0x5F, 0xFF,
  0x0D, 0x1D, 0x08, 0x2D, 0xC1, 0x72, 0x51, 0x04, 0xEC, 0x10, 0x0F, 0xF6, 0x51, 0x3C, 0x7A, 0xAB,
  0x0A, 0xC4, 0x6B, 0x2A, 0xCC, 0x1A, 0x40, 0x20, 0x38, 0x40, 0x3F, 0xF7, 0x05, 0x7E, 0xBF, 0xFD,
  0x0B, 0x49, 0xC9, 0xC7, 0xAB, 0xC3, 0xD0, 0x80, 0x38, 0x04, 0x3F, 0xF9, 0xEA, 0xFD, 0xF5, 0x57,
  0x0D, 0x1D, 0x09, 0x23, 0x00, 0xB8, 0x52, 0x05, 0x11, 0x10, 0x7E, 0xFE, 0xB8, 0xFF, 0xFF, 0xFD,
  0x2A, 0x60, 0x2F, 0x64, 0x5C, 0x97, 0x20, 0x10, 0x00, 0x41, 0x7F, 0xFF, 0x4B, 0xFE, 0xDD, 0x57,
  0x91, 0x25, 0x49, 0x34, 0xCB, 0x93, 0x98, 0x40, 0x84, 0x04, 0x77, 0xFF, 0xD7, 0xFB, 0xEE, 0xFD,
  0x5B, 0x6D, 0x09, 0x20, 0x42, 0x34, 0x60, 0x0A, 0x21, 0x40, 0x7F, 0xFF, 0xFF, 0xFF, 0x7E, 0x6F,
  0x0C, 0x21, 0x2B, 0x66, 0xBC, 0x96, 0x09, 0x00, 0x12, 0x12, 0x7F, 0xFF, 0xFF, 0xFF, 0xAE, 0x7B,
  0x33, 0x45, 0x01, 0x04, 0x82, 0x61, 0x30, 0x29, 0x40, 0x40, 0x6F, 0x7F, 0xFF, 0xF6, 0xFA, 0x3D,
  0x08, 0x24, 0x9D, 0x64, 0xB9, 0x0B, 0xA0, 0x80, 0x09, 0x08, 0x7D, 0xFF, 0xFF, 0xDE, 0x6E, 0x37,
  0x86, 0x26, 0x29, 0x0D, 0x16, 0x60, 0x10, 0x0A, 0x90, 0x22, 0xFF, 0xFF, 0xFE, 0xBD, 0x6E, 0x9D,
  0x5B, 0xA0, 0x08, 0x48, 0x92, 0x55, 0xA2, 0x40, 0x01, 0x00, 0x7F, 0xFF, 0xF4, 0xAD, 0x3E, 0x3F,
  0x4A, 0x44, 0x59, 0x4D, 0xB4, 0x45, 0x20, 0x12, 0x48, 0x48, 0x7B, 0xFF, 0xC5, 0xBA, 0xA8, 0x95,
  0x4E, 0x89, 0x01, 0x08, 0x08, 0xA0, 0x51, 0x40, 0x24, 0x82, 0xFD, 0xFC, 0xAF, 0x69, 0x59, 0x1B,
  0x3A, 0x60, 0x5B, 0x09, 0xAC, 0x06, 0x20, 0x15, 0x00, 0x20, 0x5E, 0xED, 0x54, 0x7A, 0xEC, 0xDD,
  0x82, 0x48, 0x00, 0x28, 0xAB, 0x11, 0x62, 0x80, 0x52, 0x08, 0xFD, 0xFD, 0xF4, 0x55, 0x34, 0x16,
  0x59, 0x44, 0x92, 0x49, 0x20, 0x89, 0x40, 0x25, 0x08, 0xA0, 0xDD, 0xBD, 0xE3, 0x75, 0xDC, 0xDB,
  0x1E, 0x54, 0xC8, 0x09, 0x38, 0x29, 0x52, 0x00, 0x20, 0x01, 0x6E, 0xFB, 0x0A, 0xEE, 0xAE, 0x16,
  0xA3, 0x48, 0x11, 0x49, 0x41, 0x03, 0x40, 0x90, 0x00, 0x09, 0xFB, 0xFA, 0x0F, 0x40, 0xAA, 0x6D,
  0x10, 0x68, 0x48, 0x29, 0x28, 0x28, 0x10, 0x02, 0x81, 0x21, 0xBD, 0xD9, 0xFB, 0xD2, 0x92, 0xAF,
  0x5F, 0x00, 0x42, 0xC1, 0x20, 0x0A, 0xC1, 0x10, 0x10, 0x01, 0xFE, 0xFA, 0xF4, 0xC9, 0x95, 0xA1,
  0x52, 0x6A, 0x10, 0x59, 0x29, 0x2A, 0x40, 0x40, 0x00, 0x81, 0xFF, 0x6A, 0xDB, 0xD0, 0x5A, 0xAA,
  0x4A, 0x40, 0x42, 0x19, 0x20, 0x8A, 0xC0, 0x05, 0x24, 0x10, 0x73, 0xFB, 0xBC, 0xD5, 0x55, 0x44,
  0x2A, 0xC8, 0x48, 0x41, 0x49, 0x22, 0x40, 0x90, 0x00, 0x00, 0x00, 0xFD, 0x42, 0x2C, 0xE6, 0xA5,
  0x92, 0x48, 0x03, 0x25, 0x24, 0x19, 0x40, 0x00, 0x94, 0x80, 0x0A, 0x0A, 0xAD, 0xAB, 0x0D, 0x11,
  0x4A, 0x00, 0xDA, 0x48, 0x22, 0x12, 0x40, 0x48, 0x00, 0x09, 0x55, 0xF5, 0xAA, 0xAD, 0x9C, 0x6A,
  0x6D, 0x24, 0x02, 0x55, 0x48, 0x66, 0x81, 0x02, 0x49, 0x00, 0x16, 0x96, 0xAA, 0xB2, 0x92, 0x94,
};



// ---------------------------------------------------------------
// MENU
// ---------------------------------------------------------------
const char* items[] = {"Dino Run", "Flappy Bird", "Space Shooter", "Car Racing",
                       "Jumping Ball", "Ping Pong", "Stopwatch", "Timer", "Back to Home", "Settings"};
#define N_ITEMS 10
#define VISIBLE 6
uint32_t menuLast = 0;

void menuFrame() {
  uint32_t now = millis();
  if (evTap)  { sel = (sel + 1) % N_ITEMS; menuLast = now; }
  if (evLong) {
    if (sel == 8) changeState(S_HOME);
    else if (sel == 9) changeState(S_SETTINGS);
    else changeState(S_DINO + sel);
    return;
  }
  if (now - menuLast > MENU_TIMEOUT) { changeState(S_HOME); return; }

  if (sel < menuTop) menuTop = sel;
  if (sel >= menuTop + VISIBLE) menuTop = sel - VISIBLE + 1;

  display.setTextSize(1);
  for (int r = 0; r < VISIBLE; r++) {
    int idx = menuTop + r;
    if (idx >= N_ITEMS) break;
    int y = 2 + r * 10;
    if (idx == sel) {
      display.fillRect(0, y - 2, 122, 10, WHITE);
      display.setTextColor(BLACK);
    } else {
      display.setTextColor(WHITE);
    }
    display.setCursor(5, y - 1);
    display.print(items[idx]);
  }
  display.setTextColor(WHITE);
  // scroll bar
  display.drawRect(124, 0, 4, 64, WHITE);
  int th = 64 * VISIBLE / N_ITEMS;
  int ty = (64 - th) * menuTop / (N_ITEMS - VISIBLE);
  display.fillRect(125, ty, 2, th, WHITE);
}

// ---------------------------------------------------------------
// GAME 1 : DINO RUN   (tap = jump)
// ---------------------------------------------------------------
#define GROUND_Y 56
struct Cactus { float x; uint8_t w, h; bool on; };
Cactus cac[3];
float dinoY, dinoV, dSpeed, dDist, dGap, dScore;
uint32_t dFrame;

void dinoInit() {
  for (int i = 0; i < 3; i++) cac[i].on = false;
  dinoY = 0; dinoV = 0; dSpeed = 3; dDist = 0; dGap = 90; dScore = 0; dFrame = 0;
}

void dinoFrame() {
  dFrame++;
  if (evPress && dinoY <= 0) dinoV = 7.2f;
  dinoY += dinoV;
  dinoV -= 0.75f;
  if (dinoY < 0) { dinoY = 0; dinoV = 0; }

  dScore += dSpeed / 18.0f;
  score = (int)dScore;
  dSpeed = 3.0f + score * 0.02f;
  if (dSpeed > 5.0f) dSpeed = 5.0f;

  dDist += dSpeed;
  if (dDist >= dGap) {
    for (int i = 0; i < 3; i++) {
      if (!cac[i].on) {
        cac[i].on = true; cac[i].x = 128;
        cac[i].w = random(5, 11); cac[i].h = random(10, 19);
        break;
      }
    }
    dDist = 0; dGap = random(95, 170);
  }

  for (int i = 0; i < 3; i++) {
    if (!cac[i].on) continue;
    cac[i].x -= dSpeed;
    if (cac[i].x + cac[i].w < 0) { cac[i].on = false; continue; }
    if (cac[i].x < 14 + 10 - 2 && cac[i].x + cac[i].w > 14 + 2 && dinoY < cac[i].h - 2) endGame();
  }

  // draw
  display.drawFastHLine(0, GROUND_Y, 128, WHITE);
  for (int i = 0; i < 3; i++) {
    if (!cac[i].on) continue;
    int x = (int)cac[i].x, top = GROUND_Y - cac[i].h;
    display.fillRect(x, top, cac[i].w, cac[i].h, WHITE);
    if (cac[i].w >= 7) {
      display.fillRect(x - 2, top + 4, 2, 4, WHITE);
      display.fillRect(x + cac[i].w, top + 6, 2, 4, WHITE);
    }
  }
  int top = (int)(GROUND_Y - 12 - dinoY);
  display.fillRect(14, top, 10, 8, WHITE);
  display.fillRect(12, top + 3, 2, 2, WHITE);
  display.drawPixel(21, top + 2, BLACK);
  bool air = dinoY > 0;
  bool step = (dFrame / 4) % 2;
  display.fillRect(15, top + 8, 3, (air || step) ? 4 : 2, WHITE);
  display.fillRect(20, top + 8, 3, (air || !step) ? 4 : 2, WHITE);
  hudScore();
}

// ---------------------------------------------------------------
// GAME 2 : FLAPPY BIRD   (tap = flap)
// ---------------------------------------------------------------
#define BIRD_X   30
#define PIPE_W   12
#define PIPE_GAP 26
struct Pipe { float x; int gapY; bool passed; };
Pipe pipes[3];
float fy, fv;
bool fStarted;

void flappyInit() {
  fy = 28; fv = 0; fStarted = false;
  for (int i = 0; i < 3; i++) {
    pipes[i].x = 140 + i * 60;
    pipes[i].gapY = random(6, 33);
    pipes[i].passed = false;
  }
}

void flappyFrame() {
  if (!fStarted) {
    if (evPress) { fStarted = true; fv = -3.2f; }
    fy = 28 + sin(millis() / 200.0f) * 3;
  } else {
    if (evPress) fv = -3.2f;
    fv += 0.28f;
    fy += fv;
    if (fy < 3) { fy = 3; fv = 0; }
    if (fy + 3 >= 64) endGame();

    for (int i = 0; i < 3; i++) {
      pipes[i].x -= 2;
      if (pipes[i].x + PIPE_W < 0) {
        float maxX = 0;
        for (int j = 0; j < 3; j++) if (pipes[j].x > maxX) maxX = pipes[j].x;
        pipes[i].x = maxX + 60;
        pipes[i].gapY = random(6, 33);
        pipes[i].passed = false;
      }
      if (!pipes[i].passed && pipes[i].x + PIPE_W < BIRD_X - 3) { pipes[i].passed = true; score++; }
      if (BIRD_X + 3 > pipes[i].x && BIRD_X - 3 < pipes[i].x + PIPE_W &&
          (fy - 3 < pipes[i].gapY || fy + 3 > pipes[i].gapY + PIPE_GAP)) endGame();
    }
  }

  for (int i = 0; i < 3; i++) {
    int x = (int)pipes[i].x, g = pipes[i].gapY;
    display.fillRect(x, 0, PIPE_W, g, WHITE);
    display.fillRect(x - 1, g - 4, PIPE_W + 2, 4, WHITE);
    display.fillRect(x, g + PIPE_GAP, PIPE_W, 64 - g - PIPE_GAP, WHITE);
    display.fillRect(x - 1, g + PIPE_GAP, PIPE_W + 2, 4, WHITE);
    display.drawFastVLine(x + 3, 1, g - 5 > 0 ? g - 5 : 0, BLACK);
    display.drawFastVLine(x + 3, g + PIPE_GAP + 5, 64 - g - PIPE_GAP - 6, BLACK);
  }
  display.fillCircle(BIRD_X, (int)fy, 4, BLACK);
  display.fillCircle(BIRD_X, (int)fy, 3, WHITE);
  display.drawPixel(BIRD_X + 1, (int)fy - 1, BLACK);
  hudScore();
}

// ---------------------------------------------------------------
// GAME 3 : SPACE SHOOTER   (ship sweeps left-right, tap = fire)
// ---------------------------------------------------------------
struct Bullet { float x, y; bool on; };
struct Enemy  { float x, y; bool on; };
Bullet bl[4];
Enemy  en[6];
float shipX, spawnEvery;
int shipDir;
uint32_t lastSpawn;

void shooterInit() {
  shipX = 64; shipDir = 1; spawnEvery = 1300; lastSpawn = millis();
  for (int i = 0; i < 4; i++) bl[i].on = false;
  for (int i = 0; i < 6; i++) en[i].on = false;
}

void shooterFrame() {
  uint32_t now = millis();
  shipX += shipDir * 1.7f;
  if (shipX < 5)   { shipX = 5;   shipDir = 1; }
  if (shipX > 122) { shipX = 122; shipDir = -1; }

  if (evPress) {
    for (int i = 0; i < 4; i++) if (!bl[i].on) { bl[i].on = true; bl[i].x = shipX; bl[i].y = 52; break; }
  }

  if (now - lastSpawn >= (uint32_t)spawnEvery) {
    lastSpawn = now;
    spawnEvery -= 20; if (spawnEvery < 500) spawnEvery = 500;
    for (int i = 0; i < 6; i++) if (!en[i].on) { en[i].on = true; en[i].x = random(6, 123); en[i].y = -6; break; }
  }

  float eSpeed = 0.55f + score * 0.015f;
  if (eSpeed > 1.4f) eSpeed = 1.4f;

  for (int i = 0; i < 4; i++) if (bl[i].on) { bl[i].y -= 4; if (bl[i].y < -4) bl[i].on = false; }
  for (int i = 0; i < 6; i++) if (en[i].on) { en[i].y += eSpeed; if (en[i].y + 6 >= 55) endGame(); }

  for (int b = 0; b < 4; b++) {
    if (!bl[b].on) continue;
    for (int e = 0; e < 6; e++) {
      if (!en[e].on) continue;
      if (bl[b].x + 1 >= en[e].x - 4 && bl[b].x - 1 <= en[e].x + 4 &&
          bl[b].y <= en[e].y + 6 && bl[b].y + 4 >= en[e].y) {
        bl[b].on = false; en[e].on = false; score++;
        break;
      }
    }
  }

  // draw
  int sx = (int)shipX;
  display.fillTriangle(sx - 4, 62, sx + 4, 62, sx, 55, WHITE);
  for (int i = 0; i < 4; i++) if (bl[i].on) display.fillRect((int)bl[i].x - 1, (int)bl[i].y, 2, 4, WHITE);
  for (int i = 0; i < 6; i++) {
    if (!en[i].on) continue;
    int x = (int)en[i].x, y = (int)en[i].y;
    display.fillRect(x - 4, y, 9, 4, WHITE);
    display.fillRect(x - 3, y + 4, 2, 2, WHITE);
    display.fillRect(x + 2, y + 4, 2, 2, WHITE);
    display.drawPixel(x - 2, y + 1, BLACK);
    display.drawPixel(x + 2, y + 1, BLACK);
  }
  hudScore();
}

// ---------------------------------------------------------------
// GAME 4 : CAR RACING   (hold = move right, release = move left)
// ---------------------------------------------------------------
#define ROAD_L 34
#define ROAD_R 94
#define CAR_W  10
#define CAR_H  16
#define PCAR_Y 46
struct ECar { float y; uint8_t lane; bool on; };
ECar ec[4];
float carX, cSpeed, cDist, cGap, roadOff;

void carInit() {
  carX = 59; cSpeed = 3; cDist = 0; cGap = 50; roadOff = 0;
  for (int i = 0; i < 4; i++) ec[i].on = false;
}

void drawCar(int x, int y, bool player) {
  if (player) {
    display.fillRect(x, y, CAR_W, CAR_H, WHITE);
    display.fillRect(x + 2, y + 3, 6, 4, BLACK);
    display.fillRect(x + 2, y + 11, 6, 2, BLACK);
  } else {
    display.drawRect(x, y, CAR_W, CAR_H, WHITE);
    display.fillRect(x + 2, y + 8, 6, 4, WHITE);
  }
}

void carFrame() {
  carX += tDown ? 2.4f : -2.4f;
  carX = clampf(carX, ROAD_L + 2, ROAD_R - 2 - CAR_W);

  cSpeed = 3.0f + score * 0.05f;
  if (cSpeed > 5.5f) cSpeed = 5.5f;
  roadOff += cSpeed;

  cDist += cSpeed;
  if (cDist >= cGap) {
    for (int i = 0; i < 4; i++) {
      if (!ec[i].on) { ec[i].on = true; ec[i].y = -CAR_H; ec[i].lane = random(0, 3); break; }
    }
    cDist = 0; cGap = random(55, 95);
  }

  for (int i = 0; i < 4; i++) {
    if (!ec[i].on) continue;
    ec[i].y += cSpeed;
    if (ec[i].y > 64) { ec[i].on = false; score++; continue; }
    float ex = ROAD_L + 5 + ec[i].lane * 20;
    if (ex < carX + CAR_W - 1 && ex + CAR_W > carX + 1 &&
        ec[i].y + CAR_H - 1 > PCAR_Y + 1 && ec[i].y + 1 < PCAR_Y + CAR_H) endGame();
  }

  // draw road
  display.drawFastVLine(ROAD_L, 0, 64, WHITE);
  display.drawFastVLine(ROAD_L - 2, 0, 64, WHITE);
  display.drawFastVLine(ROAD_R, 0, 64, WHITE);
  display.drawFastVLine(ROAD_R + 2, 0, 64, WHITE);
  int off = (int)roadOff % 16;
  for (int y = -16 + off; y < 64; y += 16) {
    display.drawFastVLine(54, y, 8, WHITE);
    display.drawFastVLine(74, y, 8, WHITE);
  }
  for (int i = 0; i < 4; i++) if (ec[i].on) drawCar(ROAD_L + 5 + ec[i].lane * 20, (int)ec[i].y, false);
  drawCar((int)carX, PCAR_Y, true);

  // score on the left side
  display.setTextSize(1);
  display.setCursor(0, 2);
  display.print("SCORE");
  display.setTextSize(score < 100 ? 2 : 1);
  display.setCursor(0, 14);
  display.print(score);
}

// ---------------------------------------------------------------
// GAME 5 : JUMPING BALL   (ball bounces by itself, tap = change direction)
// ---------------------------------------------------------------
#define PLAT_W 22
struct Plat { float x, y; };
Plat pl[6];
float jx, jy, jvx, jvy, scrollAcc;

void ballInit() {
  pl[0].x = 40; pl[0].y = 58;
  for (int i = 1; i < 6; i++) {
    pl[i].y = pl[i - 1].y - random(16, 27);
    pl[i].x = clampf(pl[i - 1].x + random(-40, 41), 0, 128 - PLAT_W);
  }
  jx = 51; jy = 52; jvx = 1.6f; jvy = -4.2f; scrollAcc = 0;
}

void ballFrame() {
  if (evPress) jvx = -jvx;

  float prevBottom = jy + 3;
  jvy += 0.25f;
  jy += jvy;
  jx += jvx;
  if (jx < 0)    jx += 128;
  if (jx >= 128) jx -= 128;

  if (jvy > 0) {
    float bottom = jy + 3;
    for (int i = 0; i < 6; i++) {
      if (prevBottom <= pl[i].y + 2 && bottom >= pl[i].y &&
          jx + 3 > pl[i].x && jx - 3 < pl[i].x + PLAT_W) {
        jvy = -4.2f; jy = pl[i].y - 3;
        break;
      }
    }
  }

  // scroll the world down when the ball goes high
  if (jy < 22) {
    float d = 22 - jy;
    jy = 22;
    for (int i = 0; i < 6; i++) pl[i].y += d;
    scrollAcc += d;
    score = (int)(scrollAcc / 6);
  }

  // recycle platforms that left the bottom
  for (int i = 0; i < 6; i++) {
    if (pl[i].y > 66) {
      int t = 0;
      for (int j = 0; j < 6; j++) if (pl[j].y < pl[t].y) t = j;
      pl[i].y = pl[t].y - random(16, 27);
      pl[i].x = clampf(pl[t].x + random(-40, 41), 0, 128 - PLAT_W);
    }
  }

  if (jy > 68) endGame();

  for (int i = 0; i < 6; i++) display.fillRect((int)pl[i].x, (int)pl[i].y, PLAT_W, 3, WHITE);
  display.fillCircle((int)jx, (int)jy, 3, WHITE);
  if (jx < 4)   display.fillCircle((int)jx + 128, (int)jy, 3, WHITE);
  if (jx > 124) display.fillCircle((int)jx - 128, (int)jy, 3, WHITE);
  hudScore();
}

// ---------------------------------------------------------------
// GAME 6 : PING PONG   (hold = paddle up, release = paddle down)
// ---------------------------------------------------------------
#define PAD_H 16
#define PAD_W 3
#define PX    3
#define AX    122
float pY, aY, pbx, pby, pvx, pvy;
uint32_t serveAt;

void pongServe(float spd) {
  pbx = 64; pby = random(14, 48);
  pvx = spd;
  pvy = (random(0, 2) ? 1 : -1) * (1.0f + random(0, 10) / 10.0f);
  serveAt = millis() + 700;
}

void pongInit() {
  pY = 24; aY = 24;
  pongServe(2.6f);
}

void pongFrame() {
  pY += tDown ? -2.6f : 2.6f;
  pY = clampf(pY, 0, 64 - PAD_H);

  // simple AI (speed limited, so it can miss)
  float target = (pvx > 0) ? (pby - PAD_H / 2) : 24;
  target = clampf(target, 0, 64 - PAD_H);
  float d = target - aY;
  if (d > 1.7f) aY += 1.7f; else if (d < -1.7f) aY -= 1.7f; else aY = target;

  if (millis() >= serveAt) {
    pbx += pvx;
    pby += pvy;
    if (pby <= 0)  { pby = 0;  pvy = -pvy; }
    if (pby >= 61) { pby = 61; pvy = -pvy; }

    // player paddle
    if (pvx < 0 && pbx <= PX + PAD_W && pbx + 3 >= PX && pby + 3 >= pY && pby <= pY + PAD_H) {
      pbx = PX + PAD_W + 1;
      pvx = -pvx * 1.05f; if (pvx > 5.0f) pvx = 5.0f;
      pvy = (((pby + 1.5f) - (pY + PAD_H / 2)) / (PAD_H / 2)) * 3.0f;
      score++;
    }
    // AI paddle
    if (pvx > 0 && pbx + 3 >= AX && pbx <= AX + PAD_W && pby + 3 >= aY && pby <= aY + PAD_H) {
      pbx = AX - 4;
      pvx = -pvx;
      pvy = (((pby + 1.5f) - (aY + PAD_H / 2)) / (PAD_H / 2)) * 3.0f;
    }
    // AI missed -> bonus points, new serve
    if (pbx >= 128) {
      score += 3;
      float s = fabsf(pvx) * 0.8f; if (s < 2.6f) s = 2.6f;
      pongServe(s);
    }
    // player missed -> out
    if (pbx + 3 < 0) endGame();
  }

  for (int y = 0; y < 64; y += 6) display.drawFastVLine(64, y, 3, WHITE);
  display.fillRect(PX, (int)pY, PAD_W, PAD_H, WHITE);
  display.fillRect(AX, (int)aY, PAD_W, PAD_H, WHITE);
  display.fillRect((int)pbx, (int)pby, 3, 3, WHITE);

  char b[8];
  snprintf(b, sizeof b, "%d", score);
  int w = strlen(b) * 6;
  display.fillRect(64 - w / 2 - 2, 0, w + 4, 9, BLACK);
  display.setTextSize(1);
  display.setCursor(64 - w / 2, 0);
  display.print(b);
}

// ---------------------------------------------------------------
// STOPWATCH
// ---------------------------------------------------------------
bool swRun;
uint32_t swStart, swAcc;

void stopwatchInit() { swRun = false; swStart = 0; swAcc = 0; }

void stopwatchFrame() {
  uint32_t now = millis();
  if (evVLong) { changeState(S_MENU); return; }
  if (evTap) {
    if (swRun) { swAcc += now - swStart; swRun = false; }
    else       { swStart = now; swRun = true; }
  }
  if (evLong) { swRun = false; swAcc = 0; }

  uint32_t ms = swAcc + (swRun ? (now - swStart) : 0);
  unsigned m  = (unsigned)((ms / 60000UL) % 100);
  unsigned s  = (unsigned)((ms / 1000UL) % 60);
  unsigned cs = (unsigned)((ms / 10UL) % 100);
  char buf[16];
  snprintf(buf, sizeof buf, "%02u:%02u.%02u", m, s, cs);

  display.setTextSize(1);
  display.setCursor(0, 0);  display.print("STOPWATCH");
  display.setCursor(86, 0); display.print(swRun ? "RUNNING" : "STOPPED");
  printCentered(buf, 20, 2);
  display.setTextSize(1);
  display.setCursor(0, 44); display.print("Tap: start/stop");
  display.setCursor(0, 54); display.print("Hold: reset  2s: menu");
}

// ---------------------------------------------------------------
// TIMER
// ---------------------------------------------------------------
enum { T_SET, T_RUN, T_PAUSE, T_DONE };
const int presets[] = {1, 2, 3, 5, 10, 15, 20, 30, 45, 60};
#define N_PRE 10
int tState, pIdx;
uint32_t tEnd, tLeft;

void timerInit() { tState = T_SET; pIdx = 3; tEnd = 0; tLeft = 0; }

void timerFrame() {
  uint32_t now = millis();
  if (evVLong) { changeState(S_MENU); return; }

  uint32_t shown = 0;
  switch (tState) {
    case T_SET:
      shown = presets[pIdx] * 60000UL;
      if (evTap) pIdx = (pIdx + 1) % N_PRE;
      if (evLong) { tLeft = presets[pIdx] * 60000UL; tEnd = now + tLeft; tState = T_RUN; }
      break;
    case T_RUN:
      if (now >= tEnd) { tState = T_DONE; break; }
      shown = tEnd - now;
      if (evTap)  { tLeft = tEnd - now; tState = T_PAUSE; }
      if (evLong) { tState = T_SET; }
      break;
    case T_PAUSE:
      shown = tLeft;
      if (evTap)  { tEnd = now + tLeft; tState = T_RUN; }
      if (evLong) { tState = T_SET; }
      break;
    case T_DONE:
      if (evTap || evLong) tState = T_SET;
      break;
  }

  unsigned secs = (unsigned)((shown + 999) / 1000);
  char buf[12];
  snprintf(buf, sizeof buf, "%02u:%02u", secs / 60, secs % 60);

  if (tState == T_DONE) {
    bool inv = (now / 400) % 2;
    if (inv) display.fillRect(0, 0, 128, 64, WHITE);
    display.setTextColor(inv ? BLACK : WHITE);
    printCentered("TIME UP!", 14, 2);
    printCentered("Tap: back", 46, 1);
    display.setTextColor(WHITE);
    return;
  }

  display.setTextSize(1);
  display.setCursor(0, 0);  display.print("TIMER");
  const char* st = (tState == T_SET) ? "SET TIME" : (tState == T_RUN ? "RUNNING" : "PAUSED");
  display.setCursor(128 - strlen(st) * 6, 0); display.print(st);
  printCentered(buf, 16, 3);
  display.setTextSize(1);
  if (tState == T_SET) {
    display.setCursor(0, 44); display.print("Tap: change time");
    display.setCursor(0, 54); display.print("Hold: start  2s: menu");
  } else {
    display.setCursor(0, 44); display.print(tState == T_RUN ? "Tap: pause" : "Tap: resume");
    display.setCursor(0, 54); display.print("Hold: cancel 2s: menu");
  }
}

// ---------------------------------------------------------------
// State machine
// ---------------------------------------------------------------
int settingsSel = 0;
void changeState(int s) {
  state = s;
  swallow = tDown;
  clearEvents();
  over = false;
  score = 0;
  if (s >= S_DINO && s <= S_PONG) readyUntil = millis() + 1500;

  switch (s) {
    case S_SETTINGS: settingsSel = 0; break;
    case S_MENU:      menuLast = millis(); break;
    case S_DINO:      dinoInit();      break;
    case S_FLAPPY:    flappyInit();    break;
    case S_SHOOTER:   shooterInit();   break;
    case S_CAR:       carInit();       break;
    case S_BALL:      ballInit();      break;
    case S_PONG:      pongInit();      break;
    case S_STOPWATCH: stopwatchInit(); break;
    case S_TIMER:     timerInit();     break;
  }
}

void gameFrame() {
  uint32_t now = millis();
  int g = state - S_DINO;

  if (now < readyUntil) { drawReady(g); return; }
  if (over) {
    drawGameOver(g);
    if (now - overAt > 2500) changeState(S_MENU);   // back to menu
    return;
  }
  bool holdControlled = (state == S_CAR || state == S_PONG);
  if (evVLong && !holdControlled) { changeState(S_MENU); return; }

  switch (state) {
    case S_DINO:    dinoFrame();    break;
    case S_FLAPPY:  flappyFrame();  break;
    case S_SHOOTER: shooterFrame(); break;
    case S_CAR:     carFrame();     break;
    case S_BALL:    ballFrame();    break;
    case S_PONG:    pongFrame();    break;
  }
}


uint32_t gameLastFrame = 0;

uint32_t lastTapEnd = 0;
int tapCount = 0;
void homeTouch() {
  if (evLong) { tapCount = 0; ov.on = false; sel = menuTop = 0; changeState(S_MENU); return; }
  if (evTap) { tapCount++; lastTapEnd = millis(); }
  if (!tDown && tapCount && millis()-lastTapEnd >= TAP_GAP_MS) {
    int n = tapCount; tapCount = 0;
    if (n >= 3 && cfg.angry) runAction(A_ANGRY); else nextAction();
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
  if (cfg.home != 2 && nTotalMsgs() > 0 && now - lastMsg >= (uint32_t)cfg.every * 1000UL) runAction(A_MSG);
}

// ======================= WIFI + SETUP PORTAL =======================
void startWifi() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  // WiFi.setTxPower(WIFI_POWER_8_5dBm);   // uncomment if your Super Mini struggles to connect
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
  WiFi.setMinSecurity(wifiPass.length() ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN);
#endif
  WiFi.begin(wifiSsid.c_str(), wifiPass.length() ? wifiPass.c_str() : nullptr);
}

String esc(String s) {
  s.replace("&", "&amp;"); s.replace("\"", "&quot;"); s.replace("<", "&lt;");
  return s;
}

// ======================= TINY QR ENCODER (built in, no library needed) =======================
// Byte mode, error correction L, versions 1-5 (max 106 bytes). Used for the WiFi-setup QR.
#define BQ_MAXV 5
#define BQ_MAXN (17 + 4 * BQ_MAXV)
static const uint8_t BQ_DATA_CW[6] = { 0, 19, 34, 55, 80, 108 };   // data codewords per version (ECC L, single block)
static const uint8_t BQ_EC_CW[6]   = { 0, 7, 10, 15, 20, 26 };     // error-correction codewords per version
static uint8_t bqMod[BQ_MAXN][BQ_MAXN];   // 1 = dark
static uint8_t bqFn[BQ_MAXN][BQ_MAXN];    // 1 = function pattern (not data)
static int bqN = 0;

static uint8_t bqMul(uint8_t a, uint8_t b) {   // multiply in GF(256), polynomial 0x11D
  uint8_t r = 0;
  for (int i = 7; i >= 0; i--) { r = (uint8_t)((r << 1) ^ ((r >> 7) * 0x11D)); r ^= (uint8_t)(((b >> i) & 1) * a); }
  return r;
}
static void bqSet(int x, int y, bool dark, bool fn) { bqMod[y][x] = dark; if (fn) bqFn[y][x] = 1; }
static void bqFinder(int cx, int cy) {   // 7x7 finder centred on (cx,cy) plus its white separator
  for (int dy = -4; dy <= 4; dy++) for (int dx = -4; dx <= 4; dx++) {
    int x = cx + dx, y = cy + dy;
    if (x < 0 || y < 0 || x >= bqN || y >= bqN) continue;
    int d = max(abs(dx), abs(dy));
    bqSet(x, y, d != 2 && d != 4, true);
  }
}
static void bqFormat(int mask) {   // ECC L = 01
  int data = (1 << 3) | mask, rem = data;
  for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
  int bits = ((data << 10) | rem) ^ 0x5412;
  for (int i = 0; i <= 5; i++) bqSet(8, i, (bits >> i) & 1, true);
  bqSet(8, 7, (bits >> 6) & 1, true); bqSet(8, 8, (bits >> 7) & 1, true); bqSet(7, 8, (bits >> 8) & 1, true);
  for (int i = 9; i < 15; i++) bqSet(14 - i, 8, (bits >> i) & 1, true);
  for (int i = 0; i < 8; i++) bqSet(bqN - 1 - i, 8, (bits >> i) & 1, true);
  for (int i = 8; i < 15; i++) bqSet(8, bqN - 15 + i, (bits >> i) & 1, true);
  bqSet(8, bqN - 8, true, true);   // always-dark module
}
static bool bqMasked(int m, int x, int y) {
  switch (m) {
    case 0: return (x + y) % 2 == 0;
    case 1: return y % 2 == 0;
    case 2: return x % 3 == 0;
    case 3: return (x + y) % 3 == 0;
    case 4: return (x / 3 + y / 2) % 2 == 0;
    case 5: return (x * y) % 2 + (x * y) % 3 == 0;
    case 6: return ((x * y) % 2 + (x * y) % 3) % 2 == 0;
    default: return ((x + y) % 2 + (x * y) % 3) % 2 == 0;
  }
}
static long bqPenalty() {
  long p = 0; int n = bqN;
  for (int pass = 0; pass < 2; pass++) {            // rule 1: runs of 5+ (rows, then columns)
    for (int a = 0; a < n; a++) {
      int run = 1;
      for (int b = 1; b < n; b++) {
        bool same = pass ? bqMod[b][a] == bqMod[b - 1][a] : bqMod[a][b] == bqMod[a][b - 1];
        if (same) { run++; if (run == 5) p += 3; else if (run > 5) p++; } else run = 1;
      }
    }
  }
  for (int y = 0; y < n - 1; y++) for (int x = 0; x < n - 1; x++) {   // rule 2: 2x2 blocks
    uint8_t c = bqMod[y][x];
    if (c == bqMod[y][x + 1] && c == bqMod[y + 1][x] && c == bqMod[y + 1][x + 1]) p += 3;
  }
  static const uint8_t pa[11] = { 1,0,1,1,1,0,1,0,0,0,0 }, pb[11] = { 0,0,0,0,1,0,1,1,1,0,1 };
  for (int a = 0; a < n; a++) for (int b = 0; b + 11 <= n; b++) {   // rule 3: finder-like patterns
    bool r1a = true, r1b = true, c1a = true, c1b = true;
    for (int k = 0; k < 11; k++) {
      if (bqMod[a][b + k] != pa[k]) r1a = false;
      if (bqMod[a][b + k] != pb[k]) r1b = false;
      if (bqMod[b + k][a] != pa[k]) c1a = false;
      if (bqMod[b + k][a] != pb[k]) c1b = false;
    }
    p += 40 * ((int)r1a + (int)r1b + (int)c1a + (int)c1b);
  }
  long dark = 0;
  for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) dark += bqMod[y][x];
  long k = labs(dark * 20 - (long)n * n * 10) / ((long)n * n);
  p += k * 10;                                       // rule 4: dark/light balance
  return p;
}
// Returns the QR size in modules (21, 25, 29, 33, 37) or 0 if the text is too long.
static int bqEncode(const char* text) {
  int len = (int)strlen(text), v = 0;
  for (int i = 1; i <= BQ_MAXV; i++) if (len <= BQ_DATA_CW[i] - 2) { v = i; break; }
  if (!v) return 0;
  int dcw = BQ_DATA_CW[v], ecw = BQ_EC_CW[v];
  uint8_t cw[108 + 26]; memset(cw, 0, sizeof cw);   // largest supported version (5)
  int bit = 0;
  auto put = [&](uint32_t val, int nb) { for (int i = nb - 1; i >= 0; i--, bit++) if ((val >> i) & 1) cw[bit >> 3] |= (uint8_t)(0x80 >> (bit & 7)); };
  put(4, 4); put((uint32_t)len, 8);
  for (int i = 0; i < len; i++) put((uint8_t)text[i], 8);
  int total = dcw * 8;
  put(0, min(4, total - bit));
  bit = (bit + 7) & ~7;
  for (uint8_t pad = 0xEC; bit < total; pad ^= 0xEC ^ 0x11) put(pad, 8);
  uint8_t gen[32]; memset(gen, 0, sizeof gen); gen[ecw - 1] = 1;     // Reed-Solomon generator polynomial
  uint8_t root = 1;
  for (int i = 0; i < ecw; i++) {
    for (int j = 0; j < ecw; j++) { gen[j] = bqMul(gen[j], root); if (j + 1 < ecw) gen[j] ^= gen[j + 1]; }
    root = bqMul(root, 0x02);
  }
  uint8_t* ec = cw + dcw;
  for (int i = 0; i < dcw; i++) {
    uint8_t f = cw[i] ^ ec[0];
    memmove(ec, ec + 1, ecw - 1); ec[ecw - 1] = 0;
    for (int j = 0; j < ecw; j++) ec[j] ^= bqMul(gen[j], f);
  }
  bqN = 17 + 4 * v;
  memset(bqMod, 0, sizeof bqMod); memset(bqFn, 0, sizeof bqFn);
  for (int i = 0; i < bqN; i++) { bqSet(6, i, i % 2 == 0, true); bqSet(i, 6, i % 2 == 0, true); }   // timing
  bqFinder(3, 3); bqFinder(bqN - 4, 3); bqFinder(3, bqN - 4);
  if (v >= 2) {   // one alignment pattern, bottom-right
    int c = bqN - 7;
    for (int dy = -2; dy <= 2; dy++) for (int dx = -2; dx <= 2; dx++) bqSet(c + dx, c + dy, max(abs(dx), abs(dy)) != 1, true);
  }
  bqFormat(0);   // reserves the format areas
  int idx = 0, nbits = (dcw + ecw) * 8;   // zig-zag data placement
  for (int right = bqN - 1; right >= 1; right -= 2) {
    if (right == 6) right = 5;
    for (int j = 0; j < bqN; j++) for (int k = 0; k < 2; k++) {
      int x = right - k, up = ((right + 1) & 2) == 0, y = up ? bqN - 1 - j : j;
      if (!bqFn[y][x] && idx < nbits) { bqMod[y][x] = (cw[idx >> 3] >> (7 - (idx & 7))) & 1; idx++; }
    }
  }
  long best = -1; int bestMask = 0;
  for (int m = 0; m < 8; m++) {
    for (int y = 0; y < bqN; y++) for (int x = 0; x < bqN; x++) if (!bqFn[y][x] && bqMasked(m, x, y)) bqMod[y][x] ^= 1;
    bqFormat(m);
    long pen = bqPenalty();
    if (best < 0 || pen < best) { best = pen; bestMask = m; }
    for (int y = 0; y < bqN; y++) for (int x = 0; x < bqN; x++) if (!bqFn[y][x] && bqMasked(m, x, y)) bqMod[y][x] ^= 1;
  }
  for (int y = 0; y < bqN; y++) for (int x = 0; x < bqN; x++) if (!bqFn[y][x] && bqMasked(bestMask, x, y)) bqMod[y][x] ^= 1;
  bqFormat(bestMask);
  return bqN;
}
// =============================================================================================

// ======================= QR WIFI SETUP =======================
// Buddy opens its own open WiFi "Buddy-<code>" and shows a WiFi QR on the OLED. Scanning it with the
// phone camera joins that WiFi; the phone then opens this setup page (captive portal) where you pick
// your home WiFi. Buddy tests the password BEFORE saving, so a typo can never lock it out.
static const char SETUP_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Buddy WiFi setup</title>
<style>
*{box-sizing:border-box}body{font:16px system-ui,sans-serif;margin:0;padding:18px;background:#0f1115;color:#eef1f6;max-width:460px;margin:auto}
h1{font-size:22px;margin:4px 0 2px}.sub{color:#9aa4b5;margin:0 0 14px}
.code{background:#1b2030;border-radius:12px;padding:10px 14px;margin:12px 0;text-align:center;color:#9aa4b5}
.code b{display:block;font-size:30px;letter-spacing:5px;color:#fff}
label{display:block;margin:14px 0 6px;font-weight:600}
input[type=text],input[type=password]{width:100%;padding:13px;border-radius:10px;border:1px solid #333b50;background:#161a24;color:#fff;font-size:16px}
.chips{display:flex;flex-wrap:wrap;gap:8px;margin-top:8px}
.c{border:1px solid #3a4560;background:#1b2030;color:#dfe6f5;border-radius:999px;padding:8px 14px;font-size:14px}
.row{display:flex;align-items:center;gap:8px;margin-top:8px;color:#9aa4b5;font-size:14px;font-weight:400}
button.go{width:100%;margin-top:20px;padding:15px;border:0;border-radius:12px;background:#5b8cff;color:#fff;font-size:17px;font-weight:700}
button.go:disabled{opacity:.5}#m{margin-top:16px;padding:12px 14px;border-radius:10px;display:none;line-height:1.4}
.i{display:block;background:#1b2030}.o{display:block;background:#12301f;color:#9ff0b8}.e{display:block;background:#3a1a1f;color:#ffb3bd}
small{color:#7f8aa0;display:block;margin-top:6px;font-weight:400}
</style></head><body>
<h1>Buddy WiFi setup</h1><p class="sub">Connect your Buddy to your home WiFi.</p>
<div class="code">Pairing code<b>%CODE%</b></div>
<label>Your WiFi name <small>2.4 GHz only (not 5 GHz)</small></label>
<input id="s" type="text" autocomplete="off" autocapitalize="off" placeholder="Tap a network below or type it">
<div class="chips">%CHIPS%</div>
<label>WiFi password</label>
<input id="p" type="password" autocomplete="off" placeholder="Leave empty for an open network">
<label class="row"><input id="sh" type="checkbox"> Show password</label>
<label>Server address <small>Where your Buddy website is hosted</small></label>
<input id="u" type="text" autocapitalize="off" value="%URL%">
<button class="go" id="go">Connect Buddy</button>
<div id="m"></div>
<script>
function $(i){return document.getElementById(i)}
function msg(t,c){var m=$('m');m.textContent=t;m.className=c||'i'}
document.querySelectorAll('.c').forEach(function(b){b.onclick=function(){$('s').value=b.dataset.s;$('p').focus()}});
$('sh').onchange=function(){$('p').type=this.checked?'text':'password'};
function poll(n){
  fetch('/status').then(function(r){return r.json()}).then(function(j){
    if(j.st==2){msg('Connected! Buddy saved your WiFi and is restarting. Now open your Buddy website, tap Pair device and enter the code '+j.code+'.','o');return}
    if(j.st==3){msg(j.err,'e');$('go').disabled=false;return}
    msg('Buddy is connecting to your WiFi...');setTimeout(function(){poll(n+1)},1200)
  }).catch(function(){
    if(n>40){msg('Lost contact with Buddy. Look at its screen: it says "WiFi connected" when done. If not, scan the QR code again.','e');$('go').disabled=false;return}
    msg('Buddy is connecting to your WiFi...');setTimeout(function(){poll(n+1)},1500)
  })
}
$('go').onclick=function(){
  var s=$('s').value.trim();if(!s){msg('Choose or type your WiFi name first.','e');return}
  $('go').disabled=true;msg('Sending to Buddy...');
  fetch('/connect',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},
    body:'s='+encodeURIComponent(s)+'&p='+encodeURIComponent($('p').value)+'&u='+encodeURIComponent($('u').value)})
  .then(function(r){return r.json()}).then(function(j){
    if(!j.ok){msg(j.err,'e');$('go').disabled=false;return}
    setTimeout(function(){poll(0)},1500)
  }).catch(function(){msg('Could not reach Buddy. Make sure your phone is still on the Buddy WiFi.','e');$('go').disabled=false})
};
</script></body></html>)HTML";

static volatile int setupDiscReason = 0;

static void setupScreenQR(const char* ap) {
  char payload[64];
  snprintf(payload, sizeof payload, "WIFI:S:%s;T:nopass;;", ap);
  int n = bqEncode(payload);
  display.clearDisplay(); display.setTextColor(WH); display.setTextSize(1);
  if (!n) { centerText("QR too long", 28, 1); display.display(); return; }
  int scale = ((n + 6) * 2 <= 64) ? 2 : 1;              // 3-module white border all round
  int side = (n + 6) * scale, x0 = 1, y0 = (64 - side) / 2;
  display.fillRect(x0, y0, side, side, WH);
  for (int j = 0; j < n; j++) for (int i = 0; i < n; i++)
    if (bqMod[j][i]) display.fillRect(x0 + (i + 3) * scale, y0 + (j + 3) * scale, scale, scale, BK);
  int tx = side + 5;
  display.setCursor(tx, 0);  display.print("Scan with");
  display.setCursor(tx, 9);  display.print("camera to");
  display.setCursor(tx, 18); display.print("join WiFi");
  display.setCursor(tx, 32); display.print("Buddy-");
  display.setCursor(tx, 41); display.print(CODE);
  display.setCursor(tx, 56); display.print("Tap: help");
  display.display();
}
static void setupScreenHelp(const char* ap) {
  display.clearDisplay(); display.setTextColor(WH);
  centerText("No QR scan? Do this", 0, 1);
  centerText("1. Join WiFi", 14, 1);
  centerText(ap, 24, 1);
  centerText("2. Open the page", 38, 1);
  centerText("192.168.4.1", 48, 1);
  display.display();
}
static String setupJsonEsc(const char* s) { String o; for (; *s; s++) { if (*s == '"' || *s == '\\') o += '\\'; o += *s; } return o; }

void runQRSetup() {
  // let go of the touch sensor first (it may still be held from power-on)
  showMsg2("WiFi setup", "Starting...");
  for (uint32_t t = millis(); digitalRead(TOUCH_PIN) == HIGH && millis() - t < 5000; ) delay(10);

  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  WiFi.mode(WIFI_STA); WiFi.disconnect(); delay(150);
  int found = WiFi.scanNetworks();
  String chips; int shown = 0;
  for (int i = 0; i < found && shown < 12; i++) {
    String s = WiFi.SSID(i);
    if (!s.length()) continue;
    bool dup = false;
    for (int k = 0; k < i; k++) if (WiFi.SSID(k) == s) { dup = true; break; }
    if (dup) continue;
    chips += "<button type=\"button\" class=\"c\" data-s=\"" + esc(s) + "\">" + esc(s) + "</button>";
    shown++;
  }
  WiFi.scanDelete();
  if (!shown) chips = "<small>No networks found. Type your WiFi name above.</small>";

  String ap = String("Buddy-") + CODE;
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(ap.c_str(), nullptr, 1, 0, 4);          // open network, channel 1
  delay(300);
  IPAddress apIp = WiFi.softAPIP();
  Serial.printf("Setup WiFi: %s  http://%s\n", ap.c_str(), apIp.toString().c_str());
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) setupDiscReason = info.wifi_sta_disconnected.reason;
  });

  DNSServer dns; dns.setErrorReplyCode(DNSReplyCode::NoError); dns.start(53, "*", apIp);   // captive portal: any name -> Buddy
  WebServer web(80);
  int st = 0;                       // 0 idle, 1 connecting, 2 connected, 3 failed
  String tSsid, tPass, tUrl, err;
  uint32_t connStart = 0, okAt = 0, failAt = 0;

  web.on("/", HTTP_GET, [&]() {
    String h = FPSTR(SETUP_HTML);
    h.replace("%CODE%", CODE);
    h.replace("%CHIPS%", chips);
    h.replace("%URL%", esc(serverUrl.length() ? serverUrl : String(DEFAULT_SERVER)));
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "text/html", h);
  });
  web.on("/status", HTTP_GET, [&]() {
    String j = "{\"st\":" + String(st) + ",\"code\":\"" + CODE + "\",\"err\":\"" + setupJsonEsc(err.c_str()) + "\"}";
    web.sendHeader("Cache-Control", "no-store");
    web.send(200, "application/json", j);
  });
  web.on("/connect", HTTP_POST, [&]() {
    String s = web.arg("s"), p = web.arg("p"), u = web.arg("u");
    s.trim(); u.trim();
    if (st == 1) { web.send(200, "application/json", "{\"ok\":false,\"err\":\"Already connecting, please wait.\"}"); return; }
    if (!s.length() || s.length() > 32) { web.send(200, "application/json", "{\"ok\":false,\"err\":\"WiFi name must be 1 to 32 characters.\"}"); return; }
    if (p.length() && (p.length() < 8 || p.length() > 63)) { web.send(200, "application/json", "{\"ok\":false,\"err\":\"WiFi password must be 8 to 63 characters.\"}"); return; }
    while (u.endsWith("/")) u.remove(u.length() - 1);
    if (!u.length()) u = DEFAULT_SERVER;
    if (!u.startsWith("http://") && !u.startsWith("https://")) u = "https://" + u;
    tSsid = s; tPass = p; tUrl = u; err = ""; setupDiscReason = 0;
    web.send(200, "application/json", "{\"ok\":true}");
    delay(100);
    WiFi.disconnect(); delay(100);
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
    WiFi.setMinSecurity(tPass.length() ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN);
#endif
    WiFi.begin(tSsid.c_str(), tPass.length() ? tPass.c_str() : nullptr);
    connStart = millis(); st = 1;
  });
  web.onNotFound([&]() {            // phones probe odd URLs to detect a captive portal; send them to the setup page
    web.sendHeader("Location", String("http://") + apIp.toString() + "/", true);
    web.send(302, "text/plain", "");
  });
  web.begin();

  int lastKey = -1; bool help = false, down = false; uint32_t pressAt = 0;
  while (true) {
    dns.processNextRequest();
    web.handleClient();

    if (st == 1) {
      if (WiFi.status() == WL_CONNECTED) {
        prefs.putString("ssid", tSsid); prefs.putString("pass", tPass); prefs.putString("srv", tUrl);
        prefs.putUChar("modeV2", 2);
        st = 2; okAt = millis();
      } else if (millis() - connStart > 20000UL) {
        int r = setupDiscReason;
        if (r == 201) err = "Buddy could not find that WiFi. Check the name, and use a 2.4 GHz network.";
        else if (r == 15 || r == 2 || r == 202 || r == 204 || r == 205) err = "Connection refused. The WiFi password is probably wrong.";
        else err = "Buddy could not connect. Check the name and password (2.4 GHz only) and try again.";
        WiFi.disconnect(); st = 3; failAt = millis();
      }
    }
    if (st == 2 && millis() - okAt > 8000UL) { delay(300); ESP.restart(); }
    if (st == 3 && millis() - failAt > 5000UL) st = 0;           // back to the QR screen

    // OLED (redraw only when something changed)
    int key = (st == 1) ? 100 : (st == 2) ? 101 : (st == 3) ? 102 : (help ? 1 : (WiFi.softAPgetStationNum() > 0 ? 2 : 0));
    if (key != lastKey) {
      lastKey = key;
      if (key == 0) setupScreenQR(ap.c_str());
      else if (key == 1) setupScreenHelp(ap.c_str());
      else if (key == 2) { display.clearDisplay(); display.setTextColor(WH); centerText("Phone joined!", 6, 1); centerText("Finish on your", 24, 1); centerText("phone's setup page", 34, 1); centerText("Tap: show QR", 54, 1); display.display(); }
      else if (key == 100) showMsg2("Connecting WiFi", tSsid.c_str());
      else if (key == 101) { display.clearDisplay(); display.setTextColor(WH); centerText("WiFi connected!", 8, 1); centerText("Pairing code", 28, 1); centerText(CODE, 40, 2); display.display(); }
      else if (key == 102) showMsg2("WiFi failed", "Check password");
    }

    // touch: tap toggles help / QR, hold 3 s cancels setup
    bool t = digitalRead(TOUCH_PIN) == HIGH;
    if (t && !down) pressAt = millis();
    if (!t && down && millis() - pressAt < 800 && st == 0) { help = !help; lastKey = -1; }
    if (t && st != 2 && millis() - pressAt > 3000) {
      prefs.putUChar("modeV2", wifiSsid.length() ? 2 : 1);
      showMsg2("Setup cancelled", "Restarting...");
      delay(900); ESP.restart();
    }
    down = t;
    delay(2);
  }
}


// Provisioning protocol: UTF-8 JSON lines, writes <=20 bytes, response via GATT read.
#define BUDDY_SERVICE "e6b10001-7a21-4d55-9b30-123456789abc"
#define BUDDY_RX "e6b10002-7a21-4d55-9b30-123456789abc"
#define BUDDY_TX "e6b10003-7a21-4d55-9b30-123456789abc"
bool onlineMode = false;
BLECharacteristic* replyChar;
QueueHandle_t commands;
struct BleCommand { char data[768]; };
class BuddyRx : public BLECharacteristicCallbacks {
  String line;
  void onWrite(BLECharacteristic* c) override {
    auto v = c->getValue();
    for (size_t i=0;i<v.length();i++) {
      char ch=v[i];
      if(ch=='\n') { BleCommand m{}; line.toCharArray(m.data,sizeof(m.data)); xQueueSend(commands,&m,0); line=""; }
      else if(line.length()<767) line+=ch;
      else line="";
    }
  }
};
class BuddyServer : public BLEServerCallbacks {
  void onDisconnect(BLEServer* s) override { BLEDevice::startAdvertising(); }
};
void bleReply(JsonDocument& d) { String out; serializeJson(d,out); replyChar->setValue(out.c_str()); }
uint8_t chooseMode() {
  WiFi.mode(WIFI_OFF);
  int pick=0; bool down=false; uint32_t at=0;
  while(true) {
    bool t=digitalRead(TOUCH_PIN)==HIGH;
    if(t&&!down) at=millis();
    if(!t&&down) { if(millis()-at>=LONG_MS) { if(pick==0) return 5; prefs.putUChar("modeV2",1); return 1; } pick=1-pick; }
    down=t;
    display.clearDisplay(); display.setTextColor(WH); centerText("WELCOME TO BUDDY",2,1);
    for(int i=0;i<2;i++){ if(i==pick) display.fillRect(0,16+i*15,128,14,WH); display.setTextColor(i==pick?BK:WH); centerText(i?"Offline":"Online",19+i*15,1); }
    display.setTextColor(WH); centerText("Tap next / Hold OK",54,1); display.display(); delay(30);
  }
}
void runBLE() {
  WiFi.mode(WIFI_STA); WiFi.setAutoReconnect(false); WiFi.disconnect();
  commands=xQueueCreate(3,sizeof(BleCommand));
  String name=String("Buddy-")+CODE;
  BLEDevice::init(name.c_str());
  BLEServer* bs=BLEDevice::createServer(); bs->setCallbacks(new BuddyServer());
  BLEService* svc=bs->createService(BUDDY_SERVICE);
  BLECharacteristic* rx=svc->createCharacteristic(BUDDY_RX,BLECharacteristic::PROPERTY_WRITE);
  rx->setCallbacks(new BuddyRx());
  replyChar=svc->createCharacteristic(BUDDY_TX,BLECharacteristic::PROPERTY_READ);
  replyChar->setValue("{}"); svc->start();
  BLEAdvertising* ad=BLEDevice::getAdvertising(); ad->addServiceUUID(BUDDY_SERVICE); ad->setScanResponse(true); ad->start();
  showMsg2("Bluetooth setup",name.c_str());
  int count=0; int failReason=0; bool failed=false; bool connecting=false, done=false; uint32_t started=0, doneAt=0, touchAt=0; bool held=false;
  String ssid,pass,url;
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) { if(event==ARDUINO_EVENT_WIFI_STA_DISCONNECTED) { Serial.printf("WiFi disconnect reason: %u\n", info.wifi_sta_disconnected.reason); } });
  while(true) {
    BleCommand m;
    if(xQueueReceive(commands,&m,0)==pdTRUE) {
      JsonDocument in,out;
      if(deserializeJson(in,m.data)) { out["status"]="bad_json"; }
      else {
        String op=in["op"]|"";
        if(op=="scan"&&!connecting&&!done) { count=WiFi.scanNetworks(); out["status"]="scan"; out["count"]=max(0,min(count,30)); }
        else if(op=="network") { int i=in["i"]|-1; out["status"]="network"; if(i>=0&&i<count&&i<30) out["ssid"]=WiFi.SSID(i); }
        else if(op=="connect"&&!connecting&&!done) {
          ssid=in["ssid"]|""; pass=in["pass"]|""; url=in["server"]|DEFAULT_SERVER;
          if(!ssid.length()||ssid.length()>32||!(url.startsWith("https://")||url.startsWith("http://"))) out["status"]="invalid";
          else if(pass.length()&&(pass.length()<8||pass.length()>63)) out["status"]="invalid_password";
          else if((int)(in["passBytes"]|-1)!=(int)pass.length()) out["status"]="password_length_mismatch";
          else { failed=false; WiFi.scanDelete(); count=0; WiFi.disconnect(); delay(150); Serial.printf("BLE credentials received: SSID bytes=%u, password bytes=%u\n", (unsigned)ssid.length(), (unsigned)pass.length()); out["passBytes"]=pass.length(); WiFi.begin(ssid.c_str(),pass.length()?pass.c_str():nullptr); started=millis(); connecting=true; out["status"]="connecting"; showMsg2("Connecting WiFi",ssid.c_str()); }
        } else if(op=="status") { out["status"]=done?"connected":connecting?"connecting":failed?"failed":"ready"; out["code"]=CODE; out["wifiStatus"]=failed?failReason:(int)WiFi.status(); }
        else out["status"]="busy";
      }
      bleReply(out);
    }
    if(connecting&&WiFi.status()==WL_CONNECTED) {
      connecting=false; done=true; doneAt=millis(); prefs.putString("ssid",ssid); prefs.putString("pass",pass); prefs.putString("srv",url); prefs.putUChar("modeV2",2);
      showMsg2("WiFi connected",CODE);
    } else if(connecting&&millis()-started>45000) { connecting=false; failed=true; failReason=(int)WiFi.status(); Serial.printf("WiFi timeout, status=%d\n",failReason); WiFi.disconnect(); showMsg2("WiFi failed","Retry on phone"); }
    if(done&&millis()-doneAt>12000) ESP.restart();
    bool t=digitalRead(TOUCH_PIN)==HIGH; if(t&&!held) touchAt=millis(); held=t;
    if(t&&millis()-touchAt>3000&&!done) { prefs.putUChar("modeV2",1); ESP.restart(); }
    delay(15);
  }
}

void settingsFrame() {
  const char* opts[]={"QR WiFi setup","Bluetooth setup","Offline mode","Reset network","Back"};
  if(evTap) settingsSel=(settingsSel+1)%5;
  if(evLong) {
    if(settingsSel==4) { changeState(S_MENU); return; }
    if(settingsSel==3) { prefs.remove("ssid"); prefs.remove("pass"); prefs.remove("srv"); prefs.putUChar("modeV2",0); }
    else prefs.putUChar("modeV2",settingsSel==0?5:settingsSel==1?4:1);
    ESP.restart();
  }
  display.setTextSize(1); centerText("SETTINGS",0,1);
  for(int i=0;i<5;i++){ int y=12+i*10; if(i==settingsSel) display.fillRect(0,y,128,10,WH); display.setTextColor(i==settingsSel?BK:WH); display.setCursor(3,y+1); display.print(opts[i]); }
  display.setTextColor(WH);
}

// ======================= SETUP / LOOP =======================
void setup() {
  Serial.begin(115200);
  pinMode(TOUCH_PIN, INPUT);
  Wire.begin(SDA_PIN, SCL_PIN);
  Wire.setClock(400000);
  if (!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR)) { while (true) delay(1000); }
  display.setTextWrap(false);
  makeCode();

  prefs.begin("eyebuddy", false);
  cfg.home = prefs.getUChar("home", 1);
  setStr(cfg.msg, sizeof cfg.msg, prefs.getString("homeMsg", "").c_str());
  imgLoaded = prefs.getBytesLength("photo") == 1024 && prefs.getBytes("photo", imgBuf, 1024) == 1024;
  cfg.hasImg = imgLoaded;
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  serverUrl = prefs.getString("srv", DEFAULT_SERVER);

  uint8_t mode = prefs.getUChar("modeV2", 0);
  if (digitalRead(TOUCH_PIN) == HIGH) {                       // touch held while powering on -> WiFi setup
    showMsg2("Keep holding...", "for WiFi setup");
    uint32_t t0 = millis();
    while (digitalRead(TOUCH_PIN) == HIGH && millis() - t0 < 1500) delay(10);
    if (millis() - t0 >= 1500) mode = 5;
  }
  if (mode == 0) mode = chooseMode();
  if (mode == 3) mode = 4;
  if (mode == 5) runQRSetup();
  if (mode == 4) runBLE();
  if (mode == 2 && !wifiSsid.length()) runQRSetup();
  onlineMode = mode == 2;
  randomSeed(analogRead(0));
  if (onlineMode) {
    startWifi();
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    ov.on = true; ov.screen = SC_CODE; ov.until = millis() + 10000;
    xTaskCreate(netTask, "net", 12288, nullptr, 1, nullptr);
  } else { WiFi.mode(WIFI_OFF); }

}

void loop() {
  uint32_t now = millis();
  if (pending) applyNet();
  updateTouch();
  if (state == S_HOME && ov.on && (int32_t)(now - ov.until) >= 0) endOverlay();

  if (onlineMode && WiFi.status() != WL_CONNECTED && now - lastReconn > 20000UL) {
    lastReconn = now;
    WiFi.disconnect();
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  }
  if (now - gameLastFrame < FRAME_MS) { delay(1); return; }
  gameLastFrame = now;
  if (state == S_HOME) {
    homeTouch();
    if (state == S_HOME) { autoEvents(now); renderFrame(); }
  } else {
    display.clearDisplay(); display.setTextColor(WH);
    switch(state) {
      case S_MENU: menuFrame(); break;
      case S_SETTINGS: settingsFrame(); break;
      case S_STOPWATCH: stopwatchFrame(); break;
      case S_TIMER: timerFrame(); break;
      default: gameFrame(); break;
    }
  }
  display.display(); clearEvents();
}

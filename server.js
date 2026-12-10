"use strict";
/**
 * EyeBuddy backend
 *
 *  - serves the web studio (public/index.html)
 *  - stores each device's settings, keyed by its 6-character pairing code
 *  - answers the ESP32's poll with settings + live weather + time + countdown
 *
 * Storage is a small JSON file (data/devices.json). Swap load()/scheduleSave()
 * for MongoDB later if you want; the rest of the file does not care.
 */
const express = require("express");
const fs = require("fs");
const path = require("path");

const PORT = process.env.PORT || 3000;
const DATA_FILE = process.env.DATA_FILE || path.join(__dirname, "data", "devices.json");
const ONLINE_WINDOW_MS = 2 * 60 * 1000; // device counts as online if it polled in the last 2 min
const DEFAULT_TZ_OFFSET = 19800; // IST, used if the city's timezone can't be resolved

const ACTIONS = ["happy", "sad", "angry", "giggle", "heart", "wink", "dizzy", "sleepy", "cat", "robot", "msg", "pic", "time", "wx", "cd"];

const DEFAULTS = {
  home: "photo",
  eye: 0,
  anim: 0,
  speed: 5,
  showName: false,
  name: "",
  nameMode: "startup",
  time: true,
  h24: false,
  date: true,
  weather: true,
  city: "Ahmedabad",
  unit: "C",
  humidity: true,
  wind: true,
  countdown: false,
  cdLabel: "",
  cdDate: "",
  message: false,
  msg: "",
  night: false,
  cute: true,
  angry: true,
  sad: true,
  shake: true,
  msgs: ["Hello, how are you?"],
  taps: ["happy", "sad"],
  every: "60",
  fit: "fill",
  dither: true,
  invert: false,
  img: "",
};

/* ---------- validation ---------- */
const bool = (v, d) => (typeof v === "boolean" ? v : d);
const int = (v, d, lo, hi) => {
  const n = Number.parseInt(v, 10);
  return Number.isFinite(n) ? Math.min(hi, Math.max(lo, n)) : d;
};
const str = (v, d, max) => (typeof v === "string" ? v.replace(/[\u0000-\u001f]/g, "").slice(0, max) : d);
const oneOf = (v, list, d) => (list.includes(v) ? v : d);

function sanitize(i) {
  i = i && typeof i === "object" ? i : {};
  const d = DEFAULTS;
  const msgs = Array.isArray(i.msgs) ? i.msgs.filter((m) => typeof m === "string").map((m) => str(m, "", 60).trim()).filter(Boolean).slice(0, 20) : d.msgs;
  const taps = Array.isArray(i.taps) ? i.taps.filter((t) => ACTIONS.includes(t)).slice(0, 10) : d.taps;
  const img = typeof i.img === "string" && (i.img === "" || (i.img.length === 1368 && /^[A-Za-z0-9+/]+={0,2}$/.test(i.img))) ? i.img : "";
  return {
    home: oneOf(i.home, ["photo", "eyes", "message"], d.home),
    eye: int(i.eye, d.eye, 0, 9),
    anim: int(i.anim, d.anim, 0, 5),
    speed: int(i.speed, d.speed, 1, 10),
    showName: bool(i.showName, d.showName),
    name: str(i.name, d.name, 12),
    nameMode: oneOf(i.nameMode, ["startup", "often", "always"], d.nameMode),
    time: bool(i.time, d.time),
    h24: bool(i.h24, d.h24),
    date: bool(i.date, d.date),
    weather: bool(i.weather, d.weather),
    city: str(i.city, d.city, 40).trim() || d.city,
    unit: oneOf(i.unit, ["C", "F"], d.unit),
    humidity: bool(i.humidity, d.humidity),
    wind: bool(i.wind, d.wind),
    countdown: bool(i.countdown, d.countdown),
    cdLabel: str(i.cdLabel, d.cdLabel, 14),
    cdDate: typeof i.cdDate === "string" && /^\d{4}-\d{2}-\d{2}$/.test(i.cdDate) ? i.cdDate : "",
    message: bool(i.message, d.message),
    msg: str(i.msg, d.msg, 40),
    night: bool(i.night, d.night),
    cute: bool(i.cute, d.cute),
    angry: bool(i.angry, d.angry),
    sad: bool(i.sad, d.sad),
    shake: bool(i.shake, d.shake),
    msgs,
    taps,
    every: oneOf(String(i.every), ["30", "60", "300"], d.every),
    fit: oneOf(i.fit, ["fit", "fill"], d.fit),
    dither: bool(i.dither, d.dither),
    invert: bool(i.invert, d.invert),
    img,
  };
}

/* ---------- storage ---------- */
let db = {};
try {
  db = JSON.parse(fs.readFileSync(DATA_FILE, "utf8"));
} catch (e) {
  db = {};
}
const lastSeen = new Map(); // in memory only
let saveTimer = null;
function scheduleSave() {
  if (saveTimer) return;
  saveTimer = setTimeout(() => {
    saveTimer = null;
    try {
      fs.mkdirSync(path.dirname(DATA_FILE), { recursive: true });
      fs.writeFileSync(DATA_FILE + ".tmp", JSON.stringify(db));
      fs.renameSync(DATA_FILE + ".tmp", DATA_FILE);
    } catch (e) {
      console.error("save failed:", e.message);
    }
  }, 400);
}
function getOrCreate(code) {
  if (!db[code]) {
    db[code] = { settings: sanitize({}), rev: 1, createdAt: Date.now() };
    scheduleSave();
  }
  return db[code];
}

/* ---------- weather (Open-Meteo, no API key) ---------- */
const geoCache = new Map();
const wxCache = new Map();

async function getPlace(city) {
  const key = city.trim().toLowerCase();
  const hit = geoCache.get(key);
  if (hit && Date.now() - hit.at < 24 * 3600e3) return hit.v;
  const r = await fetch(
    "https://geocoding-api.open-meteo.com/v1/search?count=1&language=en&format=json&name=" + encodeURIComponent(city),
    { signal: AbortSignal.timeout(6000) }
  );
  if (!r.ok) throw new Error("geocoding " + r.status);
  const j = await r.json();
  const p = j.results && j.results[0];
  const v = p ? { lat: p.latitude, lon: p.longitude, tz: p.timezone || null } : null;
  geoCache.set(key, { at: Date.now(), v });
  return v;
}

// icon numbers match the firmware: 0 sun, 1 moon, 2 partly cloudy, 3 cloud, 4 rain, 5 snow, 6 thunder, 7 mist
function codeInfo(c, day) {
  if (c === 0) return ["Clear sky", day ? 0 : 1];
  if (c === 1) return ["Mainly clear", day ? 0 : 1];
  if (c === 2) return ["Partly cloudy", day ? 2 : 3];
  if (c === 3) return ["Overcast", 3];
  if (c === 45 || c === 48) return ["Foggy", 7];
  if (c >= 51 && c <= 67) return [c < 61 ? "Drizzle" : "Rain", 4];
  if ((c >= 71 && c <= 77) || c === 85 || c === 86) return ["Snow", 5];
  if (c >= 80 && c <= 82) return ["Rain showers", 4];
  if (c >= 95) return ["Thunderstorm", 6];
  return ["Cloudy", 3];
}

async function getWeather(city, unit) {
  const place = await getPlace(city);
  if (!place) return null;
  const key = place.lat + "," + place.lon + "," + unit;
  const hit = wxCache.get(key);
  if (hit && Date.now() - hit.at < 10 * 60e3) return hit.v;
  try {
    const url =
      "https://api.open-meteo.com/v1/forecast?latitude=" + place.lat + "&longitude=" + place.lon +
      "&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m,is_day&wind_speed_unit=kmh&temperature_unit=" +
      (unit === "F" ? "fahrenheit" : "celsius");
    const r = await fetch(url, { signal: AbortSignal.timeout(6000) });
    if (!r.ok) throw new Error("forecast " + r.status);
    const c = (await r.json()).current;
    const [d, i] = codeInfo(c.weather_code, c.is_day === 1);
    const v = { t: Math.round(c.temperature_2m), h: Math.round(c.relative_humidity_2m), w: Math.round(c.wind_speed_10m), d, i };
    wxCache.set(key, { at: Date.now(), v });
    return v;
  } catch (e) {
    if (hit) return hit.v; // serve stale data rather than nothing
    throw e;
  }
}

function tzOffsetSeconds(zone) {
  try {
    const now = new Date();
    const parts = Object.fromEntries(
      new Intl.DateTimeFormat("en-US", {
        timeZone: zone, hourCycle: "h23", year: "numeric", month: "2-digit", day: "2-digit",
        hour: "2-digit", minute: "2-digit", second: "2-digit",
      }).formatToParts(now).map((p) => [p.type, p.value])
    );
    const asUtc = Date.UTC(+parts.year, +parts.month - 1, +parts.day, +parts.hour, +parts.minute, +parts.second);
    return Math.round((asUtc - Math.floor(now.getTime() / 1000) * 1000) / 1000);
  } catch (e) {
    return DEFAULT_TZ_OFFSET;
  }
}

/* ---------- helpers ---------- */
// the OLED font is plain ASCII, so fold accents and replace anything else
const ascii = (s) => String(s).normalize("NFKD").replace(/[̀-ͯ]/g, "").replace(/[^\x20-\x7e]/g, "?");

function deviceSettings(s) {
  const o = { ...s };
  delete o.fit; delete o.dither; delete o.invert; // editor-only options
  o.hasImg = !!o.img; delete o.img; // picture is fetched separately as raw bytes
  o.name = ascii(o.name);
  o.cdLabel = ascii(o.cdLabel);
  o.msg = ascii(o.msg);
  o.msgs = o.msgs.map(ascii);
  return o;
}

const hits = new Map();
function limiter(name, max, windowMs) {
  return (req, res, next) => {
    const k = name + ":" + req.ip;
    const now = Date.now();
    let h = hits.get(k);
    if (!h || now > h.reset) h = { n: 0, reset: now + windowMs };
    h.n++;
    hits.set(k, h);
    if (h.n > max) return res.status(429).json({ error: "Too many requests, slow down." });
    next();
  };
}
setInterval(() => {
  const now = Date.now();
  for (const [k, h] of hits) if (now > h.reset) hits.delete(k);
}, 60e3).unref();

/* ---------- app ---------- */
const app = express();
app.set("trust proxy", 1); // so rate limits see the real IP behind nginx/Render/etc.
app.disable("x-powered-by");
app.use(express.json({ limit: "64kb" }));

// CORS so the page also works when opened from another origin (e.g. a file or a dev server)
app.use((req, res, next) => {
  res.set({
    "Access-Control-Allow-Origin": "*",
    "Access-Control-Allow-Methods": "GET,PUT,OPTIONS",
    "Access-Control-Allow-Headers": "Content-Type",
  });
  if (req.method === "OPTIONS") return res.sendStatus(204);
  next();
});

app.use("/api", limiter("api", 300, 60e3));

app.param("code", (req, res, next, code) => {
  code = String(code).toUpperCase();
  if (!/^[A-Z0-9]{6}$/.test(code)) return res.status(400).json({ error: "Pairing code must be 6 letters or numbers." });
  req.code = code;
  next();
});

// Web studio: read settings (also tells whether the device is online)
app.get("/api/settings/:code", (req, res) => {
  const rec = db[req.code];
  const seen = lastSeen.get(req.code) || 0;
  res.set("Cache-Control", "no-store");
  res.json({
    exists: !!rec,
    settings: rec ? rec.settings : sanitize({}),
    rev: rec ? rec.rev : 0,
    online: Date.now() - seen < ONLINE_WINDOW_MS,
    lastSeen: seen || null,
  });
});

// Web studio: save settings
app.put("/api/settings/:code", limiter("put", 60, 60e3), (req, res) => {
  const rec = getOrCreate(req.code);
  rec.settings = sanitize(req.body);
  rec.rev += 1;
  rec.updatedAt = Date.now();
  scheduleSave();
  res.json({ ok: true, rev: rec.rev });
});

// Live weather for the web preview
app.get("/api/weather", async (req, res) => {
  const city = str(req.query.city, "", 40).trim();
  const unit = req.query.unit === "F" ? "F" : "C";
  if (!city) return res.status(400).json({ error: "City is required." });
  try {
    const w = await getWeather(city, unit);
    if (!w) return res.status(404).json({ error: "City not found." });
    res.set("Cache-Control", "public, max-age=60").json(w);
  } catch (e) {
    res.status(502).json({ error: "Weather is unavailable right now." });
  }
});

// ESP32 poll: settings (only if changed) + the live bits the screen needs
app.get("/api/device/:code", async (req, res) => {
  const rec = getOrCreate(req.code);
  lastSeen.set(req.code, Date.now());
  const s = rec.settings;
  const out = { rev: rec.rev, now: Math.floor(Date.now() / 1000), tz: DEFAULT_TZ_OFFSET };
  if (String(req.query.rev) !== String(rec.rev)) out.settings = deviceSettings(s);

  try {
    const place = await getPlace(s.city);
    if (place && place.tz) out.tz = tzOffsetSeconds(place.tz);
  } catch (e) { /* keep default */ }

  if (s.weather) {
    try {
      const w = await getWeather(s.city, s.unit);
      if (w) out.w = { ...w, d: ascii(w.d) };
    } catch (e) { /* device shows "No weather" */ }
  }

  if (s.countdown && s.cdDate) {
    const today = Math.floor((Date.now() + out.tz * 1000) / 86400000);
    const target = Math.round(Date.parse(s.cdDate + "T00:00:00Z") / 86400000);
    out.cd = { days: target - today };
  }

  res.set("Cache-Control", "no-store").json(out);
});

// ESP32: the picture as 1024 raw bytes (128x64, 1 bit per pixel, MSB first)
app.get("/api/device/:code/img", (req, res) => {
  const rec = db[req.code];
  if (!rec || !rec.settings.img) return res.status(404).end();
  res.set({ "Content-Type": "application/octet-stream", "Cache-Control": "no-store" }).send(Buffer.from(rec.settings.img, "base64"));
});

app.use(express.static(path.join(__dirname, "public")));

app.use((err, req, res, next) => {
  if (err && err.type === "entity.parse.failed") return res.status(400).json({ error: "Bad JSON." });
  if (err && err.type === "entity.too.large") return res.status(413).json({ error: "Settings are too large." });
  console.error(err);
  res.status(500).json({ error: "Server error." });
});

app.listen(PORT, "0.0.0.0", () => console.log("EyeBuddy server on http://0.0.0.0:" + PORT));

// The Sun today, for the M5Stack CoreS3.
//
// Four screens:
//   Sun:    NASA SDO's latest pictures of the Sun, in visible light and four far ultraviolet
//           colours. Tap the picture for the next one.
//   Flares: the GOES satellites' X-ray level for the last 6 hours, on the A to X flare scale,
//           with the week's flares and NOAA's chance of a strong flare today.
//   Spots:  the sunspot number, and today's numbered sunspot regions marked on the Sun. Tap it
//           for the solar cycle: monthly sunspot numbers since 2008, and NOAA's prediction.
//   Radio:  what the Sun is doing to radio: NOAA's blackout, radiation storm and geomagnetic
//           storm scales, the Kp index, the solar flux, and how much HF is being absorbed where
//           you are (NOAA's D-region absorption model).
//
// Data: NASA SDO (courtesy of NASA/SDO and the AIA, EVE and HMI science teams) and NOAA's Space
// Weather Prediction Center (public domain), with monthly sunspot numbers from SILSO, Royal
// Observatory of Belgium (CC BY-NC 4.0). None of them endorses this app.
//
// First run: the board makes its own Wi-Fi network, Sun-Today. Join it from a phone and fill in
// your Wi-Fi, rough location and time zone. Leave the location blank and the board guesses it from
// your internet address.
//
// Serial: "stats" prints the readings; "fetch" fetches everything now; "shot" sends the screen
// to tools/screenshot.py; "tap X Y" touches it.
#include <M5Unified.h>
#include <WiFi.h>
#include <WiFiManager.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include <time.h>
#include "root_ca.h"

static const int W = 240, H = 320;                  // portrait, as the other CoreS3 demos
static const int BAR_H = 20, AREA_Y = BAR_H, BTN_Y = 280, BTN_H = 38, NBTN = 5, BTN_W = W / NBTN;
static const int AREA_H = BTN_Y - 2 - AREA_Y;

static const char *AP_NAME = "Sun-Today";
static const char *SWPC = "https://services.swpc.noaa.gov/";
static const char *SDO = "https://sdo.gsfc.nasa.gov/assets/img/latest/latest_256_";
static const uint32_t XRAY_MS = 5 * 60000, FLARES_MS = 30 * 60000, SPOTS_MS = 3 * 3600000, PICS_MS = 15 * 60000,
                      CYCLE_MS = 24 * 3600000;

static const char *ZONES[][3] = {
  {"Sydney, Melbourne", "AEST-10AEDT,M10.1.0,M4.1.0/3",
   " Australia/Sydney Australia/Melbourne Australia/Canberra Australia/Currie "},
  {"Hobart", "AEST-10AEDT,M10.1.0,M4.1.0/3", " Australia/Hobart "},
  {"Brisbane", "AEST-10", " Australia/Brisbane Australia/Lindeman "},
  {"Adelaide", "ACST-9:30ACDT,M10.1.0,M4.1.0/3", " Australia/Adelaide Australia/Broken_Hill "},
  {"Darwin", "ACST-9:30", " Australia/Darwin "},
  {"Perth", "AWST-8", " Australia/Perth "},
  {"Lord Howe Island", "<+1030>-10:30<+11>-11,M10.1.0,M4.1.0", " Australia/Lord_Howe "},
};

// SDO's pictures: the file name's ending, and what each shows.
struct View { const char *file, *name, *what; };
static const View VIEWS[] = {
  {"HMIIC", "Visible light", "Sunspots show as dark dots"},
  {"0171", "Far UV 171", "Loops of hot gas in the corona"},
  {"0304", "Far UV 304", "Lower atmosphere, prominences"},
  {"0193", "Far UV 193", "Dark patches: coronal holes"},
  {"0131", "Far UV 131", "Flares show brightest here"},
};
static const int NVIEW = sizeof VIEWS / sizeof VIEWS[0];

// ---- state -----------------------------------------------------------------------------------
static Preferences prefs;
static char tz[48] = "";
static float latDeg, lonDeg;
static bool haveLocation;

enum { SC_SUN, SC_FLARES, SC_SPOTS, SC_RADIO };
static int screen = SC_SUN, view = 0;
static bool cyclePage;                              // Spots shows the solar cycle instead
static SemaphoreHandle_t lock;
static volatile uint32_t gen;                       // bumps when new data arrives
static volatile bool fetchAll;

static const size_t PIC_MAX = 80000;
static uint8_t *pic[NVIEW];                         // the pictures as downloaded
static size_t picLen[NVIEW];
static time_t picTime[NVIEW];

static const int MAX_X = 400;                       // X-rays, 1 a minute for 6 hours
static time_t xTime[MAX_X];
static float xFlux[MAX_X];
static int nX;

static int flaresC = -1, flaresM, flaresX;          // this week
static char bigClass[8];                            // biggest flare in the last 24 hours
static time_t bigTime;
static int chanceM = -1, chanceX = -1;              // NOAA's chance today, %
static int scaleR = -1, scaleS = -1, scaleG = -1;  // NOAA's scales now, 0 to 5
static char textR[12], textS[12], textG[12];        // "none", "minor"...
static float kpNow = NAN;
static float drapHere = NAN;                        // highest HF frequency absorbed here, MHz
static int fluxToday = -1;                          // 10.7 cm solar flux, from the WWV message

static int ssn = -1, radioFlux = -1;                // sunspot number and 10.7 cm flux
static char ssnDate[12];
struct Region { int number, lat, lon, spots, area, chanceM; char cls[6]; };
static const int MAX_REG = 12;
static Region regs[MAX_REG];
static int nReg;
static char regDate[12];

// The solar cycle, by month (year * 12 + month - 1).
static const int CYCLE_FROM = 2008 * 12 + 11, CYCLE_TO = 2031 * 12;   // Dec 2008, when cycle 25's
static const int NMONTH = CYCLE_TO - CYCLE_FROM;                        // predecessor began
static float monthSsn[NMONTH], monthSmooth[NMONTH], predSsn[NMONTH], predLow[NMONTH], predHigh[NMONTH];
static bool haveCycle;

static time_t updated;
static char netError[64];
static char *txt;                                   // a text reply, in PSRAM
static const size_t TXT_MAX = 400000;

static void *bigAlloc(size_t n) {
  void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
  return p ? p : malloc(n);
}

// ---- sums ------------------------------------------------------------------------------------
static time_t utcFromCivil(int y, int mon, int d, int h, int mi, int s) {   // mon 1-12
  y -= mon <= 2;
  int era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = y - era * 400;
  unsigned doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  long days = era * 146097L + doe - 719468;
  return days * 86400 + h * 3600 + mi * 60 + s;
}

static time_t parseIso(const char *s) {             // "2026-12-14T09:53:00", UTC
  int y, mo, d, h, mi, se = 0;
  if (sscanf(s, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &se) < 5) return 0;
  return utcFromCivil(y, mo, d, h, mi, se);
}

static time_t parseHttpDate(const char *s) {        // "Mon, 14 Dec 2026 14:02:08 GMT"
  static const char *MON = "JanFebMarAprMayJunJulAugSepOctNovDec";
  char m[4];
  int d, y, h, mi, se;
  if (sscanf(s, "%*[^,], %d %3s %d %d:%d:%d", &d, m, &y, &h, &mi, &se) != 6) return 0;
  const char *p = strstr(MON, m);
  return p ? utcFromCivil(y, (p - MON) / 3 + 1, d, h, mi, se) : 0;
}

// "B4.8" from an X-ray flux in W/m2.
static void flareClass(float flux, char *out, size_t n) {
  static const char L[] = "ABCMX";
  int k = constrain((int)floorf(log10f(flux)) + 8, 0, 4);
  snprintf(out, n, "%c%.1f", L[k], flux / powf(10, k - 8));
}

// ---- settings --------------------------------------------------------------------------------
static void loadSettings() {
  prefs.begin("sunday", true);
  prefs.getString("tz", tz, sizeof tz);
  haveLocation = prefs.isKey("lat");
  latDeg = prefs.getFloat("lat", 0);
  lonDeg = prefs.getFloat("lon", 0);
  prefs.end();
}

static void saveLocation(float lat, float lon) {
  prefs.begin("sunday", false);
  prefs.putFloat("lat", lat);
  prefs.putFloat("lon", lon);
  prefs.end();
}

static void saveZone(const char *zone) {
  prefs.begin("sunday", false);
  prefs.putString("tz", zone);
  prefs.end();
}

// ---- fetching --------------------------------------------------------------------------------
// A text file from SWPC into txt. HTTP/1.0, so the reply comes plain, not in chunks. range, if
// given, asks for only part of it ("bytes=-40000" is the last 40,000 bytes).
static int getText(const char *path, const char *range = nullptr) {
  WiFiClientSecure client;
  client.setCACert(ROOT_CA);
  HTTPClient http;
  String url = String(SWPC) + path;
  if (!http.begin(client, url)) { snprintf(netError, sizeof netError, "can't open %s", path); return 0; }
  http.setTimeout(20000);
  http.useHTTP10(true);
  if (range) http.addHeader("Range", range);
  int status = http.GET();
  if (status != 200 && !(range && status == 206)) {
    snprintf(netError, sizeof netError, "NOAA answered %d", status);
    http.end();
    return 0;
  }
  WiFiClient *s = http.getStreamPtr();
  int got = 0, want = http.getSize();
  uint32_t start = millis();
  while ((want < 0 || got < want) && got < (int)TXT_MAX - 1 && millis() - start < 40000) {
    int n = s->available();
    if (n > 0) got += s->readBytes((uint8_t *)txt + got, min(n, (int)TXT_MAX - 1 - got));
    else if (!http.connected()) break;
    else delay(2);
  }
  http.end();
  txt[got] = 0;
  if (want > 0 && got != want) { snprintf(netError, sizeof netError, "%s cut short", path); return 0; }
  return got;
}

// A number after key in s. NAN if missing or null.
static float numberAfter(const char *s, const char *key) {
  const char *p = strstr(s, key);
  if (!p) return NAN;
  p += strlen(key);
  while (*p == ' ' || *p == ':' || *p == '"') p++;
  if (!strncmp(p, "null", 4)) return NAN;
  return atof(p);
}

// A string after key in s, up to the closing quote.
static void stringAfter(const char *s, const char *key, char *out, size_t n) {
  out[0] = 0;
  const char *p = strstr(s, key);
  if (!p) return;
  p += strlen(key);
  while (*p == ' ' || *p == ':') p++;
  if (*p++ != '"') return;
  size_t i = 0;
  while (*p && *p != '"' && i < n - 1) out[i++] = *p++;
  out[i] = 0;
}

// GOES X-rays, a reading a minute for 6 hours, two bands: the long band (0.1-0.8 nm) is the one
// flares are classed by. Each reading is a {...} with the band last.
static void fetchXrays() {
  if (!getText("json/goes/primary/xrays-6-hour.json")) return;
  static time_t t[MAX_X];
  static float f[MAX_X];
  int n = 0;
  for (char *p = strstr(txt, "\"0.1-0.8nm\""); p && n < MAX_X; p = strstr(p + 1, "\"0.1-0.8nm\"")) {
    char *o = p;
    while (o > txt && *o != '{') o--;
    char save = *p;
    *p = 0;                                         // look only inside this reading
    const char *tt = strstr(o, "\"time_tag\"");
    float fl = numberAfter(o, "\"flux\"");
    *p = save;
    if (!tt || isnan(fl) || fl <= 0) continue;
    t[n] = parseIso(tt + 13);
    f[n] = fl;
    n++;
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  memcpy(xTime, t, sizeof t);
  memcpy(xFlux, f, sizeof f);
  nX = n;
  xSemaphoreGive(lock);
}

// The week's flares, and NOAA's chance of strong ones today.
static void fetchFlares() {
  time_t now = time(nullptr);
  if (getText("json/goes/primary/xray-flares-7-day.json")) {
    int c = 0, m = 0, x = 0;
    float best = 0;
    time_t bestT = 0;
    for (char *p = strstr(txt, "\"max_class\""); p; p = strstr(p + 1, "\"max_class\"")) {
      char cls[8];
      stringAfter(p, "\"max_class\"", cls, sizeof cls);
      if (cls[0] == 'C') c++;
      if (cls[0] == 'M') m++;
      if (cls[0] == 'X') x++;
      char *o = p;
      while (o > txt && *o != '{') o--;
      const char *mt = strstr(o, "\"max_time\"");
      float xr = numberAfter(p, "\"max_xrlong\"");
      time_t t = mt ? parseIso(mt + 13) : 0;
      if (t > now - 86400 && !isnan(xr) && xr > best) { best = xr; bestT = t; }
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    flaresC = c;
    flaresM = m;
    flaresX = x;
    if (best > 0) flareClass(best, bigClass, sizeof bigClass); else bigClass[0] = 0;
    bigTime = bestT;
    xSemaphoreGive(lock);
  }
}

// The sunspot number (yesterday's, from the daily solar data) and today's sunspot regions.
static void fetchSpots() {
  if (getText("text/daily-solar-indices.txt")) {
    int y, mo, d, fl, n, lastY = 0, lastMo = 0, lastD = 0, lastFl = -1, lastN = -1;
    for (char *line = txt; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : nullptr)
      if (line[0] != ':' && line[0] != '#' && sscanf(line, "%d %d %d %d %d", &y, &mo, &d, &fl, &n) == 5) {
        lastY = y; lastMo = mo; lastD = d; lastFl = fl; lastN = n;
      }
    xSemaphoreTake(lock, portMAX_DELAY);
    ssn = lastN;
    radioFlux = lastFl;
    snprintf(ssnDate, sizeof ssnDate, "%04d-%02d-%02d", lastY, lastMo, lastD);
    xSemaphoreGive(lock);
  }
  if (getText("json/solar_regions.json")) {
    char latest[12] = "";
    for (char *p = strstr(txt, "\"observed_date\""); p; p = strstr(p + 1, "\"observed_date\"")) {
      char d[12];
      stringAfter(p, "\"observed_date\"", d, sizeof d);
      if (strcmp(d, latest) > 0) strcpy(latest, d);
    }
    static Region r[MAX_REG];
    int n = 0;
    for (char *p = strstr(txt, "\"observed_date\""); p && n < MAX_REG; p = strstr(p + 1, "\"observed_date\"")) {
      char d[12], loc[12];
      stringAfter(p, "\"observed_date\"", d, sizeof d);
      if (strcmp(d, latest)) continue;
      char *end = strchr(p, '}');
      if (!end) break;
      char save = *end;
      *end = 0;                                     // look only inside this region
      Region &g = r[n];
      g.number = (int)numberAfter(p, "\"region\"");
      stringAfter(p, "\"location\"", loc, sizeof loc);
      float sp = numberAfter(p, "\"number_spots\""), ar = numberAfter(p, "\"area\"");
      float cm = numberAfter(p, "\"m_flare_probability\"");
      g.spots = isnan(sp) ? 0 : (int)sp;
      g.area = isnan(ar) ? 0 : (int)ar;
      g.chanceM = isnan(cm) ? -1 : (int)cm;
      stringAfter(p, "\"spot_class\"", g.cls, sizeof g.cls);
      *end = save;
      char ns, ew;                                  // "S03W86"
      int la, lo;
      if (sscanf(loc, "%c%d%c%d", &ns, &la, &ew, &lo) != 4) continue;
      g.lat = ns == 'S' ? -la : la;
      g.lon = ew == 'E' ? -lo : lo;
      n++;
    }
    // Biggest first.
    for (int i = 1; i < n; i++)
      for (int j = i; j > 0 && r[j].area > r[j - 1].area; j--) std::swap(r[j], r[j - 1]);
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(regs, r, sizeof r);
    nReg = n;
    strcpy(regDate, latest);
    xSemaphoreGive(lock);
  }
}

// Radio: NOAA's scales now and today's flare chances, the Kp index, the solar flux, and the
// D-region absorption model's highest absorbed frequency at your location.
static void readScale(const char *block, const char *key, int &scale, char *text, size_t n) {
  const char *p = block ? strstr(block, key) : nullptr;
  char sc[4] = "";
  if (p) { stringAfter(p, "\"Scale\"", sc, sizeof sc); stringAfter(p, "\"Text\"", text, n); }
  scale = sc[0] ? atoi(sc) : -1;
}

static void fetchRadio() {
  // "0" is now, "1" is today's forecast. R1-R2 blackouts come from M flares, R3 and up from X.
  if (getText("products/noaa-scales.json")) {
    char *today = strstr(txt, "\"1\":");
    float mp = today ? numberAfter(today, "\"MinorProb\"") : NAN;
    float xp = today ? numberAfter(today, "\"MajorProb\"") : NAN;
    if (today) *today = 0;                          // "now" only, below
    char *now = strstr(txt, "\"0\":");
    xSemaphoreTake(lock, portMAX_DELAY);
    chanceM = isnan(mp) ? -1 : (int)mp;
    chanceX = isnan(xp) ? -1 : (int)xp;
    readScale(now, "\"R\":", scaleR, textR, sizeof textR);
    readScale(now, "\"S\":", scaleS, textS, sizeof textS);
    readScale(now, "\"G\":", scaleG, textG, sizeof textG);
    xSemaphoreGive(lock);
  }
  // The estimated Kp, minute by minute: the last entry is the latest.
  if (getText("json/planetary_k_index_1m.json")) {
    char *last = nullptr;
    for (char *p = strstr(txt, "\"estimated_kp\""); p; p = strstr(p + 1, "\"estimated_kp\"")) last = p;
    float k = last ? numberAfter(last, "\"estimated_kp\"") : NAN;
    xSemaphoreTake(lock, portMAX_DELAY);
    kpNow = k;
    xSemaphoreGive(lock);
  }
  if (getText("text/wwv.txt")) {
    const char *p = strstr(txt, "Solar flux ");
    xSemaphoreTake(lock, portMAX_DELAY);
    if (p) fluxToday = atoi(p + 11);
    xSemaphoreGive(lock);
  }
  // D-RAP: rows of latitude 89 to -89, 2 degrees apart, each "lat | " then 90 values for
  // longitudes -178 to 178, 4 degrees apart.
  if (haveLocation && getText("text/drap_global_frequencies.txt")) {
    int col = constrain((int)lroundf((lonDeg + 178) / 4), 0, 89), bestLat = 999;
    float v = NAN;
    for (char *line = txt; line && *line; line = strchr(line, '\n') ? strchr(line, '\n') + 1 : nullptr) {
      int lat;
      char *bar = strchr(line, '|');
      char *nl = strchr(line, '\n');
      if (line[0] == '#' || !bar || (nl && bar > nl) || sscanf(line, "%d", &lat) != 1) continue;
      if (fabsf(lat - latDeg) >= fabsf(bestLat - latDeg)) continue;
      char *q = bar + 1;
      float f = NAN;
      for (int i = 0; i <= col; i++) f = strtof(q, &q);
      bestLat = lat;
      v = f;
    }
    xSemaphoreTake(lock, portMAX_DELAY);
    drapHere = v;
    xSemaphoreGive(lock);
  }
}

// The solar cycle: SILSO's monthly sunspot numbers, raw and smoothed, from the end of NOAA's
// file (it starts in 1749, so only its last 40 KB, back to 2005), and NOAA's prediction.
static int monthIndex(const char *s) {              // "2026-11"
  int y, m;
  if (sscanf(s, "%d-%d", &y, &m) != 2) return -1;
  int i = y * 12 + m - 1 - CYCLE_FROM;
  return i >= 0 && i < NMONTH ? i : -1;
}

static void fetchCycle() {
  static float ss[NMONTH], sm[NMONTH], pr[NMONTH], lo[NMONTH], hi[NMONTH];
  for (int i = 0; i < NMONTH; i++) ss[i] = sm[i] = pr[i] = lo[i] = hi[i] = NAN;
  if (!getText("json/solar-cycle/observed-solar-cycle-indices.json", "bytes=-40000")) return;
  int n = 0;
  for (char *p = strstr(txt, "\"time-tag\""); p; p = strstr(p + 1, "\"time-tag\"")) {
    char t[10];
    stringAfter(p, "\"time-tag\"", t, sizeof t);
    int i = monthIndex(t);
    if (i < 0) continue;
    float a = numberAfter(p, "\"ssn\""), b = numberAfter(p, "\"smoothed_ssn\"");
    ss[i] = a >= 0 ? a : NAN;
    sm[i] = b >= 0 ? b : NAN;
    n++;
  }
  if (!n || !getText("json/solar-cycle/predicted-solar-cycle.json")) return;
  for (char *p = strstr(txt, "\"time-tag\""); p; p = strstr(p + 1, "\"time-tag\"")) {
    char t[10];
    stringAfter(p, "\"time-tag\"", t, sizeof t);
    int i = monthIndex(t);
    if (i < 0) continue;
    pr[i] = numberAfter(p, "\"predicted_ssn\"");
    lo[i] = numberAfter(p, "\"low_ssn\"");
    hi[i] = numberAfter(p, "\"high_ssn\"");
  }
  xSemaphoreTake(lock, portMAX_DELAY);
  memcpy(monthSsn, ss, sizeof ss);
  memcpy(monthSmooth, sm, sizeof sm);
  memcpy(predSsn, pr, sizeof pr);
  memcpy(predLow, lo, sizeof lo);
  memcpy(predHigh, hi, sizeof hi);
  haveCycle = true;
  xSemaphoreGive(lock);
}

// SDO's pictures, 256 x 256 JPEGs of 15 to 20 KB. SDO's server takes about 10 seconds to
// open a secure connection, then answers at once, so all of them come over one connection.
// The one on screen comes first.
static void fetchPictures() {
  WiFiClientSecure client;
  client.setCACert(ROOT_CA);
  HTTPClient http;
  http.setReuse(true);
  static uint8_t *tmp = (uint8_t *)bigAlloc(PIC_MAX);
  const char *keep[] = {"Last-Modified"};
  int first = view;
  for (int k = 0; k < NVIEW; k++) {
    int v = (first + k) % NVIEW;
    String url = String(SDO) + VIEWS[v].file + ".jpg";
    if (!http.begin(client, url)) { snprintf(netError, sizeof netError, "can't open SDO"); return; }
    http.collectHeaders(keep, 1);
    http.setTimeout(30000);
    int status = http.GET();
    if (status != 200) {
      snprintf(netError, sizeof netError, "SDO answered %d", status);
      http.end();
      continue;
    }
    int want = http.getSize(), got = 0;
    WiFiClient *s = http.getStreamPtr();
    uint32_t start = millis();
    while ((want < 0 || got < want) && got < (int)PIC_MAX && millis() - start < 30000) {
      int n = s->available();
      if (n > 0) got += s->readBytes(tmp + got, min(n, (int)PIC_MAX - got));
      else if (!http.connected()) break;
      else delay(2);
    }
    time_t t = parseHttpDate(http.header("Last-Modified").c_str());
    http.end();
    if (want <= 0 || got != want) { snprintf(netError, sizeof netError, "SDO picture cut short"); continue; }
    xSemaphoreTake(lock, portMAX_DELAY);
    memcpy(pic[v], tmp, got);
    picLen[v] = got;
    picTime[v] = t;
    xSemaphoreGive(lock);
    gen = gen + 1;
  }
}

static void netTask(void *) {
  uint32_t lastX = 0, lastF = 0, lastS = 0, lastP = 0, lastC = 0;
  bool first = true;
  for (;;) {
    if (!WiFi.isConnected()) { WiFi.reconnect(); vTaskDelay(pdMS_TO_TICKS(10000)); continue; }
    bool all = fetchAll || first;
    fetchAll = false;
    bool did = false;
    netError[0] = 0;
    // Small things first, so the screens fill quickly. Pictures retry every minute until they
    // have all come.
    bool allPics = true;
    for (int v = 0; v < NVIEW; v++) allPics = allPics && picLen[v];
    if (all || millis() - lastF >= FLARES_MS) { fetchFlares(); lastF = millis(); did = true; gen = gen + 1; }
    if (all || millis() - lastX >= XRAY_MS) {
      fetchRadio();
      gen = gen + 1;
      fetchXrays();
      lastX = millis();
      did = true;
      gen = gen + 1;
    }
    if (all || millis() - lastP >= (allPics ? PICS_MS : 60000)) { fetchPictures(); lastP = millis(); did = true; }
    if (all || millis() - lastS >= SPOTS_MS) { fetchSpots(); lastS = millis(); did = true; gen = gen + 1; }
    if (all || millis() - lastC >= (haveCycle ? CYCLE_MS : 600000)) { fetchCycle(); lastC = millis(); did = true; }
    if (did) {
      updated = time(nullptr);
      gen = gen + 1;
      int pics = 0;
      for (int v = 0; v < NVIEW; v++) pics += picLen[v] > 0;
      Serial.printf("updated: %d X-rays, flares C%d M%d X%d, chance M %d%% X %d%%, SSN %d, %d regions, %d pictures, "
                    "R%d S%d G%d, Kp %.2f, flux %d, D-RAP %.1f MHz, cycle %d%s%s\n",
                    nX, flaresC, flaresM, flaresX, chanceM, chanceX, ssn, nReg, pics, scaleR, scaleS, scaleG, kpNow,
                    fluxToday, drapHere, haveCycle, netError[0] ? ", error: " : "", netError);
    }
    first = false;
    for (int i = 0; i < 50 && !fetchAll; i++) vTaskDelay(pdMS_TO_TICKS(100));
  }
}

// ---- drawing ---------------------------------------------------------------------------------
static M5Canvas area(&M5.Display);

static void drawBar() {
  M5.Display.fillRect(0, 0, W, BAR_H, 0x10A2);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.setTextColor(TFT_WHITE);
  M5.Display.setTextDatum(middle_left);
  M5.Display.drawString("The Sun today", 4, BAR_H / 2);
  time_t now = time(nullptr);
  struct tm l;
  localtime_r(&now, &l);
  char s[16];
  strftime(s, sizeof s, "%H:%M", &l);
  M5.Display.setTextDatum(middle_right);
  M5.Display.drawString(s, W - 4, BAR_H / 2);
}

static void drawButtons() {
  static const char *labels[NBTN] = {"Sun", "Flares", "Spots", "Radio", "Set"};
  for (int i = 0; i < NBTN; i++) {
    bool on = i == screen;
    M5.Display.fillRoundRect(i * BTN_W + 1, BTN_Y, BTN_W - 2, BTN_H, 6, on ? 0x2A69 : 0x3186);
    M5.Display.setTextColor(TFT_WHITE);
    M5.Display.setTextDatum(middle_center);
    M5.Display.setFont(&fonts::Font2);
    M5.Display.drawString(labels[i], i * BTN_W + BTN_W / 2, BTN_Y + BTN_H / 2);
  }
}

static void hm(time_t t, char *out, size_t n) {
  struct tm l;
  localtime_r(&t, &l);
  strftime(out, n, "%H:%M", &l);
}

static void line(int y, const char *label, const char *value, uint16_t colour = TFT_WHITE) {
  area.setFont(&fonts::Font2);
  area.setTextDatum(top_left);
  area.setTextColor(TFT_LIGHTGREY);
  area.drawString(label, 6, y);
  area.setTextDatum(top_right);
  area.setTextColor(colour);
  area.drawString(value, W - 6, y);
}

static void footer(const char *who) {
  char s[48], a[8];
  if (updated) { hm(updated, a, sizeof a); snprintf(s, sizeof s, "Data: %s, %s", who, a); }
  else snprintf(s, sizeof s, "Data: %s", who);
  area.setFont(&fonts::Font2);
  area.setTextDatum(bottom_left);
  area.setTextColor(TFT_DARKGREY);
  area.drawString(netError[0] ? netError : s, 6, AREA_H - 2);
}

static void centred(const char *s) {
  area.setFont(&fonts::Font2);
  area.setTextDatum(middle_center);
  area.setTextColor(TFT_LIGHTGREY);
  area.drawString(s, W / 2, AREA_H / 2);
}

// The picture, 256 x 256 cut to 240 x 240, with its name over the black corners.
static void drawSun() {
  if (!picLen[view]) { centred("Fetching NASA's pictures..."); return; }
  area.drawJpg(pic[view], picLen[view], -8, -8);
  area.setFont(&fonts::Font2);
  area.setTextColor(TFT_WHITE);
  area.setTextDatum(top_left);
  area.drawString(VIEWS[view].name, 4, 2);
  if (picTime[view]) {
    char a[8];
    hm(picTime[view], a, sizeof a);
    area.setTextDatum(top_right);
    area.drawString(a, W - 4, 2);
  }
  for (int v = 0; v < NVIEW; v++) {                 // which of the five this is
    int x = W - 8 - (NVIEW - 1 - v) * 10;
    if (v == view) area.fillCircle(x, 232, 3, TFT_WHITE);
    else area.drawCircle(x, 232, 3, TFT_DARKGREY);
  }
  area.setTextDatum(top_left);
  area.setTextColor(TFT_LIGHTGREY);
  area.drawString(VIEWS[view].what, 4, 242);
}

static uint16_t classColour(float flux) {
  return flux >= 1e-4f ? TFT_RED : flux >= 1e-5f ? TFT_ORANGE : flux >= 1e-6f ? TFT_YELLOW : TFT_GREEN;
}

static void drawFlares() {
  if (!nX && flaresC < 0) { centred("Fetching from NOAA..."); return; }
  float now = nX ? xFlux[nX - 1] : NAN;
  char cls[8] = "-";
  if (!isnan(now)) flareClass(now, cls, sizeof cls);
  const char *say = isnan(now) ? "" : now >= 1e-4f ? "Major flare!" : now >= 1e-5f ? "Strong flare"
                  : now >= 1e-6f ? "Small flare" : "Quiet";
  char s[48];
  snprintf(s, sizeof s, "%s, %s", say, cls);
  area.setTextDatum(top_center);
  area.setFont(&fonts::FreeSansBold12pt7b);
  area.setTextColor(isnan(now) ? TFT_LIGHTGREY : classColour(now));
  area.drawString(s, W / 2, 6);

  // X-rays on a log scale, A at the bottom to X at the top.
  const int GX = 6, GY = 38, GW = 214, GH = 110;
  auto yOf = [&](float f) { return GY + GH - (int)((log10f(f) + 8) * GH / 5); };
  static const char *L[] = {"A", "B", "C", "M", "X"};
  area.setFont(&fonts::Font0);
  area.setTextDatum(middle_left);
  for (int k = 0; k < 5; k++) {
    int y = GY + GH - k * GH / 5;
    area.drawFastHLine(GX, y, GW, 0x2104);
    area.setTextColor(TFT_DARKGREY);
    area.drawString(L[k], GX + GW + 6, y - GH / 10);
  }
  time_t end = time(nullptr), begin = end - 6 * 3600;
  for (int h = 0; h <= 6; h++) area.drawFastVLine(GX + h * GW / 6, GY, GH, 0x2104);
  int px = -1, py = 0;
  for (int i = 0; i < nX; i++) {
    if (xTime[i] < begin) continue;
    int x = GX + (int)((xTime[i] - begin) * GW / (6 * 3600));
    int y = constrain(yOf(xFlux[i]), GY, GY + GH);
    if (px >= 0) area.drawLine(px, py, x, y, classColour(xFlux[i]));
    px = x;
    py = y;
  }
  area.setTextColor(TFT_DARKGREY);
  area.setTextDatum(top_left);
  area.drawString("6 hours ago", GX, GY + GH + 4);
  area.setTextDatum(top_right);
  area.drawString("now", GX + GW, GY + GH + 4);

  int y = GY + GH + 18;
  char a[8];
  if (bigClass[0]) { hm(bigTime, a, sizeof a); snprintf(s, sizeof s, "%s at %s", bigClass, a); }
  else strcpy(s, flaresC < 0 ? "-" : "none");
  line(y, "Biggest in 24 hours", s);
  if (flaresC >= 0) snprintf(s, sizeof s, "C %d, M %d, X %d", flaresC, flaresM, flaresX); else strcpy(s, "-");
  line(y + 18, "Flares, last 7 days", s, flaresX ? TFT_RED : flaresM ? TFT_ORANGE : TFT_WHITE);
  if (chanceM >= 0) snprintf(s, sizeof s, "%d%%, %d%%", chanceM, chanceX); else strcpy(s, "-");
  line(y + 36, "Chance of M, X today", s);
  footer("NOAA SWPC");
}

// Today's regions on SDO's visible-light picture at half size (the Sun's disc is 120 pixels
// across, centred), numbered biggest first, with the list below.
static void drawSpots() {
  if (ssn < 0 && !nReg) { centred("Fetching from NOAA..."); return; }
  const int CX = 64, CY = 64, R = 60;
  if (picLen[0]) area.drawJpg(pic[0], picLen[0], 0, 0, 0, 0, 0, 0, 0.5f, 0.5f);
  else area.drawCircle(CX, CY, R, TFT_ORANGE);
  area.setFont(&fonts::Font0);
  area.setTextDatum(middle_center);
  for (int i = 0; i < nReg && i < 9; i++) {
    // Front of the Sun only: east (E) on the left as seen from Earth, north up.
    if (abs(regs[i].lon) > 90) continue;
    float la = regs[i].lat * DEG_TO_RAD, lo = regs[i].lon * DEG_TO_RAD;
    int x = CX + (int)(R * cosf(la) * sinf(lo)), y = CY - (int)(R * sinf(la));
    area.fillCircle(x, y, 5, TFT_BLACK);
    area.drawCircle(x, y, 5, TFT_CYAN);
    char n[4];
    snprintf(n, sizeof n, "%d", i + 1);
    area.setTextColor(TFT_CYAN);
    area.drawString(n, x + 1, y + 1);
  }
  // Beside the picture: the sunspot number.
  area.setFont(&fonts::Font2);
  area.setTextDatum(top_left);
  area.setTextColor(TFT_LIGHTGREY);
  area.drawString("Sunspot", 136, 4);
  area.drawString("number", 136, 20);
  char s[48];
  if (ssn >= 0) snprintf(s, sizeof s, "%d", ssn); else strcpy(s, "-");
  area.setFont(&fonts::FreeSansBold18pt7b);
  area.setTextColor(TFT_YELLOW);
  area.drawString(s, 136, 40);
  area.setFont(&fonts::Font2);
  area.setTextColor(TFT_DARKGREY);
  if (ssnDate[0]) {
    struct tm d = {};
    sscanf(ssnDate, "%d-%d-%d", &d.tm_year, &d.tm_mon, &d.tm_mday);
    d.tm_year -= 1900;
    d.tm_mon -= 1;
    strftime(s, sizeof s, "on %a %e %b", &d);
    area.drawString(s, 136, 76);
  }
  if (radioFlux >= 0) {
    snprintf(s, sizeof s, "Radio flux %d", radioFlux);
    area.drawString(s, 136, 96);
  }

  // The regions.
  int y = 132;
  area.setTextColor(TFT_DARKGREY);
  area.drawString("Region", 6, y);
  area.drawString("Where", 70, y);
  area.setTextDatum(top_right);
  area.drawString("Spots", 160, y);
  area.drawString("M flare", 222, y);
  area.setTextDatum(top_left);
  y += 18;
  if (!nReg) {
    area.setTextColor(TFT_LIGHTGREY);
    area.drawString("No numbered regions today", 6, y);
  }
  for (int i = 0; i < nReg && i < 5; i++, y += 18) {
    Region &g = regs[i];
    area.setTextColor(TFT_CYAN);
    snprintf(s, sizeof s, "%d", i + 1);
    area.drawString(s, 6, y);
    area.setTextColor(TFT_WHITE);
    snprintf(s, sizeof s, "%d", g.number);
    area.drawString(s, 20, y);
    snprintf(s, sizeof s, "%c%02d%c%02d", g.lat < 0 ? 'S' : 'N', abs(g.lat), g.lon < 0 ? 'E' : 'W', abs(g.lon));
    area.drawString(s, 70, y);
    snprintf(s, sizeof s, "%d", g.spots);
    area.setTextDatum(top_right);
    area.drawString(g.spots ? s : "-", 160, y);
    if (g.chanceM >= 0) snprintf(s, sizeof s, "%d%%", g.chanceM); else strcpy(s, "-");
    area.drawString(s, 222, y);
    area.setTextDatum(top_left);
  }
  if (nReg > 5) {
    snprintf(s, sizeof s, "and %d more", nReg - 5);
    area.setTextColor(TFT_DARKGREY);
    area.drawString(s, 6, y);
  }
  footer("NOAA SWPC, NASA SDO");
}

// Two dots, top right, for Spots and its second page, the cycle.
static void pageDots(int y) {
  for (int k = 0; k < 2; k++) {
    int x = W - 18 + k * 10;
    if (k == cyclePage) area.fillCircle(x, y, 3, TFT_WHITE);
    else area.drawCircle(x, y, 3, TFT_DARKGREY);
  }
}

static void monthName(int i, char *out, size_t n) {
  struct tm d = {};
  d.tm_year = (CYCLE_FROM + i) / 12 - 1900;
  d.tm_mon = (CYCLE_FROM + i) % 12;
  d.tm_mday = 1;
  strftime(out, n, "%b %Y", &d);
}

// Monthly sunspot numbers since Dec 2008, when cycle 24 began: grey bars for each month,
// yellow for the 13-month smoothed number, and NOAA's prediction in blue with its range.
static void drawCycle() {
  if (!haveCycle) { centred("Fetching the solar cycle..."); pageDots(40); return; }
  // The peak and the latest month, from the smoothed numbers since Dec 2019 (cycle 25).
  int peak = -1, lastSm = -1, lastRaw = -1, low = -1;
  for (int i = 0; i < NMONTH; i++) {
    if (!isnan(monthSmooth[i])) {
      lastSm = i;
      if (i >= 132 && (peak < 0 || monthSmooth[i] > monthSmooth[peak])) peak = i;
    }
    if (!isnan(monthSsn[i])) lastRaw = i;
    if (low < 0 && i > lastRaw && !isnan(predSsn[i]) && predSsn[i] < 10) low = i;
  }
  bool falling = peak >= 0 && lastSm - peak >= 6;
  area.setTextDatum(top_center);
  area.setFont(&fonts::FreeSansBold12pt7b);
  area.setTextColor(TFT_YELLOW);
  area.drawString("Solar cycle 25", W / 2, 4);
  area.setFont(&fonts::Font2);
  area.setTextColor(TFT_LIGHTGREY);
  area.drawString(falling ? "Past its peak, heading down" : "Still near its peak", W / 2, 30);

  const int GX = 26, GY = 52, GW = W - GX - 6, GH = 110;
  const float TOP = 250;
  auto xOf = [&](int i) { return GX + i * GW / NMONTH; };
  auto yOf = [&](float v) { return GY + GH - (int)(constrain(v, 0.0f, TOP) * GH / TOP); };
  area.setFont(&fonts::Font0);
  for (int v = 0; v <= 200; v += 100) {
    area.drawFastHLine(GX, yOf(v), GW, 0x2104);
    char s[6];
    snprintf(s, sizeof s, "%d", v);
    area.setTextDatum(middle_right);
    area.setTextColor(TFT_DARKGREY);
    area.drawString(s, GX - 3, yOf(v));
  }
  for (int i = 0; i < NMONTH; i++) {
    int x = xOf(i);
    if (!isnan(predLow[i]) && !isnan(predHigh[i])) area.drawFastVLine(x, yOf(predHigh[i]), yOf(predLow[i]) - yOf(predHigh[i]) + 1, 0x1928);
    if (!isnan(monthSsn[i])) area.drawFastVLine(x, yOf(monthSsn[i]), GY + GH - yOf(monthSsn[i]), 0x4208);
  }
  for (int i = 1; i < NMONTH; i++) {
    if (!isnan(predSsn[i - 1]) && !isnan(predSsn[i])) area.drawLine(xOf(i - 1), yOf(predSsn[i - 1]), xOf(i), yOf(predSsn[i]), 0x3B7F);
    if (!isnan(monthSmooth[i - 1]) && !isnan(monthSmooth[i]))
      area.drawLine(xOf(i - 1), yOf(monthSmooth[i - 1]), xOf(i), yOf(monthSmooth[i]), TFT_YELLOW);
  }
  // Years, and the two cycles' names over their peaks.
  area.setTextDatum(top_center);
  area.setTextColor(TFT_DARKGREY);
  for (int y = 2010; y <= 2030; y += 5) {
    int i = y * 12 - CYCLE_FROM;
    area.drawFastVLine(xOf(i), GY + GH, 3, TFT_DARKGREY);
    char s[6];
    snprintf(s, sizeof s, "%d", y);
    area.drawString(s, xOf(i), GY + GH + 5);
  }
  area.setTextColor(TFT_LIGHTGREY);
  area.drawString("24", xOf(2014 * 12 - CYCLE_FROM), GY + 2);
  area.drawString("25", xOf(2024 * 12 + 9 - CYCLE_FROM), GY + 2);

  int y = GY + GH + 20;
  char s[40], m[16];
  if (peak >= 0) { monthName(peak, m, sizeof m); snprintf(s, sizeof s, "%.0f, %s", monthSmooth[peak], m); } else strcpy(s, "-");
  line(y, "Peak, smoothed", s, TFT_YELLOW);
  if (lastRaw >= 0) { monthName(lastRaw, m, sizeof m); snprintf(s, sizeof s, "%.0f, %s", monthSsn[lastRaw], m); } else strcpy(s, "-");
  line(y + 18, "Last month", s);
  if (low >= 0) { monthName(low, m, sizeof m); snprintf(s, sizeof s, "about %s", m); } else strcpy(s, "after 2030");
  line(y + 36, "Next low, predicted", s, 0x3B7F);
  pageDots(40);
  footer("SILSO, NOAA SWPC");
}

// What the Sun is doing to radio. Flares black out HF on the day side (R); proton storms
// black it out near the poles (S); geomagnetic storms upset HF, mostly at night, and GPS (G).
static void drawRadio() {
  if (scaleR < 0 && isnan(kpNow)) { centred("Fetching from NOAA..."); return; }
  const char *say1, *say2;
  uint16_t colour;
  float d = isnan(drapHere) ? 0 : drapHere;
  if (scaleR >= 3) { say1 = "HF blackout"; say2 = "A big flare: the day side loses HF"; colour = TFT_RED; }
  else if (scaleR >= 1 || d >= 5) { say1 = "HF fading"; say2 = "A flare is absorbing the low bands"; colour = TFT_ORANGE; }
  else if (scaleG >= 1 || (!isnan(kpNow) && kpNow >= 5)) { say1 = "Geomagnetic storm"; say2 = "HF poor, GPS less accurate"; colour = TFT_ORANGE; }
  else if (scaleS >= 1) { say1 = "Radiation storm"; say2 = "HF absorbed near the poles"; colour = TFT_YELLOW; }
  else { say1 = "Radio quiet"; say2 = "No flares or storms upsetting radio"; colour = TFT_GREEN; }
  area.setTextDatum(top_center);
  area.setFont(&fonts::FreeSansBold12pt7b);
  area.setTextColor(colour);
  area.drawString(say1, W / 2, 6);
  area.setFont(&fonts::Font2);
  area.setTextColor(TFT_LIGHTGREY);
  area.drawString(say2, W / 2, 34);

  char s[32];
  auto scale = [&](char c, int n, const char *text) {
    if (n < 0) strcpy(s, "-");
    else if (n == 0) strcpy(s, "none");
    else snprintf(s, sizeof s, "%c%d %s", c, n, text);
  };
  int y = 60;
  scale('R', scaleR, textR);
  line(y, "Flare blackout (R)", s, scaleR > 0 ? TFT_ORANGE : TFT_WHITE);
  scale('S', scaleS, textS);
  line(y += 20, "Radiation storm (S)", s, scaleS > 0 ? TFT_YELLOW : TFT_WHITE);
  scale('G', scaleG, textG);
  line(y += 20, "Geomagnetic storm (G)", s, scaleG > 0 ? TFT_ORANGE : TFT_WHITE);
  if (!isnan(kpNow)) snprintf(s, sizeof s, "%.1f", kpNow); else strcpy(s, "-");
  line(y += 20, "Kp now (5 is a storm)", s, !isnan(kpNow) && kpNow >= 5 ? TFT_ORANGE : TFT_WHITE);
  if (fluxToday >= 0) snprintf(s, sizeof s, "%d", fluxToday); else strcpy(s, "-");
  line(y += 20, "Solar flux", s);
  if (!haveLocation || isnan(drapHere)) strcpy(s, "-");
  else if (drapHere < 0.1f) strcpy(s, "none");
  else snprintf(s, sizeof s, "below %.1f MHz", drapHere);
  line(y += 20, "HF absorbed here", s, d >= 5 ? TFT_ORANGE : TFT_WHITE);

  area.setTextDatum(top_left);
  area.setTextColor(TFT_DARKGREY);
  area.drawString("More solar flux opens higher", 6, y += 28);
  area.drawString("HF bands. Absorption comes from", 6, y += 16);
  area.drawString("the Sun's X-rays, so only by day.", 6, y += 16);
  footer("NOAA SWPC");
}

static void drawScreen() {
  xSemaphoreTake(lock, portMAX_DELAY);
  area.fillSprite(TFT_BLACK);
  if (screen == SC_SUN) drawSun();
  else if (screen == SC_FLARES) drawFlares();
  else if (screen == SC_SPOTS) { if (cyclePage) drawCycle(); else { drawSpots(); pageDots(122); } }
  else drawRadio();
  xSemaphoreGive(lock);
  area.pushSprite(0, AREA_Y);
}

// ---- set-up page -----------------------------------------------------------------------------
static void status(const char *a, const char *b = "", uint16_t colour = TFT_WHITE) {
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setFont(&fonts::FreeSansBold9pt7b);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextColor(colour);
  M5.Display.drawString(a, W / 2, H / 2 - 12);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.setTextColor(TFT_LIGHTGREY);
  M5.Display.drawString(b, W / 2, H / 2 + 14);
}

// Rough location and time zone from the board's internet address, via ip-api.com (free, no
// key, plain HTTP only). Usually right to the city. Leaves zone empty if it isn't in the list.
static bool guessPlace(float &lat, float &lon, char *zone, size_t zoneLen) {
  WiFiClient client;
  HTTPClient http;
  if (!http.begin(client, "http://ip-api.com/json/?fields=status,lat,lon,timezone")) return false;
  http.setTimeout(8000);
  int code = http.GET();
  String body = code == 200 ? http.getString() : String();
  http.end();
  int a = body.indexOf("\"lat\":"), b = body.indexOf("\"lon\":"), c = body.indexOf("\"timezone\":\"");
  if (body.indexOf("success") < 0 || a < 0 || b < 0 || c < 0) return false;
  lat = body.substring(a + 6).toFloat();
  lon = body.substring(b + 6).toFloat();
  zone[0] = 0;
  String name = " " + body.substring(c + 12, body.indexOf('"', c + 12)) + " ";
  for (auto &z : ZONES)
    if (strstr(z[2], name.c_str())) { strncpy(zone, z[1], zoneLen - 1); zone[zoneLen - 1] = 0; }
  return true;
}

static bool clicked(int &x, int &y);

// Back is offered only when the board already has Wi-Fi: on first run there's nothing to go
// back to. Saving restarts the board with the new settings.
static void runSetupPortal() {
  bool canGoBack = WiFi.isConnected();
  M5.Display.fillScreen(TFT_BLACK);
  M5.Display.setFont(&fonts::FreeSansBold9pt7b);
  M5.Display.setTextDatum(top_center);
  M5.Display.setTextColor(TFT_WHITE);
  M5.Display.drawString("Setup", W / 2, 10);
  M5.Display.setFont(&fonts::Font2);
  M5.Display.setTextColor(TFT_LIGHTGREY);
  M5.Display.drawString("Scan to join this board's Wi-Fi,", W / 2, 36);
  M5.Display.drawString("or join Sun-Today", W / 2, 54);
  char qr[64];
  snprintf(qr, sizeof qr, "WIFI:T:nopass;S:%s;;", AP_NAME);
  // A white border round the code (its "quiet zone", 4 modules): phone cameras can't find a
  // code drawn edge to edge on a black screen.
  M5.Display.fillRect((W - 170) / 2, 70, 170, 170, TFT_WHITE);
  M5.Display.qrcode(qr, (W - 138) / 2, 86, 138);
  M5.Display.drawString("Fill in the page that opens.", W / 2, 248);
  M5.Display.drawString("If none opens, go to 192.168.4.1", W / 2, 266);
  if (canGoBack) {
    M5.Display.fillRoundRect(60, 284, 120, 32, 6, 0x3186);
    M5.Display.setFont(&fonts::FreeSansBold9pt7b);
    M5.Display.setTextColor(TFT_WHITE);
    M5.Display.setTextDatum(middle_center);
    M5.Display.drawString("Back", W / 2, 300);
  } else M5.Display.drawString("Closes after 10 minutes.", W / 2, 286);

  char latS[16], lonS[16];
  snprintf(latS, sizeof latS, haveLocation ? "%.2f" : "", latDeg);
  snprintf(lonS, sizeof lonS, haveLocation ? "%.2f" : "", lonDeg);
  WiFiManagerParameter intro("<p>Your rough location, to 2 decimal places, is enough: it stays on this board, "
                             "for how much radio is being absorbed where you are. South is negative, e.g. "
                             "Hobart is -42.88, 147.33. Leave it blank and the board guesses it from your "
                             "internet address.</p>");
  WiFiManagerParameter latP("lat", "Latitude", latS, 15, "type='number' step='any'");
  WiFiManagerParameter lonP("lon", "Longitude", lonS, 15, "type='number' step='any'");
  static String zoneHtml;
  zoneHtml = "<br><label>Time zone</label><select onchange=\"document.getElementById('tz').value=this.value\">";
  for (auto &z : ZONES)
    zoneHtml += String("<option value='") + z[1] + "'" + (strcmp(z[1], tz) ? "" : " selected") + ">" + z[0] + "</option>";
  zoneHtml += "</select>";
  WiFiManagerParameter zoneP(zoneHtml.c_str());
  WiFiManagerParameter tzP("tz", "Time zone rule (filled in from the list)", tz, 47);
  WiFiManager wm;
  wm.setTitle("The Sun today");
  wm.setParamsPage(true);                           // location on its own page: no need to retype Wi-Fi
  std::vector<const char *> menu = {"wifi", "param", "exit"};
  wm.setMenu(menu);
  wm.addParameter(&intro);
  wm.addParameter(&latP);
  wm.addParameter(&lonP);
  wm.addParameter(&zoneP);
  wm.addParameter(&tzP);
  wm.setBreakAfterConfig(true);
  wm.setConfigPortalTimeout(600);
  bool saved = false;
  auto save = [&] {
    saved = true;
    if (strlen(tzP.getValue())) saveZone(tzP.getValue());
    if (strlen(latP.getValue()) && strlen(lonP.getValue())) saveLocation(atof(latP.getValue()), atof(lonP.getValue()));
  };
  wm.setSaveConfigCallback(save);
  wm.setSaveParamsCallback([&] { save(); wm.stopConfigPortal(); });
  wm.setConfigPortalBlocking(false);              // so the screen can still be touched
  wm.startConfigPortal(AP_NAME);
  uint32_t start = millis();
  bool back = false;
  while (wm.getConfigPortalActive() && millis() - start < 600000) {
    wm.process();
    int x, y;
    if (canGoBack && clicked(x, y) && y >= 280 && x >= 50 && x < 190) { back = true; break; }
    delay(5);
  }
  if (back && !saved) {
    wm.stopConfigPortal();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    if (!WiFi.isConnected()) WiFi.begin();
    return;
  }
  status("Restarting", "", TFT_CYAN);
  delay(1000);
  ESP.restart();
}

static bool connectWifi() {
  status("Joining Wi-Fi", "");
  WiFi.mode(WIFI_STA);
  WiFi.begin();                                     // the network saved by the set-up page
  for (int i = 0; i < 150 && !WiFi.isConnected(); i++) delay(100);
  return WiFi.isConnected();
}

static void setClock() {
  status("Setting the clock", "pool.ntp.org");
  configTzTime(tz, "pool.ntp.org", "time.google.com");
  for (int i = 0; i < 100 && time(nullptr) < 1700000000; i++) delay(100);
}

// ---- touch and serial ------------------------------------------------------------------------
static void touch(int x, int y) {
  if (y < BTN_Y) {                                  // the picture: the next view
    if (screen == SC_SUN && y >= AREA_Y) { view = (view + 1) % NVIEW; drawScreen(); }
    if (screen == SC_SPOTS && y >= AREA_Y) { cyclePage = !cyclePage; drawScreen(); }
    return;
  }
  int b = x / BTN_W;
  if (b == 4) {                                     // restarts if anything was saved
    runSetupPortal();
    M5.Display.fillScreen(TFT_BLACK);
    drawBar();
    drawButtons();
    drawScreen();
    return;
  }
  screen = b;
  drawButtons();
  drawScreen();
}

static void screenshot() {
  static uint16_t row[W];
  Serial.printf("SHOT %d %d\n", W, H);
  for (int y = 0; y < H; y++) {
    M5.Display.readRect(0, y, W, 1, row);
    Serial.write((const uint8_t *)row, W * 2);
  }
  Serial.flush();
}

static void printStats() {
  xSemaphoreTake(lock, portMAX_DELAY);
  char cls[8] = "-";
  if (nX) flareClass(xFlux[nX - 1], cls, sizeof cls);
  Serial.printf("--- X-rays now %s (%d readings)  biggest 24 h %s  week C%d M%d X%d  chance M %d%% X %d%%  %s\n", cls, nX,
                bigClass, flaresC, flaresM, flaresX, chanceM, chanceX, textR);
  Serial.printf("    %.2f, %.2f  R%d %s  S%d %s  G%d %s  Kp %.2f  flux %d  D-RAP here %.1f MHz\n", latDeg, lonDeg, scaleR, textR,
                scaleS, textS, scaleG, textG, kpNow, fluxToday, drapHere);
  if (haveCycle)
    for (int i = 0; i < NMONTH; i += 12)
      Serial.printf("    %d: SSN %.1f smoothed %.1f predicted %.1f (%.1f-%.1f)\n", (CYCLE_FROM + i) / 12, monthSsn[i],
                    monthSmooth[i], predSsn[i], predLow[i], predHigh[i]);
  Serial.printf("    sunspot number %d on %s, radio flux %d, %d regions on %s\n", ssn, ssnDate, radioFlux, nReg, regDate);
  for (int i = 0; i < nReg; i++)
    Serial.printf("    %d  %d  lat %d lon %d  %d spots  area %d  %s  M %d%%\n", i + 1, regs[i].number, regs[i].lat, regs[i].lon,
                  regs[i].spots, regs[i].area, regs[i].cls, regs[i].chanceM);
  for (int v = 0; v < NVIEW; v++) {
    char a[8] = "-";
    if (picTime[v]) hm(picTime[v], a, sizeof a);
    Serial.printf("    %s: %u bytes, %s\n", VIEWS[v].file, (unsigned)picLen[v], a);
  }
  if (netError[0]) Serial.printf("--- error: %s\n", netError);
  xSemaphoreGive(lock);
}

static int fakeX = -1, fakeY = -1;
static bool clicked(int &x, int &y) {
  static char line[24];
  static int len;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') {
      line[len] = 0;
      if (!strcmp(line, "shot")) screenshot();
      if (!strcmp(line, "stats")) printStats();
      if (!strcmp(line, "fetch")) fetchAll = true;
      if (!strncmp(line, "tap ", 4)) sscanf(line + 4, "%d %d", &fakeX, &fakeY);
      len = 0;
    } else if (len < 23) line[len++] = c;
  }
  M5.update();
  if (fakeX >= 0) { x = fakeX; y = fakeY; fakeX = -1; return true; }
  auto t = M5.Touch.getDetail();
  if (!t.wasClicked()) return false;
  x = t.x;
  y = t.y;
  return true;
}

void setup() {
  M5.begin();
  Serial.begin(115200);
  M5.Display.setRotation(1);                        // portrait on the CoreS3, as the other demos
  lock = xSemaphoreCreateMutex();
  for (int v = 0; v < NVIEW; v++) pic[v] = (uint8_t *)bigAlloc(PIC_MAX);
  txt = (char *)bigAlloc(TXT_MAX);
  area.setPsram(true);
  area.createSprite(W, AREA_H);
  loadSettings();
  if (!connectWifi()) {
    status("Welcome", "Opening setup...");
    delay(2000);
    runSetupPortal();                               // restarts when done
  }
  if (!tz[0] || !haveLocation) {                   // not set yet: guess them, change them in Setup
    status("Looking up your rough location", "ip-api.com");
    char zone[48];
    float lat, lon;
    if (guessPlace(lat, lon, zone, sizeof zone)) {
      if (!haveLocation) saveLocation(lat, lon);
      if (!tz[0] && zone[0]) saveZone(zone);
      loadSettings();
    }
    if (!tz[0]) strcpy(tz, ZONES[0][1]);
  }
  setClock();
  xTaskCreatePinnedToCore(netTask, "net", 12288, nullptr, 1, nullptr, 0);
  M5.Display.fillScreen(TFT_BLACK);
  drawBar();
  drawButtons();
  drawScreen();
  Serial.println("sun today ready");
}

void loop() {
  static uint32_t lastBar, lastDraw, lastGen;
  uint32_t ms = millis();
  int x, y;
  if (clicked(x, y)) touch(x, y);
  if (ms - lastBar >= 1000) { lastBar = ms; drawBar(); }
  if (lastGen != gen || ms - lastDraw >= 60000) {
    lastGen = gen;
    lastDraw = ms;
    drawScreen();
  }
  delay(5);
}

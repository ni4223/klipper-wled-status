// Klipper Status: a WLED usermod that turns a U-shaped LED strip into a Klipper printer
// status bar (idle, heating, print progress, paused, error, complete). Reads Moonraker.
// https://github.com/ni4223/klipper-wled-status
#include <HTTPClient.h>
#include <vector>
#include "wled.h"

class KlipperStatus : public Usermod {
private:
  // ===================================================================
  //  SETUP: the defaults for a fresh install. Every value here can also be
  //  changed later WITHOUT rebuilding, in WLED Config > Usermods > KlipperStatus
  //  (a saved value there wins over the default here).
  //  The strip is a U: LEFT side, MIDDLE (bottom of the U), RIGHT side.
  //  Set WLED's LED count to leftLeds + middleLeds + rightLeds.
  // ===================================================================
  String   printerIp   = "";               // printer (Moonraker) IP, e.g. "192.168.1.50"
  uint16_t printerPort = 7125;             // Moonraker port
  String   apiKey      = "";               // only if Moonraker needs an API key
  uint16_t leftLeds    = 20;               // LEDs on the left side
  uint16_t middleLeds  = 20;               // LEDs on the bottom of the U
  uint16_t rightLeds   = 20;               // LEDs on the right side
  bool     dataAtLeft  = true;             // true = data wire enters at the LEFT tip
  uint8_t  idleLevel   = 70;               // Idle brightness in % of the other states
  // ===================================================================

  uint16_t idleTimeoutMin = 30;
  bool enabled = true;   // false = usermod stops drawing/polling so WLED segments show through

  // LED LAYOUT, worked out from SETUP by computeLayout() (no need to edit).
  // Ranges are {start, stop}, stop = one past the last LED.
  uint16_t segLeft[2]   = {0, 0};   // left side progress run
  bool     LEFT_REV     = true;     //   fills corner -> tip
  uint16_t segMiddle[2] = {0, 0};   // middle, white while printing
  uint16_t segRight[2]  = {0, 0};   // right side progress run
  bool     RIGHT_REV    = false;    //   fills corner -> tip

  // Data at the left tip:  LED 0 = left tip -> left corner -> middle -> right corner -> right tip.
  // Data at the right tip: the same, mirrored. Both sides always fill corner -> tip.
  void computeLayout() {
    uint16_t leftStart  = dataAtLeft ? 0 : rightLeds + middleLeds;
    uint16_t midStart   = dataAtLeft ? leftLeds : rightLeds;
    uint16_t rightStart = dataAtLeft ? leftLeds + middleLeds : 0;
    segLeft[0]   = leftStart;  segLeft[1]   = leftStart + leftLeds;
    segMiddle[0] = midStart;   segMiddle[1] = midStart + middleLeds;
    segRight[0]  = rightStart; segRight[1]  = rightStart + rightLeds;
    LEFT_REV  = dataAtLeft;
    RIGHT_REV = !dataAtLeft;
  }

  enum PrintState { PS_OFF, PS_IDLE, PS_HEATING, PS_PRINTING, PS_PAUSED, PS_ERROR, PS_COMPLETE };
  PrintState state = PS_OFF;
  float progress = 0.0f;
  int totalLayer = 0;
  int curLayer = 0;
  bool heating = false;
  bool manualHeat = false;   // Heating came from a preheat with no print running
  bool pauseIssue = false;   // paused because of a problem (clog, runout, error), not by you
  uint8_t heaterCount = 0;   // heaters checked in the last poll (shown in /json/info)
  unsigned long lastOk = 0;
  unsigned long idleStartedAt = 0;
  unsigned long completeStartedAt = 0;
  bool wasConnected = false;
  String lastPrinterState = "";

  static const char _name[];

  uint8_t scaleBri(uint8_t val) { return scale8(val, strip.getBrightness()); }

  // w = the strip's dedicated white LED (0 = off)
  void setPixel(uint16_t i, uint8_t r, uint8_t g, uint8_t b, uint8_t w = 0) {
    strip.setPixelColor(i, RGBW32(scaleBri(r), scaleBri(g), scaleBri(b), scaleBri(w)));
  }

  void fillAll(uint8_t r, uint8_t g, uint8_t b) {
    for (uint16_t i = 0; i < strip.getLengthTotal(); i++) setPixel(i, r, g, b);
  }

  void fillSegBri(uint16_t seg[2], uint8_t r, uint8_t g, uint8_t b, float bri, uint8_t w = 0) {
    for (uint16_t i = seg[0]; i < seg[1]; i++)
      setPixel(i, (uint8_t)(r * bri), (uint8_t)(g * bri), (uint8_t)(b * bri), (uint8_t)(w * bri));
  }

  float breathe(float speedHz = 0.5f) {
    float t = millis() * 0.001f * speedHz * 2.0f * PI;
    float v = (sin(t) + 1.0f) * 0.5f;
    return v * v;
  }

  float getLayerProgress() {
    // Green fill = Moonraker display_status.progress (the % on the printer screen).
    // Layers still decide when printing starts (see applyPoll).
    return progress;
  }

  void drawOff() { fillAll(0, 0, 0); }

  void drawIdle() {
    // Soft breathing on the white LED (30%-70% of WLED brightness, one breath every 8 s),
    // plus a faint color hint from the RGB LEDs that slowly drifts through the rainbow
    // (one loop every 3 min). The hint breathes with the white, so it stays a hint.
    // Hint strength vs. the white, BEFORE WLED's gamma 2.2: 0.6 comes out at ~1/3 of
    // the white's output (0.15 was crushed to almost nothing by the gamma).
    const float tint = 0.6f;
    float t = (millis() % 8000) * (2.0f * PI / 8000.0f);        // % keeps it smooth after days of uptime
    float b = 0.5f + 0.2f * sinf(t);
    uint8_t w = (uint8_t)(255 * b * idleLevel / 100.0f);
    uint8_t hue = (uint8_t)((millis() % 180000UL) * 256UL / 180000UL);
    CRGB hint;
    hsv2rgb_spectrum(CHSV(hue, 255, (uint8_t)(w * tint)), hint);
    for (uint16_t i = 0; i < strip.getLengthTotal(); i++)
      setPixel(i, hint.r, hint.g, hint.b, w);
  }

  void drawHeating() {
    // Candle flicker on the whole strip: orange, every LED flickers on its own
    // between 30% and 70%. Two Perlin-noise layers make it look like a flame:
    // a slow sway (about 0.8 per second) plus a faster flicker (about 3 per second).
    // Neighbouring LEDs share some noise, so the flicker ripples instead of sparkling.
    const float dimBri = 0.30f;
    const float maxBri = 0.70f;
    const uint8_t cR = 255, cG = 120, cB = 0;
    const uint32_t t = millis();
    const uint16_t n = strip.getLengthTotal();
    for (uint16_t i = 0; i < n; i++) {
      uint8_t sway    = perlin8(i * 48,         t / 5);       // 256 = one noise cell
      uint8_t flicker = perlin8(i * 48 + 20000, t - t / 4);   // 0.75x speed, no overflow
      float f = (sway * 0.6f + flicker * 0.4f - 48.0f) / 160.0f;  // noise sits mostly in 48..208
      float bri = dimBri + (maxBri - dimBri) * constrain(f, 0.0f, 1.0f);
      setPixel(i, (uint8_t)(cR * bri), (uint8_t)(cG * bri), (uint8_t)(cB * bri));
    }
  }

  // Progress-fill one run in its direction (rev = start from the stop end).
  // Lit = (r,g,b). Unlit = same color dimmed to dimB, or (ur,ug,ub) when useUnlit.
  // The LED at the fill edge fades from the unlit color to the lit color as the
  // % moves through it, so the bar grows smoothly instead of one whole LED at a time.
  void fillRun(uint16_t seg[2], bool rev, float frac,
               uint8_t r, uint8_t g, uint8_t b, float dimB,
               bool useUnlit=false, uint8_t ur=0, uint8_t ug=0, uint8_t ub=0) {
    uint16_t len = seg[1]-seg[0];
    float exact = constrain(frac,0.f,1.f)*len;  // e.g. 63% of 20 LEDs = 12.6
    uint16_t full = (uint16_t)exact;            // fully lit LEDs (12)
    float part = exact - full;                  // how far the edge LED is lit (0.6)
    uint8_t dr = useUnlit ? ur : (uint8_t)(r*dimB);
    uint8_t dg = useUnlit ? ug : (uint8_t)(g*dimB);
    uint8_t db = useUnlit ? ub : (uint8_t)(b*dimB);
    auto mix = [part](uint8_t from, uint8_t to) { return (uint8_t)(from + (to - from) * part); };
    for (uint16_t i = 0; i < len; i++) {
      uint16_t idx = rev ? (seg[1]-1-i) : (seg[0]+i);
      if (i < full) setPixel(idx, r, g, b);
      else if (i == full) setPixel(idx, mix(dr, r), mix(dg, g), mix(db, b));  // edge LED
      else setPixel(idx, dr, dg, db);
    }
  }

  void drawPrinting() {
    fillSegBri(segMiddle, 0, 0, 0, 1.0f, 255);   // white LED only
    float p = constrain(getLayerProgress(), 0.0f, 1.0f);
    float dimB = 0.10f;
    // Single loop: left and right each fill to the same % of their own length.
    fillRun(segLeft,  LEFT_REV,  p, 0,255,0, dimB);
    fillRun(segRight, RIGHT_REV, p, 0,255,0, dimB);
  }

  void drawPaused() {
    fillSegBri(segMiddle, 0, 0, 0, 1.0f, 255);   // white LED only
    float p = constrain(getLayerProgress(), 0.0f, 1.0f);
    // Paused colors: done = green, not done = full blue when you paused it, full red
    // when the printer paused itself because of a problem (see consoleShowsIssue).
    uint8_t ur = pauseIssue ? 255 : 0;
    uint8_t ub = pauseIssue ? 0 : 255;
    fillRun(segLeft,  LEFT_REV,  p, 0,255,0, 0.0f, true, ur,0,ub);
    fillRun(segRight, RIGHT_REV, p, 0,255,0, 0.0f, true, ur,0,ub);
  }

  void drawError() {
    float b = 0.2f + 0.8f * breathe(1.0f);
    fillAll((uint8_t)(255*b), 0, 0);
  }

  void drawComplete() {
    unsigned long elapsed = millis() - completeStartedAt;
    if (elapsed < 3000) {
      bool on = ((elapsed/500)%2)==0;
      fillAll(0, on?255:80, 0);
    } else if (elapsed < 63000) {
      uint16_t n = strip.getLengthTotal();
      for (uint16_t i = 0; i < n; i++) {
        uint8_t hue = (uint8_t)((i*256/n) + (millis()/10));
        uint32_t c = ColorFromPalette(PartyColors_gc22, hue, scaleBri(200), LINEARBLEND);
        strip.setPixelColor(i, c);
      }
    } else {
      state = PS_IDLE; idleStartedAt = millis();
    }
  }

  bool isIdleState(const String& ps) {
    return ps=="standby"||ps=="idle"||ps=="ready"||ps=="cancelled";
  }

  // ---- Moonraker poll runs in its own FreeRTOS task ------------------------
  // Moonraker takes ~0.2 s to answer (seconds if the printer is off). Polling
  // from loop() froze every animation for that long, every 1.2 s. Now the HTTP
  // request runs in a background task, and loop() only applies the result.
  struct PollResult {
    String ps;
    int totalLayer = 0;
    int curLayer = 0;
    float progress = 0.0f;
    bool heating = false;
    uint8_t heaters = 0;   // how many heaters were checked (for /json/info)
    bool pauseIssue = false;
  };
  SemaphoreHandle_t pollLock = nullptr;  // guards printerIp/printerPort/apiKey + pollResult/pollReady
  TaskHandle_t pollTask = nullptr;
  PollResult pollResult;
  bool pollReady = false;

  static void pollTaskMain(void* arg) {
    KlipperStatus* self = static_cast<KlipperStatus*>(arg);
    for (;;) {
      unsigned long start = millis();
      if (self->enabled) self->fetchMoonraker();
      unsigned long took = millis() - start;
      vTaskDelay(pdMS_TO_TICKS(took < 1150 ? 1200 - took : 50));  // poll every 1.2 s
    }
  }

  // Heaters to watch. Used only by the poll task, so no lock needed. Starts with the
  // usual two and is replaced by Klipper's own list after the first answer.
  std::vector<String> heaterNames = {"heater_bed", "extruder"};
  String heaterArgs = "&heater_bed=temperature,target&extruder=temperature,target";

  void updateHeaterList(JsonArray list) {
    if (list.isNull() || list.size() == 0) return;   // Klipper not ready yet: keep the old list
    std::vector<String> names;
    String args;
    for (JsonVariant v : list) {
      if (names.size() >= 16) break;                 // keeps the URL and reply bounded
      String n = v.as<const char*>();
      if (n.isEmpty()) continue;
      String enc = n; enc.replace(" ", "%20");       // e.g. "heater_generic chamber_heater"
      args += "&" + enc + "=temperature,target";
      names.push_back(n);
    }
    if (!names.empty() && args != heaterArgs) { heaterNames = names; heaterArgs = args; }
  }

  // ---- Why did it pause? ---------------------------------------------------
  // Klipper doesn't say. When the printer pauses itself (clog, filament runout,
  // a macro error) it writes an error line ("!! ...") or a runout message to the
  // console. While paused, the poll task reads the last 30 console lines and looks
  // for one from 15 s before the pause on. Found = issue pause: red instead of blue.
  // Poll task only, so no lock needed.
  bool taskHadAnswer = false;   // at least one answer since boot
  bool taskPaused = false;
  uint32_t pauseSince = 0;      // printer clock: look at console lines from here on
  bool issueFound = false;

  // HTTP Date header ("Thu, 10 Dec 2026 09:05:07 GMT") -> seconds since 1970, 0 if unreadable
  static uint32_t parseHttpDate(const String& s) {
    char mon[4] = {0};
    int d, y, hh, mm, ss;
    if (sscanf(s.c_str(), "%*3s, %d %3s %d %d:%d:%d", &d, mon, &y, &hh, &mm, &ss) != 6) return 0;
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char* p = strstr(months, mon);
    if (!p || (p - months) % 3 || y < 1970) return 0;
    int m = (p - months) / 3 + 1;
    y -= m <= 2;                                    // days since 1970 (days_from_civil)
    int era = y / 400;
    unsigned yoe = y - era * 400;
    unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;
    return (uint32_t)(days * 86400 + hh * 3600 + mm * 60 + ss);
  }

  // Poll task: true if a console line at or after `since` (printer clock, 0 = any)
  // is an error ("!! ...") or mentions a runout.
  bool consoleShowsIssue(const String& ip, uint16_t port, const String& key, uint32_t since) {
    HTTPClient http;
    if (!http.begin("http://"+ip+":"+String(port)+"/server/gcode_store?count=30")) return false;
    if (!key.isEmpty()) http.addHeader("X-Api-Key", key);
    http.setTimeout(2000);
    bool found = false;
    if (http.GET() == 200) {
      StaticJsonDocument<128> filter;   // keep only these fields of each line
      filter["result"]["gcode_store"][0]["message"] = true;
      filter["result"]["gcode_store"][0]["time"] = true;
      filter["result"]["gcode_store"][0]["type"] = true;
      DynamicJsonDocument doc(8192);
      if (!deserializeJson(doc, http.getStream(), DeserializationOption::Filter(filter))) {
        for (JsonObject e : doc["result"]["gcode_store"].as<JsonArray>()) {
          if ((e["time"] | 0.0) < (double)since) continue;
          if (strcmp(e["type"] | "", "response") != 0) continue;   // not commands someone typed
          String msg = e["message"] | "";
          msg.toLowerCase();
          if (msg.startsWith("!!") || msg.indexOf("runout") >= 0) { found = true; break; }
        }
      }
    }
    http.end();
    return found;
  }

  // Runs in the poll task. Hands over a result only when Moonraker answered and
  // the JSON parsed, so a dead printer still turns into Error after 10 s.
  void fetchMoonraker() {
    if (WiFi.status() != WL_CONNECTED) return;
    xSemaphoreTake(pollLock, portMAX_DELAY);
    String ip = printerIp, key = apiKey;
    uint16_t port = printerPort;
    xSemaphoreGive(pollLock);
    if (ip.isEmpty()) return;

    HTTPClient http;
    // print_stats + display_status, Klipper's heater list, and temperature + target of
    // every heater from the last list (bed, every nozzle, chamber, ...).
    String url = "http://"+ip+":"+String(port)+"/printer/objects/query?print_stats&display_status&heaters=available_heaters"+heaterArgs;
    if (!http.begin(url)) return;
    if (!key.isEmpty()) http.addHeader("X-Api-Key", key);
    http.setTimeout(2000);
    const char* hdrs[] = {"Date"};
    http.collectHeaders(hdrs, 1);       // printer's clock, to line up console lines with the pause
    int code = http.GET();
    bool ok = false;
    PollResult r;
    uint32_t printerNow = 0;
    if (code == 200) {
      printerNow = parseHttpDate(http.header("Date"));
      DynamicJsonDocument doc(4096);
      if (!deserializeJson(doc, http.getStream())) {
        JsonObject s = doc["result"]["status"];
        r.ps = (const char*)(s["print_stats"]["state"]|"standby");
        r.totalLayer = s["print_stats"]["info"]["total_layer"]|0;
        r.curLayer = s["print_stats"]["info"]["current_layer"]|0;
        r.progress = s["display_status"]["progress"]|0.0f;
        // Heating = any heater more than 2 C below its target
        for (const String& h : heaterNames) {
          JsonObject o = s[h];
          if ((o["target"]|0.f) > (o["temperature"]|0.f)+2) r.heating = true;
        }
        r.heaters = heaterNames.size();
        updateHeaterList(s["heaters"]["available_heaters"]);
        ok = true;
      }
    }
    http.end();
    if (!ok) return;

    // Issue pause: keep reading the console while paused until a problem line shows up.
    if (r.ps == "paused") {
      if (!taskPaused) {
        taskPaused = true;
        issueFound = false;
        // Already paused at boot: we don't know when it began, so check all 30 lines.
        pauseSince = (taskHadAnswer && printerNow) ? printerNow - 15 : 0;
      }
      if (!issueFound) issueFound = consoleShowsIssue(ip, port, key, pauseSince);
    } else {
      taskPaused = false;
      issueFound = false;
    }
    taskHadAnswer = true;
    r.pauseIssue = issueFound;

    xSemaphoreTake(pollLock, portMAX_DELAY);
    pollResult = r;
    pollReady = true;
    xSemaphoreGive(pollLock);
  }

  // Runs in loop(): takes the newest poll result (if any) and runs the state machine.
  void applyPoll() {
    if (!pollLock || xSemaphoreTake(pollLock, 0) != pdTRUE) return;  // never wait in loop()
    bool ready = pollReady;
    PollResult r;
    if (ready) { r = pollResult; pollReady = false; }
    xSemaphoreGive(pollLock);
    if (!ready) return;

    const String& ps = r.ps;
    totalLayer = r.totalLayer;
    curLayer = r.curLayer;
    // Within one print the % only goes up. While paused (and for a few seconds after
    // resume) Klipper drops the slicer's M73 % and falls back to the file position,
    // which is lower (seen: 16% -> 5.8%), so a lower value there is ignored.
    bool samePrint = (ps=="printing" || ps=="paused") && (state==PS_PRINTING || state==PS_PAUSED);
    progress = samePrint ? max(progress, r.progress) : r.progress;
    heating = r.heating;
    heaterCount = r.heaters;
    pauseIssue = r.pauseIssue;
    lastPrinterState = ps;

    PrintState ns = state;
    if (ps=="printing") ns = PS_PRINTING;
    else if (ps=="paused") ns = PS_PAUSED;
    else if (ps=="complete") { if(state!=PS_COMPLETE&&state!=PS_IDLE&&state!=PS_OFF){ns=PS_COMPLETE;completeStartedAt=millis();}}
    else if (ps=="error") ns = PS_ERROR;
    else if (isIdleState(ps)) {
      if(state==PS_PRINTING||state==PS_HEATING||state==PS_PAUSED||state==PS_ERROR){ns=PS_IDLE;idleStartedAt=millis();}
    }

    // Heating override: heaters active and first layer not started
    if (heating && curLayer < 1) ns = PS_HEATING;
    // Stay heating until first layer begins, unless idle/cancelled
    if (state==PS_HEATING && curLayer < 1 && !isIdleState(ps)) ns = PS_HEATING;

    // Manual preheat with no print running: Klipper keeps the last print's layer
    // number until the next print starts, so the layer gate above can't see it.
    // Any heater warming up -> Heating; when it stops warming up -> Idle.
    bool noPrint = isIdleState(ps) || ps=="complete";
    if (noPrint && heating) { ns = PS_HEATING; manualHeat = true; }
    else if (noPrint && manualHeat && state==PS_HEATING) { ns = PS_IDLE; idleStartedAt = millis(); manualHeat = false; }
    if (!noPrint) manualHeat = false;   // a print started: the layer gate above takes over

    if (ns!=state) state=ns;
    lastOk=millis(); wasConnected=true;
  }

public:
  void setup() override {
    state=PS_IDLE; idleStartedAt=millis(); lastOk=millis(); strip.fill(0);
    computeLayout();
    if (!pollLock) pollLock = xSemaphoreCreateMutex();
    if (pollLock && !pollTask) xTaskCreate(pollTaskMain, "KlipperPoll", 8192, this, 1, &pollTask);
  }

  void loop() override {
    if (!enabled) return;   // paused: no polling, no state changes while you edit segments
    applyPoll();
    if (wasConnected && millis()-lastOk>10000) state=PS_ERROR;
    if (state==PS_IDLE && idleTimeoutMin>0 && millis()-idleStartedAt>(unsigned long)idleTimeoutMin*60000UL) state=PS_OFF;
  }

  void handleOverlayDraw() override {
    if (!enabled) return;   // let WLED's own segments/effects render untouched
    switch(state) {
      case PS_OFF: drawOff(); break;
      case PS_IDLE: drawIdle(); break;
      case PS_HEATING: drawHeating(); break;
      case PS_PRINTING: drawPrinting(); break;
      case PS_PAUSED: drawPaused(); break;
      case PS_ERROR: drawError(); break;
      case PS_COMPLETE: drawComplete(); break;
    }
  }

  void addToConfig(JsonObject& root) override {
    JsonObject top=root.createNestedObject(FPSTR(_name));
    top["ip"]=printerIp;top["port"]=printerPort;top["api"]=apiKey;top["idleTimeoutMin"]=idleTimeoutMin;
    top["enabled"]=enabled;
    // Layout as plain counts (this usermod never saved LED ranges, so nothing old can clash)
    top["leftLeds"]=leftLeds;top["middleLeds"]=middleLeds;top["rightLeds"]=rightLeds;
    top["dataAtLeft"]=dataAtLeft;top["idleLevel"]=idleLevel;
  }

  bool readFromConfig(JsonObject& root) override {
    JsonObject top=root[FPSTR(_name)];if(top.isNull()) return false;
    if (pollLock) xSemaphoreTake(pollLock, portMAX_DELAY);   // the poll task reads these
    printerIp=top["ip"]|printerIp;printerPort=top["port"]|printerPort;
    apiKey=top["api"]|apiKey;
    if (pollLock) xSemaphoreGive(pollLock);
    enabled=top["enabled"]|enabled;
    idleTimeoutMin=top["idleTimeoutMin"]|idleTimeoutMin;
    leftLeds=constrain((int)(top["leftLeds"]|leftLeds), 0, 1000);
    middleLeds=constrain((int)(top["middleLeds"]|middleLeds), 0, 1000);
    rightLeds=constrain((int)(top["rightLeds"]|rightLeds), 0, 1000);
    dataAtLeft=top["dataAtLeft"]|dataAtLeft;
    idleLevel=constrain((int)(top["idleLevel"]|idleLevel), 0, 100);
    computeLayout();
    // Returning false while a key is missing makes WLED re-save this config once, which adds it.
    return !top["idleTimeoutMin"].isNull() && !top["leftLeds"].isNull();
  }

  // Short hints next to each field on the Config > Usermods page
  void appendConfigData() override {
    oappend(F("addInfo('KlipperStatus:ip',1,'printer IP');"));
    oappend(F("addInfo('KlipperStatus:api',1,'only if Moonraker needs one');"));
    oappend(F("addInfo('KlipperStatus:leftLeds',1,'LEDs, left side');"));
    oappend(F("addInfo('KlipperStatus:middleLeds',1,'LEDs, bottom of the U');"));
    oappend(F("addInfo('KlipperStatus:rightLeds',1,'LEDs, right side');"));
    oappend(F("addInfo('KlipperStatus:dataAtLeft',1,'selected = data wire at the left tip');"));
    oappend(F("addInfo('KlipperStatus:idleLevel',1,'% brightness when idle');"));
    oappend(F("addInfo('KlipperStatus:idleTimeoutMin',1,'min until lights off');"));
  }

  void addToJsonInfo(JsonObject& root) override {
    JsonObject user=root["u"];if(user.isNull()) user=root.createNestedObject("u");
    JsonArray a=user.createNestedArray(FPSTR(_name));
    const char* states[]={"Off","Idle","Heating","Printing","Paused","Error","Complete"};
    String info=states[state];
    if(state==PS_PAUSED&&pauseIssue) info+=" (issue)";
    if(state==PS_PRINTING||state==PS_PAUSED) info+=" "+String(curLayer)+"/"+String(totalLayer)+" ("+String((int)(getLayerProgress()*100))+"%)";
    info+=" ["+lastPrinterState+"] "+String(heaterCount)+" heaters";
    a.add(info);
  }

  uint16_t getId() override { return 0xBEF1; }
};

const char KlipperStatus::_name[] PROGMEM = "KlipperStatus";
static KlipperStatus klipper_status_usermod;
REGISTER_USERMOD(klipper_status_usermod);

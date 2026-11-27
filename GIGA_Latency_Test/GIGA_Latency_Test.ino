/*
  GIGA Latency Test — Arduino GIGA R1 WiFi
  ELEC 491 · Group 208 · Multichannel Remote Voltmeter (MRV) latency rig

  What it does
    The GIGA plays the operator's tablet. It joins the Opta's Wi-Fi ("EVR-Voltmeter"), opens the same
    WebSocket the HMI uses (ws://192.168.4.1/ws), and runs timed trials:

      1. Confirm CH1 reads OFF (below 5 V for 1 s)            wire a LOW
      2. Wait a random 1–3 s (picked once per trial)
      3. Wire a HIGH  → transistor → relay closes → 120 V on the QEED.   Lab computer sees the START.
      4. Watch every reading that arrives over Wi-Fi. Stable = last 3 NEW readings all above 100 V and
         within ±0.5% of their own average (the same rule the Opta uses for wire c).
      5. Stable → wire d HIGH (lab computer sees the END), wire a LOW (relay opens).
         Nothing stable within 5 s → TIMEOUT, wire a LOW.
      6. Wire d back LOW after 300 ms, next trial.

    While a run is going, the GIGA prints a CONTINUOUS STREAM over USB, one CSV line per reading it
    receives from the Opta, plus one line at the exact moment wire a or wire d switches:
        time_s,trial,a,d,ch1_V,seq,new_reading,event
        12.345,3,1,0,62.3,513,1,            ← a reading (time since "g", wire states at that moment)
        12.610,3,1,1,119.9,516,1,d_on       ← wire d just went HIGH
    Each trial also gets a one-line summary starting "# TRIAL" (machine-readable, kept out of the
    stream). Every non-stream line starts with '#'; tools/giga_log.py saves the stream and the trial
    summaries to two CSV files.

  Serial Monitor: 115200 baud, line ending "Newline". Type a command + Enter:
      g        start the run                      x        abort now (wire a and d LOW)
      n 300    set number of trials (default 10)  s        status
      w        live readings on/off               h        help
      a        toggle wire a by hand (idle only — the relay will click)
      d        toggle wire d by hand (idle only)

  Works with Opta firmware opta-0.4.0 or later (uses the "seq" reading counter). With older firmware
  it falls back to "value changed = new reading".

  Board: "Arduino GIGA R1" (Boards Manager → "Arduino Mbed OS Giga Boards"). No extra libraries.
*/

#include <WiFi.h>

// ================================================================ SETTINGS
static const char*  WIFI_SSID = "EVR-Voltmeter";        // must match the Opta (AP_SSID / AP_PASS)
static const char*  WIFI_PASS = "voltmeter1";
static const IPAddress OPTA_IP(192, 168, 4, 1);
static const uint16_t OPTA_PORT = 80;

// ---- Pins (← confirm with Felix) ----------------------------------------------------------------
static const int PIN_A = A3;        // wire a: drives the 2N2222 base (through ~470 Ω) AND the lab computer
static const int PIN_D = A5;        // wire d: "stable reading received" to the lab computer

// ---- Stable rule (keep identical to the Opta's STABLE_* settings) ---------------------------------
static const float STABLE_MIN_V    = 100.0f;   // all 3 readings above this
static const float STABLE_BAND_PCT = 0.5f;     // and within ±this % of their own average
static const float OFF_V           = 5.0f;     // below this = voltage off

// ---- Trial timing ---------------------------------------------------------------------------------
static const uint32_t OFF_HOLD_MS       = 1000;   // CH1 must read OFF this long before a trial starts
static const uint32_t OFF_TIMEOUT_MS    = 10000;  // relay open but voltage still on after this → abort run
static const uint32_t RAND_MIN_MS       = 1000;   // random wait before switching on
static const uint32_t RAND_MAX_MS       = 3000;
static const uint32_t STABLE_TIMEOUT_MS = 5000;   // no stable reading after this → TIMEOUT
static const uint32_t D_HOLD_MS         = 300;    // wire d HIGH this long
static uint32_t       nTrials           = 10;     // change with "n 300"

// ---- Link -----------------------------------------------------------------------------------------
static const uint32_t WIFI_RETRY_MS  = 5000;
static const uint32_t WS_RETRY_MS    = 2000;
static const uint32_t WS_STALE_MS    = 2000;   // no message this long → link is dead (Opta heartbeat is 200 ms)

// ================================================================ STATE
WiFiClient ws;
bool     wsUp = false;
uint32_t lastMsgMs = 0, lastWifiTry = 0, lastWsTry = 0;
uint8_t  rx[1536]; size_t rxn = 0;

// latest reading from the Opta
float    curV = NAN;           // CH1 volts, NAN = no reading in the last message
uint32_t curSeq = 0;           // Opta's new-reading counter
bool     haveSeq = false;      // false = old Opta firmware, fall back to value change
bool     liveView = false;
float    lastValForFallback = NAN;

// trial state machine
enum State { IDLE, CONFIRM_OFF, PRE_WAIT, WAIT_STABLE, D_HOLD };
State    st = IDLE;
uint32_t trial = 0, stEnter = 0, offSince = 0, preWaitMs = 0;
uint32_t tA = 0, tRise = 0, tStable = 0, newReadings = 0;
float    hist[3]; uint8_t histN = 0; float settled = NAN;
uint32_t nOk = 0, nTimeout = 0; double sumStable = 0;
bool     manualA = false, manualD = false;
// wire switch times for the current trial (GIGA clock, ms; 0 = didn't happen) → CSV columns
uint32_t tAHigh = 0, tALow = 0, tDHigh = 0, tDLow = 0;
const char* trialResult = "";
uint32_t runT0 = 0;                  // millis() when "g" was typed: stream times count from here
bool     aOut = false, dOut = false; // current wire states, shown on every stream line

void enter(State s) { st = s; stEnter = millis(); }

// ================================================================ WEBSOCKET CLIENT (RFC 6455)
// The Opta's server sends unmasked frames. Frames we send (pong / close) must be masked.
void wsSend(uint8_t opcode, const uint8_t* data, size_t len) {
  uint8_t h[8]; size_t n = 0;
  h[n++] = 0x80 | opcode;
  h[n++] = 0x80 | (uint8_t)len;                           // only short control frames are ever sent
  uint8_t mask[4]; for (int k = 0; k < 4; k++) mask[k] = (uint8_t)random(256);
  memcpy(h + n, mask, 4); n += 4;
  ws.write(h, n);
  for (size_t k = 0; k < len; k++) { uint8_t b = data[k] ^ mask[k & 3]; ws.write(&b, 1); }
}

void wsClose(const char* why) {
  if (wsUp) { Serial.print("# link: WebSocket closed ("); Serial.print(why); Serial.println(")"); }
  ws.stop(); wsUp = false; rxn = 0; curV = NAN;
}

bool wsConnect() {
  if (!ws.connect(OPTA_IP, OPTA_PORT)) return false;
  ws.print("GET /ws HTTP/1.1\r\nHost: 192.168.4.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
           "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n");
  // read the response headers up to the blank line
  String status; String line; bool first = true; uint32_t t0 = millis();
  while (millis() - t0 < 2000) {
    if (!ws.available()) { delay(1); continue; }
    char c = ws.read();
    if (c == '\r') continue;
    if (c != '\n') { if (line.length() < 120) line += c; continue; }
    if (first) { status = line; first = false; }
    else if (line.length() == 0) break;
    line = "";
  }
  if (status.indexOf(" 101") < 0) {
    Serial.print("# link: Opta refused the WebSocket ("); Serial.print(status.length() ? status : String("no reply"));
    Serial.println("). Already 5 viewers?");
    ws.stop(); return false;
  }
  wsUp = true; rxn = 0; lastMsgMs = millis();
  Serial.println("# link: WebSocket connected to the Opta");
  return true;
}

void onMessage(char* msg);

void wsPoll() {
  while (ws.available() && rxn < sizeof rx) rx[rxn++] = (uint8_t)ws.read();
  while (rxn >= 2) {
    uint8_t op = rx[0] & 0x0F; size_t len = rx[1] & 0x7F, h = 2;
    if (len == 126) { if (rxn < 4) return; len = (size_t)rx[2] << 8 | rx[3]; h = 4; }
    else if (len == 127) { wsClose("frame too large"); return; }
    if (rx[1] & 0x80) h += 4;                             // server frames shouldn't be masked; skip key if so
    if (h + len >= sizeof rx) { wsClose("frame too large"); return; }
    if (rxn < h + len) return;                            // wait for the rest
    uint8_t* pl = rx + h;
    if (rx[1] & 0x80) { const uint8_t* m = rx + h - 4; for (size_t k = 0; k < len; k++) pl[k] ^= m[k & 3]; }
    if (op == 0x1) {
      char save = pl[len]; pl[len] = 0;                   // NUL-terminate in place for parsing
      lastMsgMs = millis();
      onMessage((char*)pl);
      pl[len] = save;
    } else if (op == 0x8) { wsSend(0x8, pl, len < 2 ? len : 2); wsClose("closed by Opta"); return; }
    else if (op == 0x9) { wsSend(0xA, pl, len); }
    memmove(rx, rx + h + len, rxn - (h + len)); rxn -= (h + len);
  }
}

void linkService() {
  uint32_t now = millis();
  if (WiFi.status() != WL_CONNECTED) {
    if (wsUp) wsClose("Wi-Fi lost");
    if (st == IDLE && now - lastWifiTry >= WIFI_RETRY_MS) {
      lastWifiTry = now;
      Serial.print("# link: joining Wi-Fi \""); Serial.print(WIFI_SSID); Serial.println("\" ...");
      if (WiFi.begin(WIFI_SSID, WIFI_PASS) == WL_CONNECTED) { Serial.print("# link: Wi-Fi joined, GIGA IP "); Serial.println(WiFi.localIP()); }
      else Serial.println("# link: Wi-Fi not found / wrong password, retrying");
    }
    return;
  }
  if (wsUp && (!ws.connected() || now - lastMsgMs > WS_STALE_MS)) wsClose(ws.connected() ? "no data for 2 s" : "disconnected");
  if (!wsUp && now - lastWsTry >= WS_RETRY_MS) { lastWsTry = now; wsConnect(); }
  if (wsUp) wsPoll();
}

// ================================================================ READINGS
void trialOnReading(bool fresh, uint32_t now);

void onMessage(char* msg) {
  // seq: Opta's counter of NEW CH1 readings
  char* p = strstr(msg, "\"seq\":");
  bool fresh;
  if (p) {
    uint32_t s = strtoul(p + 6, nullptr, 10);
    fresh = haveSeq ? (s != curSeq) : true;
    if (!haveSeq) haveSeq = true;
    curSeq = s;
  } else {
    fresh = false;                                         // old firmware: decided below by value change
  }
  // CH1 = first entry of "ch":[ ... ]; null entry or "v":null = no reading
  float v = NAN;
  p = strstr(msg, "\"ch\":[");
  if (p) {
    p += 6;
    if (strncmp(p, "null", 4) != 0) {
      char* q = strstr(p, "\"v\":");
      if (q && strncmp(q + 4, "null", 4) != 0) v = strtof(q + 4, nullptr);
    }
  }
  if (!strstr(msg, "\"seq\":")) {                          // fallback for firmware without seq
    fresh = !isnan(v) && v != lastValForFallback;
    lastValForFallback = v;
  }
  curV = v;
  uint32_t now = millis();
  if (liveView) {
    Serial.print("# live t="); Serial.print(now); Serial.print(" ms  CH1=");
    if (isnan(v)) Serial.print("--"); else Serial.print(v, 1);
    Serial.print(" V  seq="); Serial.print(curSeq); Serial.println(fresh ? "  (new)" : "");
  }
  streamLine(now, fresh, "");
  trialOnReading(fresh, now);
}

// ================================================================ TRIALS
// One stream line: time since "g", trial, wire a, wire d, CH1, seq, new-reading flag, event.
// Printed for every message from the Opta while a run is going, and at every wire switch.
void streamLine(uint32_t now, bool fresh, const char* event) {
  if (st == IDLE) return;
  char v[12] = "";
  if (!isnan(curV)) snprintf(v, sizeof v, "%.1f", curV);
  char line[96];
  snprintf(line, sizeof line, "%lu.%03lu,%lu,%d,%d,%s,%lu,%d,%s",
           (unsigned long)((now - runT0) / 1000), (unsigned long)((now - runT0) % 1000),
           (unsigned long)trial, aOut ? 1 : 0, dOut ? 1 : 0, v, (unsigned long)curSeq, fresh ? 1 : 0, event);
  Serial.println(line);
}

void setA(bool on) {
  digitalWrite(PIN_A, on ? HIGH : LOW);
  if (on != aOut) { aOut = on; streamLine(millis(), false, on ? "a_on" : "a_off"); }
}
void setD(bool on) {
  digitalWrite(PIN_D, on ? HIGH : LOW);
  if (on != dOut) { dOut = on; streamLine(millis(), false, on ? "d_on" : "d_off"); }
}

void abortRun(const char* why) {
  setA(false); setD(false); manualA = manualD = false;
  if (st != IDLE) { Serial.print("# run aborted: "); Serial.println(why); }
  enter(IDLE);
}

// One CSV line per trial, printed once wire d is back LOW (so all four wire times are known).
// a_high/a_low/d_high/d_low = GIGA clock (ms) when each wire switched; blank = didn't switch this trial.
void printCsv(const char* result) {
  Serial.print("# TRIAL "); Serial.print(trial); Serial.print(',');
  Serial.print(tAHigh); Serial.print(',');
  if (tALow)  Serial.print(tALow);  Serial.print(',');
  if (tDHigh) Serial.print(tDHigh); Serial.print(',');
  if (tDLow)  Serial.print(tDLow);  Serial.print(',');
  if (tRise) Serial.print(tRise - tA); Serial.print(',');
  if (tStable) Serial.print(tStable - tA); Serial.print(',');
  if (!isnan(settled)) Serial.print(settled, 2); Serial.print(',');
  Serial.print(newReadings); Serial.print(',');
  Serial.println(result);
}

void startTrial() {
  trial++;
  offSince = 0;
  enter(CONFIRM_OFF);
}

// Called for every message from the Opta.
void trialOnReading(bool fresh, uint32_t now) {
  if (st != WAIT_STABLE) return;
  if (isnan(curV)) { histN = 0; return; }                  // missed poll: start the run of readings over
  if (!fresh) return;                                     // same meter reading sent again
  newReadings++;
  if (!tRise && curV >= OFF_V) tRise = now;
  if (curV < STABLE_MIN_V) { histN = 0; return; }
  hist[0] = hist[1]; hist[1] = hist[2]; hist[2] = curV;
  if (histN < 3) histN++;
  if (histN < 3) return;
  float m = (hist[0] + hist[1] + hist[2]) / 3.0f, b = m * STABLE_BAND_PCT / 100.0f;
  for (int k = 0; k < 3; k++) if (fabsf(hist[k] - m) > b) return;
  // stable: END marker first, then open the relay
  setD(true);  tDHigh = millis();
  tStable = now; settled = m;
  setA(false); tALow = millis();
  nOk++; sumStable += (tStable - tA);
  trialResult = "OK";                                     // CSV line printed when wire d goes back LOW
  enter(D_HOLD);
}

void trialTick() {
  uint32_t now = millis();
  if (st == IDLE) return;
  if (!wsUp) { abortRun("lost the link to the Opta"); return; }

  switch (st) {
    case CONFIRM_OFF:
      setA(false);
      if (!isnan(curV) && curV < OFF_V) { if (!offSince) offSince = now; }
      else offSince = 0;
      if (offSince && now - offSince >= OFF_HOLD_MS) {
        preWaitMs = RAND_MIN_MS + (uint32_t)random(RAND_MAX_MS - RAND_MIN_MS + 1);   // picked ONCE per trial
        enter(PRE_WAIT);
      } else if (now - stEnter > OFF_TIMEOUT_MS) {
        abortRun("CH1 still reads ON with the relay open — check the relay wiring");
      }
      break;

    case PRE_WAIT:
      if (now - stEnter >= preWaitMs) {
        histN = 0; newReadings = 0; tRise = 0; tStable = 0; settled = NAN;
        tALow = tDHigh = tDLow = 0;
        tA = millis();
        setA(true);                                       // START: relay closes, lab computer sees wire a
        tAHigh = tA;
        enter(WAIT_STABLE);
      }
      break;

    case WAIT_STABLE:
      if (now - tA > STABLE_TIMEOUT_MS) {
        setA(false); tALow = millis();
        nTimeout++;
        trialResult = "TIMEOUT";
        enter(D_HOLD);                                    // d stays LOW on a timeout
      }
      break;

    case D_HOLD:
      if (now - stEnter >= D_HOLD_MS) {
        if (tDHigh) { setD(false); tDLow = millis(); }
        printCsv(trialResult);
        if (trial >= nTrials) {
          Serial.print("# done: "); Serial.print(trial); Serial.print(" trials, ");
          Serial.print(nOk); Serial.print(" OK, "); Serial.print(nTimeout); Serial.print(" timeouts");
          if (nOk) { Serial.print(", mean stable time "); Serial.print(sumStable / nOk, 0); Serial.print(" ms"); }
          Serial.println();
          enter(IDLE);
        } else startTrial();
      }
      break;

    default: break;
  }
}

// ================================================================ SERIAL COMMANDS
void printStatus() {
  Serial.print("# status: Wi-Fi "); Serial.print(WiFi.status() == WL_CONNECTED ? "joined" : "NOT joined");
  Serial.print(", WebSocket "); Serial.print(wsUp ? "up" : "DOWN");
  if (wsUp) { Serial.print(" (last message "); Serial.print(millis() - lastMsgMs); Serial.print(" ms ago)"); }
  Serial.println();
  Serial.print("# status: CH1 "); if (isnan(curV)) Serial.print("--"); else Serial.print(curV, 1);
  Serial.print(" V, seq "); Serial.print(curSeq); Serial.println(haveSeq ? "" : "  (Opta firmware without seq: using value change)");
  Serial.print("# status: trials "); Serial.print(nTrials); Serial.print(", wire a = pin "); Serial.print(PIN_A);
  Serial.print(" ("); Serial.print(digitalRead(PIN_A) ? "HIGH" : "LOW"); Serial.print("), wire d = pin "); Serial.print(PIN_D);
  Serial.print(" ("); Serial.print(digitalRead(PIN_D) ? "HIGH" : "LOW"); Serial.println(")");
  Serial.print("# status: "); Serial.println(st == IDLE ? "idle" : "RUNNING");
}

void printHelp() {
  Serial.println("# commands: g = start run, x = abort, n 300 = number of trials, s = status, w = live readings on/off,");
  Serial.println("#           a = toggle wire a by hand (relay clicks), d = toggle wire d by hand   (a/d only while idle)");
}

void handleSerial() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\r') continue;
    if (c != '\n') { if (line.length() < 40) line += c; continue; }
    line.trim();
    if (!line.length()) continue;
    char cmd = line[0]; String arg = line.substring(1); arg.trim();
    line = "";
    switch (cmd) {
      case 'g':
        if (st != IDLE) { Serial.println("# already running (x to abort)"); break; }
        if (!wsUp) { Serial.println("# not connected to the Opta yet — check Wi-Fi (s for status)"); break; }
        setA(false); setD(false); manualA = manualD = false;
        trial = 0; nOk = 0; nTimeout = 0; sumStable = 0;
        Serial.print("# run: "); Serial.print(nTrials); Serial.println(" trials. Times in ms from wire a HIGH. x = abort");
        Serial.println("# TRIALHDR trial,a_high_ms,a_low_ms,d_high_ms,d_low_ms,first_rise_ms,stable_ms,v_settled_V,new_readings,result");
        Serial.println("time_s,trial,a,d,ch1_V,seq,new_reading,event");
        runT0 = millis();
        startTrial();
        break;
      case 'x': abortRun("x typed"); Serial.println("# wire a LOW, wire d LOW"); break;
      case 'n': {
        long n = arg.toInt();
        if (n < 1 || n > 10000) { Serial.println("# usage: n 300"); break; }
        if (st != IDLE) { Serial.println("# can't change while running"); break; }
        nTrials = n; Serial.print("# trials = "); Serial.println(nTrials);
        break;
      }
      case 's': printStatus(); break;
      case 'w': liveView = !liveView; Serial.println(liveView ? "# live readings ON" : "# live readings OFF"); break;
      case 'a':
        if (st != IDLE) { Serial.println("# not while running"); break; }
        manualA = !manualA; setA(manualA);
        Serial.println(manualA ? "# wire a HIGH (relay should click CLOSED)" : "# wire a LOW (relay should click OPEN)");
        break;
      case 'd':
        if (st != IDLE) { Serial.println("# not while running"); break; }
        manualD = !manualD; setD(manualD);
        Serial.println(manualD ? "# wire d HIGH (3.3 V)" : "# wire d LOW (0 V)");
        break;
      case 'h': case '?': printHelp(); break;
      default: Serial.println("# unknown command (h for help)"); break;
    }
  }
}

// ================================================================ SETUP / LOOP
void setup() {
  pinMode(PIN_A, OUTPUT); setA(false);       // relay OFF from the very first instant
  pinMode(PIN_D, OUTPUT); setD(false);
  Serial.begin(115200);
  uint32_t t0 = millis(); while (!Serial && millis() - t0 < 3000) {}
  Serial.println("# GIGA Latency Test v1.2  (MRV / ELEC 491 Group 208)");
  randomSeed(analogRead(A0) ^ micros());
  printHelp();
  lastWifiTry = millis() - WIFI_RETRY_MS;     // try Wi-Fi straight away
}

void loop() {
  linkService();       // Wi-Fi + WebSocket, reads every message as it arrives
  trialTick();         // trial state machine
  handleSerial();      // commands
}

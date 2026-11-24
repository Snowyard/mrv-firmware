/*
  EVR Remote Voltmeter — Arduino Opta WiFi firmware, rev 0.4 (Modbus RTU + WebSockets)
  ELEC 491 · Group 208 · Bruno — Controls, Communication & HMI

  What this does
    1. Starts a Wi-Fi access point:  SSID "EVR-Voltmeter", password "voltmeter1", IP 192.168.4.1
    2. Serves the HMI pages (gzipped): full 8-channel view at  http://192.168.4.1/
       and the simple CH1 + temperature bench view at  http://192.168.4.1/simple
    3. WebSocket at  ws://192.168.4.1/ws : pushes the channel JSON to every connected viewer
       the moment a meter has a new reading, and at least 5 times a second (up to 5 viewers at once).
       Commands from the page arrive on the same socket.
    4. Fallback: GET /data returns the same JSON (older pages / debugging); POST /cmd accepts commands.

  Where the numbers come from (set SOURCE below)
    SOURCE_SIM     — simulated 8 channels, same behaviour as the browser simulator
    SOURCE_ANALOG  — the Opta's own inputs I1…I8 read as 0–10 V, scaled to volts AC
    SOURCE_MODBUS  — Modbus RTU master on the Opta's RS-485 port: one QEED voltmeter per channel,
                     plus an optional temperature sensor on the same bus   ← default

  Board: "Arduino Opta" (Boards Manager → "Arduino Mbed OS Opta Boards")
  Library (Library Manager): "ArduinoModbus" by Arduino (installs "ArduinoRS485" with it)
  See MODBUS_BRINGUP.md for wiring and the serial test commands. No extra library needed for WebSockets.

  Message contract (must match the comment block at the top of the HMI file):
    { "t": <uptime ms>, "seq": <new CH1 readings since boot>, "unit": {"batt":null,"temp":21.4,"fw":"opta-0.4.0"},
      "ch": [ {"v":120.4,"hz":60.0,"f":0}, ... 8 entries ... ] }      (temp null = no sensor / no reading)
    seq goes up by 1 each time the CH1 meter produces a NEW value (not on repeated polls of the same value).
    f: 0 ok, 1 fuse open, 2 over-range, 3 meter/ADC not responding.  v may be null.
    A channel entry of null = "no fresh reading this time" → the page greys it to STALE after 1.5 s.
*/

#include <WiFi.h>
#include "index_html.h"     // full 8-channel HMI  →  http://192.168.4.1/
#include "simple_html.h"    // CH1 + temperature  →  http://192.168.4.1/simple

// ================================================================ CONFIG
#define SOURCE_SIM     0
#define SOURCE_ANALOG  1
#define SOURCE_MODBUS  2
#define SOURCE         SOURCE_MODBUS      // ← SOURCE_ANALOG / SOURCE_SIM still available

static const char* AP_SSID    = "EVR-Voltmeter";
static const char* AP_PASS    = "voltmeter1";        // at least 8 characters
// ---- LATENCY TEST BUILD -------------------------------------------------------------------------
//  0 = normal product firmware.  1 = latency-test build: adds the "wire c" stable output, the
//  fast-poll option and test status lines. Everything else (Modbus, stable rule, WebSocket) is the
//  same code in both builds, so the test measures the product. The version line shows "-test".
#define LATENCY_TEST 0

#if LATENCY_TEST
static const char* FW_VERSION = "opta-0.4.0-test";
#else
static const char* FW_VERSION = "opta-0.4.0";
#endif
static const int N = 8;

#if SOURCE == SOURCE_MODBUS
#include <ArduinoRS485.h>
#include <ArduinoModbus.h>

// ---- RS-485 line settings. Must match EVERY device on the bus. --------------------------------
static const uint32_t MB_BAUD       = 9600;        // QE-POWER-M default (DIP1=1, DIP2=0 also forces 9600)
static const uint16_t MB_FRAMING    = SERIAL_8N1;  // QE-POWER-M default: no parity. Temp sensor must match.
static const uint32_t MB_TIMEOUT_MS = 150;         // wait this long for a reply before calling it a miss

// ---- Which Modbus address is wired to which channel. 0 = nothing fitted on that channel. -------
//      Today's protoboard test: one device at address 1 on CH1.
static const uint8_t METER_ADDR[N] = { 1, 0, 0, 0, 0, 0, 0, 0 };   // QE-POWER-M default address 1 on CH1
//      Eight QEED meters later:      { 1, 2, 3, 4, 5, 6, 7, 8 }

// ---- Register map: copy from the device's Modbus manual. ---------------------------------------
//  addr : register address as sent on the wire (0-based). If the manual says "40001" or "30001",
//         use 0; "40011" → 10. Some manuals already give 0-based hex (0x0000) — use as is.
//  table: HOLDING_REGISTERS (function 03) or INPUT_REGISTERS (function 04) — the manual says which.
//  type : U16 / S16 = one register;  U32 / S32 / F32 = two registers.
//  swap : true if the manual says the LOW word comes first ("word swapped", "CDAB").
//  scale: multiply the raw number by this to get volts / hertz (e.g. 0.1 if 2405 means 240.5 V).
enum RegType : uint8_t { U16, S16, U32, S32, F32 };
struct RegDef { int32_t addr; int table; RegType type; bool swap; float scale; };

// QE-POWER-M (manual Rev. A.1, register map p.17-18). Function 03 only. Floats are LSW-first → swap = true.
//   40359 RMS voltage [V]  → physical 358      40425 Frequency [Hz] → physical 424
//   40485 internal temperature [°C] → 484      (40001-based "logical" address minus 40001 = physical)
static const RegDef REG_VOLTS = { 358, HOLDING_REGISTERS, F32, true, 1.0f };
static const RegDef REG_HZ    = { 424, HOLDING_REGISTERS, F32, true, 1.0f };       // -1 = don't read frequency

// ---- Temperature sensor on the same RS-485 bus (optional). -------------------------------------
//      Must have its OWN address (different from every meter) and the same baud / framing.
// XY-MD02 temperature/humidity transmitter (Rookin). Function 04 (input registers), 8N1, 9600 default.
//   reg 0x0001 = temperature x10, signed (215 → 21.5 °C, -52 → -5.2 °C);  reg 0x0002 = humidity x10 (%RH).
//   Address: factory 1 (same as the QEED!). This board has no DIP switch: write holding reg 257 (0x0101).
//   Baud: factory 9600 → leave it, matches the QEED.
static const uint8_t TEMP_ADDR = 2;                                                 // set once with: w 1 257 2 ; 0 = no sensor
static const RegDef  REG_TEMP  = { 0x0001, INPUT_REGISTERS, S16, false, 0.1f };     // XY-MD02 temperature
static const uint32_t TEMP_STALE_MS = 5000;   // no good temperature reply for this long → show "—"

// ---- Spacing between bus transactions (Felix: "poll the QEED, short delay, then poll the temp sensor").
static const uint32_t MB_GAP_MS = 20;         // ← raise to 50–100 if a slow device misses replies

// ---- QEED measurement window, written to every fitted meter at start-up (register 40024 → 23). ---
//      The meter averages this many mains cycles into each RMS reading: 50 (default) = 0.83 s per new
//      reading at 60 Hz, 12 = 0.2 s, 6 = 0.1 s. Shorter = faster but noisier. The meter does NOT save
//      this through a power cycle, which is why the Opta writes it on every boot.
//      0 = leave whatever the meter has (its default is 50).
static const uint16_t QEED_WINDOW_CYCLES = 0;

static const float   OVER_RANGE_V = 300.0f;   // above this → OVER on the tile
static const uint8_t FAIL_LIMIT   = 3;        // this many misses in a row → "meter not responding" (f:3)
#endif

// ---- Stable-reading rule (shared with the GIGA test program; keep both identical) ---------------
//      CH1 is "stable" when its last 3 NEW readings are all above STABLE_MIN_V and all within
//      ±STABLE_BAND_PCT of their own average. Centred on the readings themselves, so mains drift
//      (117.9–120.6 V seen on the bench) doesn't matter. Below OFF_V counts as "voltage off".
static const float STABLE_MIN_V    = 100.0f;
static const float STABLE_BAND_PCT = 0.5f;
static const float OFF_V           = 5.0f;

#if LATENCY_TEST
// ---- Latency-test wiring --------------------------------------------------------------------------
//      Wire c: an Opta relay output closes the moment CH1 becomes stable and opens when CH1 drops
//      below OFF_V. The relay contacts must switch the LAB COMPUTER's own low-voltage logic signal,
//      never mains. Opta relay outputs are D0…D3 (front-panel outputs 1…4); LED_D0 is used for "AP up".
static const int  TEST_C_PIN     = D3;          // ← relay output 4 (ask Felix which one he wires)
static const int  TEST_C_LED     = LED_D3;      // status LED next to that output mirrors it
//      Fast poll: skip the frequency and temperature reads so CH1 is read about every 40 ms instead
//      of every ~134 ms. Only matters at short measurement windows (12 cycles or fewer).
static const bool TEST_FAST_POLL = true;
static const uint32_t TEST_MB_GAP_MS = 10;
#endif

#if SOURCE == SOURCE_ANALOG
static const float FULL_SCALE_VAC = 300.0f;   // 0–10 V on I1…I8 = 0–FULL_SCALE_VAC on the measured circuit
#endif

static const uint32_t SAMPLE_INTERVAL_MS = 200;   // SIM / ANALOG refresh (Modbus polls continuously)

// ================================================================ STATE
struct Channel { float v; float hz; uint8_t f; bool report; };
Channel ch[N];
float unitTemp = NAN;            // °C from the temperature sensor; NAN = none / stale
WiFiServer server(80);
int wifiStatus = WL_IDLE_STATUS;
bool verbose = false;
// 'T' timing printout: every CH1 poll with the time since 'T' was typed (like 'd' plus a timestamp).
bool timingMode = false;
bool timingStart = false;                // true until the first reading after 'T' (prints the header)
uint32_t timingT0 = 0;                   // millis() when 'T' was typed: the clock starts here and never resets
void timingReport(float v, uint32_t now);

uint32_t ch1Seq = 0;             // number of NEW CH1 readings since boot (sent as "seq")
bool wsPushNow = false;          // a meter produced a new value → push to viewers immediately
#if LATENCY_TEST
void testOnCh1(float v, bool newReading, uint32_t now);
#endif

// WebSocket viewers (see WEBSOCKETS section)
static const int      WS_MAX       = 5;
static const uint32_t WS_PUSH_MS   = 200;        // heartbeat: push at least this often even with no new reading
static const uint32_t WS_MIN_GAP_MS = 20;        // never push faster than this (protects slow viewers)
static const uint32_t WS_WRITE_TIMEOUT_MS = 100; // a viewer that can't take a message this fast is dropped

struct WsConn { WiFiClient c; bool used; uint8_t rx[128]; uint8_t rxn; };
WsConn ws[WS_MAX];
int  wsCount();
void wsAccept(WiFiClient& c, const String& key);
void wsService();
uint8_t plotMode = 0;            // 0 off, 1 = temperature, 2 = CH1 volts, 3 = CH1 stabilisation  (Arduino IDE Serial Plotter)
static const uint32_t PLOT_INTERVAL_MS = 500;
// 'B' stabilisation plot: CH1 volts, zoomed around its settled value, with the ±band of the latency-test rule drawn as two lines.
float stabTarget = 120.0f;                    // settled CH1 value (V); set by 'B' (current reading) or 'B <volts>'
static const float    STAB_BAND_PCT = 0.5f;   // band half-width, % of target (0.6 V at 120 V)
static const float    STAB_CLAMP_X  = 5.0f;   // voltage trace is held within settled ± 5 × band (117–123 V at 120 V) so the band stays visible
static const uint32_t STAB_PLOT_MS  = 100;    // 10 points per second

// ================================================================ MEASUREMENT: SIM
#if SOURCE == SOURCE_SIM
void readChannels() {
  static const float nom[N] = {120, 120, 120, 120, 240, 240, 120, 0};   // CH8 unconnected
  static int faultCh = -1; static uint32_t faultUntil = 0;
  uint32_t now = millis();
  if (now > faultUntil && random(0, 100) < 1) { faultCh = random(0, 7); faultUntil = now + 5000; }
  float t = now / 1000.0f;
  for (int i = 0; i < N; i++) {
    float v = nom[i] > 0 ? nom[i] * (1.0f + random(-600, 600) / 100000.0f) + 0.8f * sinf(t / 3.0f + i)
                         : 0.3f * random(0, 100) / 100.0f;
    ch[i] = { v, nom[i] > 0 ? 60.0f + random(-2, 2) / 100.0f : NAN, 0, true };
    if (i == faultCh && now < faultUntil) { ch[i].f = 1; ch[i].v = NAN; }      // fuse open
  }
}
void measurementSetup() {}
void measurementTick() { static uint32_t last = 0; if (millis() - last >= SAMPLE_INTERVAL_MS) { last = millis(); readChannels(); } }
#endif

// ================================================================ MEASUREMENT: ANALOG
#if SOURCE == SOURCE_ANALOG
// Opta inputs I1…I8 = A0…A7. 12-bit; Arduino's Opta scaling: Vin = raw × (3.249 / 4095) / 0.3034
static const int PINS[N] = {A0, A1, A2, A3, A4, A5, A6, A7};
void readChannels() {
  for (int i = 0; i < N; i++) {
    float vin = analogRead(PINS[i]) * (3.249f / 4095.0f) / 0.3034f;   // 0–10 V
    if (vin > 10.3f) { ch[i] = { NAN, NAN, 2, true }; continue; }     // over-range
    ch[i] = { vin / 10.0f * FULL_SCALE_VAC, NAN, 0, true };
  }
}
void measurementSetup() { analogReadResolution(12); }
void measurementTick() { static uint32_t last = 0; if (millis() - last >= SAMPLE_INTERVAL_MS) { last = millis(); readChannels(); } }
#endif

// ================================================================ MEASUREMENT: MODBUS RTU
#if SOURCE == SOURCE_MODBUS
#if LATENCY_TEST
static const bool     FAST_POLL  = TEST_FAST_POLL;
static const uint32_t BUS_GAP_MS = TEST_FAST_POLL ? TEST_MB_GAP_MS : MB_GAP_MS;
#else
static const bool     FAST_POLL  = false;          // product build: always read Hz + temperature
static const uint32_t BUS_GAP_MS = MB_GAP_MS;
#endif

struct MeterStat { uint32_t ok, miss; uint8_t streak; uint32_t lastOkMs; char lastErr[40]; };
MeterStat mstat[N];

const char* typeName(RegType t) { switch (t) { case U16: return "U16"; case S16: return "S16"; case U32: return "U32"; case S32: return "S32"; default: return "F32"; } }

// Read one value. Returns false on timeout / CRC / exception. raw[] gets the register words for debugging.
bool readValue(uint8_t id, const RegDef& r, float& out, uint16_t raw[2]) {
  int n = (r.type == U16 || r.type == S16) ? 1 : 2;
  if (ModbusRTUClient.requestFrom(id, r.table, r.addr, n) != n) return false;
  for (int k = 0; k < n; k++) raw[k] = (uint16_t)ModbusRTUClient.read();
  uint32_t w = (n == 1) ? raw[0] : (r.swap ? ((uint32_t)raw[1] << 16) | raw[0] : ((uint32_t)raw[0] << 16) | raw[1]);
  float x;
  switch (r.type) {
    case U16: x = (uint16_t)w; break;
    case S16: x = (int16_t)w;  break;
    case U32: x = (uint32_t)w; break;
    case S32: x = (int32_t)w;  break;
    default:  memcpy(&x, &w, 4); break;
  }
  if (!isfinite(x)) return false;
  out = x * r.scale;
  return true;
}

// ---- one voltmeter channel -------------------------------------------------------------------
void pollMeter(int i) {
  uint8_t id = METER_ADDR[i];
  float v = NAN, hz = NAN; uint16_t rv[2] = {0, 0}, rh[2] = {0, 0};
  bool okV = readValue(id, REG_VOLTS, v, rv);
  bool okH = true;
  if (okV && REG_HZ.addr >= 0 && !FAST_POLL) { delay(MB_GAP_MS); okH = readValue(id, REG_HZ, hz, rh); }

  MeterStat& s = mstat[i];
  if (okV) {
    s.ok++; s.streak = 0; s.lastOkMs = millis();
    // A changed value = the meter finished a new measurement window (repeated polls return the same value).
    static float lastV[N] = { NAN, NAN, NAN, NAN, NAN, NAN, NAN, NAN };
    bool fresh = (v != lastV[i]);
    lastV[i] = v;
    if (fresh) { wsPushNow = true; if (i == 0) ch1Seq++; }
    if (v > OVER_RANGE_V) ch[i] = { NAN, NAN, 2, true };
    else                  ch[i] = { v, okH ? hz : NAN, 0, true };
    if (i == 0 && timingMode) timingReport(v, s.lastOkMs);
#if LATENCY_TEST
    if (i == 0) testOnCh1(v, fresh, s.lastOkMs);
#endif
    if (verbose) {
      Serial.print("[mb] CH"); Serial.print(i + 1); Serial.print(" addr "); Serial.print(id);
      Serial.print("  raw 0x"); Serial.print(rv[0], HEX);
      if (REG_VOLTS.type >= U32) { Serial.print(" 0x"); Serial.print(rv[1], HEX); }
      Serial.print("  → "); Serial.print(v, 2); Serial.print(" V");
      if (REG_HZ.addr >= 0) { Serial.print("  "); Serial.print(hz, 2); Serial.print(" Hz"); }
      Serial.println();
    }
  } else {
    s.miss++; s.streak++;
    strncpy(s.lastErr, ModbusRTUClient.lastError() ? ModbusRTUClient.lastError() : "no reply", sizeof s.lastErr - 1);
    // One miss: send nothing for this channel (page goes STALE if it persists).
    // FAIL_LIMIT misses in a row: report "meter not responding".
    ch[i] = (s.streak >= FAIL_LIMIT) ? Channel{ NAN, NAN, 3, true } : Channel{ ch[i].v, ch[i].hz, ch[i].f, false };
    if (i == 0 && timingMode) timingReport(NAN, millis());
#if LATENCY_TEST
    if (i == 0) testOnCh1(NAN, false, millis());
#endif
    if (verbose) { Serial.print("[mb] CH"); Serial.print(i + 1); Serial.print(" addr "); Serial.print(id);
                   Serial.print("  MISS ("); Serial.print(s.lastErr); Serial.println(")"); }
  }
}

// ---- temperature sensor ----------------------------------------------------------------------
MeterStat tstat;
void pollTemp() {
  float t = NAN; uint16_t raw[2] = {0, 0};
  if (readValue(TEMP_ADDR, REG_TEMP, t, raw)) {
    tstat.ok++; tstat.streak = 0; tstat.lastOkMs = millis();
    unitTemp = t;
    if (verbose) { Serial.print("[mb] TEMP addr "); Serial.print(TEMP_ADDR); Serial.print("  raw 0x"); Serial.print(raw[0], HEX);
                   if (REG_TEMP.type >= U32) { Serial.print(" 0x"); Serial.print(raw[1], HEX); }
                   Serial.print("  → "); Serial.print(t, 2); Serial.println(" °C"); }
  } else {
    tstat.miss++; tstat.streak++;
    strncpy(tstat.lastErr, ModbusRTUClient.lastError() ? ModbusRTUClient.lastError() : "no reply", sizeof tstat.lastErr - 1);
    if (verbose) { Serial.print("[mb] TEMP addr "); Serial.print(TEMP_ADDR); Serial.print("  MISS ("); Serial.print(tstat.lastErr); Serial.println(")"); }
  }
  if (millis() - tstat.lastOkMs > TEMP_STALE_MS) unitTemp = NAN;    // never show an old temperature as current
}

// ---- scheduler: one bus transaction slot per call, with a gap between transactions ------------
//      Slots 0..N-1 = voltmeter channels, slot N = temperature sensor. Empty slots are skipped.
void pollNext() {
  static int slot = -1;
  static uint32_t lastTx = 0;
  if (millis() - lastTx < BUS_GAP_MS) return;         // the "short delay" between devices
  for (int tries = 0; tries <= N; tries++) {
    slot = (slot + 1) % (N + 1);
    if (slot < N && METER_ADDR[slot]) { pollMeter(slot); break; }
    if (slot < N) { ch[slot] = { NAN, NAN, 0, false }; continue; }   // not fitted → "—"
    if (slot == N && TEMP_ADDR && !FAST_POLL) { pollTemp(); break; }
  }
  lastTx = millis();
}

void measurementSetup() {
  for (int i = 0; i < N; i++) ch[i] = { NAN, NAN, 0, false };
  const float bit_us = 1e6f / MB_BAUD;
  RS485.setDelays(bit_us * 9.6f * 3.5f, bit_us * 9.6f * 3.5f);   // inter-frame gaps per Arduino's Opta Modbus guide
  if (!ModbusRTUClient.begin(MB_BAUD, MB_FRAMING)) {
    Serial.println("[mb] Failed to start Modbus RTU client");
  }
  ModbusRTUClient.setTimeout(MB_TIMEOUT_MS);
  Serial.print("[mb] Modbus RTU master: "); Serial.print(MB_BAUD); Serial.print(" baud, timeout ");
  Serial.print(MB_TIMEOUT_MS); Serial.print(" ms, volts @ reg "); Serial.print(REG_VOLTS.addr);
  Serial.print(REG_VOLTS.table == INPUT_REGISTERS ? " (input, fn 04) " : " (holding, fn 03) ");
  Serial.print(typeName(REG_VOLTS.type)); Serial.print(" x"); Serial.println(REG_VOLTS.scale, 4);
  if (TEMP_ADDR) { Serial.print("[mb] temperature sensor: addr "); Serial.print(TEMP_ADDR); Serial.print(", reg ");
                   Serial.print(REG_TEMP.addr); Serial.print(REG_TEMP.table == INPUT_REGISTERS ? " (input, fn 04) " : " (holding, fn 03) ");
                   Serial.print(typeName(REG_TEMP.type)); Serial.print(" x"); Serial.println(REG_TEMP.scale, 4); }
  for (int i = 0; i < N; i++)
    if (TEMP_ADDR && METER_ADDR[i] == TEMP_ADDR) Serial.println("[mb] WARNING: temperature sensor and a meter share the same address — replies will collide");
  if (QEED_WINDOW_CYCLES) {
    for (int i = 0; i < N; i++) {
      if (!METER_ADDR[i]) continue;
      bool ok = false;
      for (int tries = 0; tries < 3 && !ok; tries++) { ok = ModbusRTUClient.holdingRegisterWrite(METER_ADDR[i], 23, QEED_WINDOW_CYCLES); if (!ok) delay(100); }
      Serial.print("[mb] CH"); Serial.print(i + 1); Serial.print(" measurement window := "); Serial.print(QEED_WINDOW_CYCLES);
      Serial.print(" cycles ("); Serial.print(QEED_WINDOW_CYCLES / 60.0f, 2); Serial.print(" s at 60 Hz)  ");
      Serial.println(ok ? "OK" : "FAILED (meter keeps its own setting)");
    }
  }
  if (FAST_POLL) Serial.println("[test] fast poll: frequency and temperature reads skipped, CH1 read every ~40 ms");
}

void measurementTick() { pollNext(); }

// ---- serial bring-up tools -------------------------------------------------------------------
// Probe one address. Returns 1 = answered with data, 2 = answered with a Modbus exception
// (device is there but doesn't have that register), 0 = no answer.
int probe(int a, int table, int reg, long& raw) {
  if (ModbusRTUClient.requestFrom(a, table, reg, 1) == 1) { raw = ModbusRTUClient.read(); return 1; }
  const char* e = ModbusRTUClient.lastError();
  if (e && (strstr(e, "Illegal") || strstr(e, "illegal") || strstr(e, "exception") || strstr(e, "Slave device"))) return 2;
  return 0;
}

// Scan tries BOTH register types we use: the QEED's voltage register (holding 358) and the
// XY-MD02's temperature register (input 1). Any answer — even an error reply — means a device is there.
void scanBus(int maxAddr) {
  Serial.print("[scan] addresses 1-"); Serial.print(maxAddr); Serial.println(" ...");
  int found = 0;
  for (int a = 1; a <= maxAddr; a++) {
    long raw = 0;
    int r = probe(a, REG_TEMP.table, max((int32_t)0, REG_TEMP.addr), raw);
    const char* what = "answers temperature register";
    if (r != 1) {
      long raw2 = 0;
      int r2 = probe(a, REG_VOLTS.table, max((int32_t)0, REG_VOLTS.addr), raw2);
      if (r2 == 1) { r = 1; raw = raw2; what = "answers voltage register"; }
      else if (r2 == 2 || r == 2) { r = 2; what = "answered (error reply: register not on this device)"; }
    }
    if (r) {
      Serial.print("  FOUND addr "); Serial.print(a); Serial.print("  "); Serial.print(what);
      if (r == 1) { Serial.print("  raw 0x"); Serial.print(raw, HEX); Serial.print(" ("); Serial.print(raw); Serial.print(")"); }
      Serial.println();
      found++;
    }
  }
  if (!found) Serial.println("  nothing answered — swap A/B, check sensor power (V+/V-), check baud 9600 8N1");
  Serial.println("[scan] done");
}

void dumpRegisters(bool tempSensor) {
  int id = 0, start = 0;
  if (tempSensor) { id = TEMP_ADDR; start = max((int32_t)0, REG_TEMP.addr); }
  else { for (int i = 0; i < N; i++) if (METER_ADDR[i]) { id = METER_ADDR[i]; break; } start = max((int32_t)0, REG_VOLTS.addr); }
  if (!id) { Serial.println("[dump] no address configured for that device"); return; }
  const int tables[2] = { HOLDING_REGISTERS, INPUT_REGISTERS };
  for (int t = 0; t < 2; t++) {
    Serial.print("[dump] addr "); Serial.print(id); Serial.print(t ? "  INPUT regs (fn 04) " : "  HOLDING regs (fn 03) ");
    Serial.print(start); Serial.print("…"); Serial.println(start + 15);
    if (ModbusRTUClient.requestFrom(id, tables[t], start, 16) != 16) {
      Serial.print("  no reply ("); Serial.print(ModbusRTUClient.lastError()); Serial.println(")"); continue;
    }
    for (int k = 0; k < 16; k++) {
      long r = ModbusRTUClient.read();
      Serial.print("  "); Serial.print(start + k); Serial.print(": 0x"); Serial.print(r, HEX);
      Serial.print(" ("); Serial.print(r); Serial.println(")");
    }
  }
}

// "w 1 256 2" → write value 2 to holding register 256 on device 1 (hex OK: w 1 0x100 2).
// Used once, to change a device's Modbus address before it shares the bus with another device.
void writeCommand() {
  String line = Serial.readStringUntil('\n'); line.trim();
  long v[3]; int n = 0; int pos = 0;
  while (n < 3 && pos < (int)line.length()) {
    while (pos < (int)line.length() && line[pos] == ' ') pos++;
    int end = line.indexOf(' ', pos); if (end < 0) end = line.length();
    if (end > pos) v[n++] = strtol(line.substring(pos, end).c_str(), nullptr, 0);
    pos = end;
  }
  if (n != 3) { Serial.println("[write] usage: w <device addr> <register> <value>"); return; }
  Serial.print("[write] device "); Serial.print(v[0]); Serial.print("  reg "); Serial.print(v[1]);
  Serial.print(" := "); Serial.print(v[2]);
  if (ModbusRTUClient.holdingRegisterWrite((int)v[0], (int)v[1], (uint16_t)v[2])) Serial.println("  OK");
  else { Serial.print("  FAILED ("); Serial.print(ModbusRTUClient.lastError()); Serial.println(")"); }
}

void printStatus() {
  Serial.print("[status] firmware "); Serial.print(FW_VERSION); Serial.print(", new CH1 readings (seq): "); Serial.println(ch1Seq);
  Serial.print("[status] WebSocket viewers: "); Serial.print(wsCount()); Serial.print("/"); Serial.println(WS_MAX);
  Serial.println("[status] ch  addr   ok    miss  last value        last error");
  for (int i = 0; i < N; i++) {
    if (!METER_ADDR[i]) continue;
    char line[120];
    snprintf(line, sizeof line, "         %-3d %-5u %-5lu %-5lu %-8s %-7s %s", i + 1, METER_ADDR[i],
             (unsigned long)mstat[i].ok, (unsigned long)mstat[i].miss,
             isnan(ch[i].v) ? "—" : String(ch[i].v, 1).c_str(),
             ch[i].f == 3 ? "NO-RESP" : ch[i].f == 2 ? "OVER" : "", mstat[i].lastErr);
    Serial.println(line);
  }
  if (TEMP_ADDR) {
    char line[120];
    snprintf(line, sizeof line, "         T   %-5u %-5lu %-5lu %-8s %-7s %s", TEMP_ADDR,
             (unsigned long)tstat.ok, (unsigned long)tstat.miss,
             isnan(unitTemp) ? "—" : (String(unitTemp, 1) + "C").c_str(), "", tstat.lastErr);
    Serial.println(line);
  }
}
#endif

// ================================================================ JSON
size_t buildMessage(char* buf, size_t cap) {
  char t[12];
  if (isnan(unitTemp)) strcpy(t, "null"); else snprintf(t, sizeof t, "%.1f", unitTemp);
  size_t n = snprintf(buf, cap, "{\"t\":%lu,\"seq\":%lu,\"unit\":{\"batt\":null,\"temp\":%s,\"fw\":\"%s\"},\"ch\":[",
                      (unsigned long)millis(), (unsigned long)ch1Seq, t, FW_VERSION);
  for (int i = 0; i < N; i++) {
    if (i) n += snprintf(buf + n, cap - n, ",");
    if (!ch[i].report) { n += snprintf(buf + n, cap - n, "null"); continue; }
    n += snprintf(buf + n, cap - n, "{\"v\":");
    if (isnan(ch[i].v)) n += snprintf(buf + n, cap - n, "null");
    else                n += snprintf(buf + n, cap - n, "%.1f", ch[i].v);
    if (!isnan(ch[i].hz)) n += snprintf(buf + n, cap - n, ",\"hz\":%.2f", ch[i].hz);
    n += snprintf(buf + n, cap - n, ",\"f\":%u}", ch[i].f);
  }
  n += snprintf(buf + n, cap - n, "]}");
  return n;
}

// ================================================================ WEBSOCKETS (RFC 6455, server side)
// Small self-contained implementation: text frames out (unit → page), small masked text/close/ping
// frames in (page → unit). No library needed. Up to WS_MAX viewers; each push is one JSON message.

// ---- SHA-1 (only used for the 20-byte handshake hash) ----
static uint32_t rol(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
static void sha1(const uint8_t* msg, size_t len, uint8_t out[20]) {
  uint32_t h0 = 0x67452301, h1 = 0xEFCDAB89, h2 = 0x98BADCFE, h3 = 0x10325476, h4 = 0xC3D2E1F0;
  size_t total = ((len + 8) / 64 + 1) * 64;
  uint8_t blk[64];
  for (size_t off = 0; off < total; off += 64) {
    for (int i = 0; i < 64; i++) {
      size_t k = off + i;
      if (k < len) blk[i] = msg[k];
      else if (k == len) blk[i] = 0x80;
      else if (k >= total - 8) blk[i] = (uint8_t)(((uint64_t)len * 8) >> (8 * (total - 1 - k)));
      else blk[i] = 0;
    }
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)blk[4*i] << 24 | (uint32_t)blk[4*i+1] << 16 | (uint32_t)blk[4*i+2] << 8 | blk[4*i+3];
    for (int i = 16; i < 80; i++) w[i] = rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
    for (int i = 0; i < 80; i++) {
      uint32_t f, k;
      if (i < 20)      { f = (b & c) | (~b & d);          k = 0x5A827999; }
      else if (i < 40) { f = b ^ c ^ d;                   k = 0x6ED9EBA1; }
      else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
      else             { f = b ^ c ^ d;                   k = 0xCA62C1D6; }
      uint32_t t = rol(a, 5) + f + e + k + w[i];
      e = d; d = c; c = rol(b, 30); b = a; a = t;
    }
    h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
  }
  uint32_t h[5] = {h0, h1, h2, h3, h4};
  for (int i = 0; i < 5; i++) { out[4*i] = h[i] >> 24; out[4*i+1] = h[i] >> 16; out[4*i+2] = h[i] >> 8; out[4*i+3] = h[i]; }
}

static String base64(const uint8_t* d, size_t n) {
  static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  String o;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? (uint32_t)d[i+1] << 8 : 0) | (i + 2 < n ? d[i+2] : 0);
    o += T[(v >> 18) & 63]; o += T[(v >> 12) & 63];
    o += (i + 1 < n) ? T[(v >> 6) & 63] : '=';
    o += (i + 2 < n) ? T[v & 63] : '=';
  }
  return o;
}

int wsCount() { int n = 0; for (int i = 0; i < WS_MAX; i++) if (ws[i].used) n++; return n; }

void wsDrop(int i, const char* why) {
  if (!ws[i].used) return;
  ws[i].c.stop(); ws[i].used = false; ws[i].rxn = 0;
  Serial.print("[ws] viewer "); Serial.print(i + 1); Serial.print(" dropped ("); Serial.print(why);
  Serial.print("), "); Serial.print(wsCount()); Serial.print("/"); Serial.print(WS_MAX); Serial.println(" connected");
}

// Send one frame (opcode 0x1 text, 0x8 close, 0xA pong). Unmasked, as servers must.
bool wsSendFrame(int i, uint8_t opcode, const uint8_t* data, size_t len) {
  static uint8_t buf[1024];
  size_t h = 0;
  buf[h++] = 0x80 | opcode;
  if (len < 126) buf[h++] = (uint8_t)len;
  else { buf[h++] = 126; buf[h++] = (uint8_t)(len >> 8); buf[h++] = (uint8_t)len; }
  if (h + len > sizeof buf) return false;
  memcpy(buf + h, data, len);
  return ws[i].c.write(buf, h + len) == h + len;
}

void buildAndSend(int only = -1);

void wsAccept(WiFiClient& c, const String& key) {
  int slot = -1;
  for (int i = 0; i < WS_MAX; i++) if (!ws[i].used) { slot = i; break; }
  if (slot < 0) {                                     // full: refuse politely, the page falls back / retries
    c.println("HTTP/1.1 503 Service Unavailable"); c.println("Connection: close"); c.println(); c.stop();
    Serial.println("[ws] viewer refused: already 5 connected");
    return;
  }
  String acceptSrc = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
  uint8_t digest[20]; sha1((const uint8_t*)acceptSrc.c_str(), acceptSrc.length(), digest);
  c.print("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ");
  c.print(base64(digest, 20)); c.print("\r\n\r\n");
  c.setSocketTimeout(WS_WRITE_TIMEOUT_MS);
  ws[slot].c = c; ws[slot].used = true; ws[slot].rxn = 0;
  Serial.print("[ws] viewer "); Serial.print(slot + 1); Serial.print(" connected, ");
  Serial.print(wsCount()); Serial.print("/"); Serial.print(WS_MAX); Serial.println(" connected");
  buildAndSend(slot);                                 // first reading immediately, no 200 ms wait
}

// Read and handle anything the page sent: commands (text), close, ping.
void wsReceive(int i) {
  WsConn& w = ws[i];
  while (w.c.available() && w.rxn < sizeof w.rx) w.rx[w.rxn++] = (uint8_t)w.c.read();
  while (w.rxn >= 2) {
    uint8_t op = w.rx[0] & 0x0F; bool masked = w.rx[1] & 0x80; size_t len = w.rx[1] & 0x7F; size_t h = 2;
    if (len == 126) { if (w.rxn < 4) return; len = (size_t)w.rx[2] << 8 | w.rx[3]; h = 4; }
    else if (len == 127) { wsDrop(i, "frame too large"); return; }
    if (masked) h += 4;
    if (h + len > sizeof w.rx) { wsDrop(i, "frame too large"); return; }
    if (w.rxn < h + len) return;                      // wait for the rest
    uint8_t* pl = w.rx + h;
    if (masked) { const uint8_t* m = w.rx + h - 4; for (size_t k = 0; k < len; k++) pl[k] ^= m[k & 3]; }
    if (op == 0x1) { Serial.print("[ws] cmd from viewer "); Serial.print(i + 1); Serial.print(": "); Serial.write(pl, len); Serial.println(); }
    else if (op == 0x8) { wsSendFrame(i, 0x8, pl, len < 2 ? len : 2); wsDrop(i, "closed by page"); return; }
    else if (op == 0x9) { wsSendFrame(i, 0xA, pl, len); }
    memmove(w.rx, w.rx + h + len, w.rxn - (h + len)); w.rxn -= (h + len);
  }
}

void buildAndSend(int only) {
  static char msg[768];
  size_t n = buildMessage(msg, sizeof msg);
  for (int i = 0; i < WS_MAX; i++) {
    if (!ws[i].used || (only >= 0 && i != only)) continue;
    if (!wsSendFrame(i, 0x1, (const uint8_t*)msg, n)) wsDrop(i, "send failed / viewer gone");
  }
}

void wsService() {
  static uint32_t lastPush = 0;
  for (int i = 0; i < WS_MAX; i++) {
    if (!ws[i].used) continue;
    if (!ws[i].c.connected()) { wsDrop(i, "disconnected"); continue; }
    wsReceive(i);
  }
  uint32_t since = millis() - lastPush;
  if ((wsPushNow && since >= WS_MIN_GAP_MS) || since >= WS_PUSH_MS) {   // new reading → now; otherwise heartbeat
    lastPush = millis(); wsPushNow = false;
    if (wsCount()) buildAndSend(-1);
  }
}

// ================================================================ HTTP
void sendHeaders(WiFiClient& c, int code, const char* type, size_t len, bool gzip) {
  c.print("HTTP/1.1 "); c.print(code); c.println(code == 200 ? " OK" : (code == 204 ? " No Content" : " Not Found"));
  c.print("Content-Type: "); c.println(type);
  c.print("Content-Length: "); c.println((unsigned long)len);
  if (gzip) c.println("Content-Encoding: gzip");
  c.println("Cache-Control: no-store");
  c.println("Access-Control-Allow-Origin: *");
  c.println("Connection: close");
  c.println();
}

void handleClient(WiFiClient& c) {
  String line, method, path, wsKey; int contentLength = 0; bool first = true, upgrade = false;
  uint32_t start = millis();
  while (c.connected() && millis() - start < 1000) {
    if (!c.available()) { delay(1); continue; }
    char k = c.read();
    if (k == '\r') continue;
    if (k != '\n') { if (line.length() < 200) line += k; continue; }
    if (first) {
      int s1 = line.indexOf(' '), s2 = line.indexOf(' ', s1 + 1);
      method = line.substring(0, s1); path = line.substring(s1 + 1, s2);
      first = false;
    } else if (line.length() == 0) {
      break;                                          // end of headers
    } else {
      String lower = line; lower.toLowerCase();
      if (lower.startsWith("content-length:"))         contentLength = line.substring(15).toInt();
      else if (lower.startsWith("sec-websocket-key:")) { wsKey = line.substring(18); wsKey.trim(); }
      else if (lower.startsWith("upgrade:") && lower.indexOf("websocket") >= 0) upgrade = true;
    }
    line = "";
  }
  int q = path.indexOf('?'); if (q >= 0) path = path.substring(0, q);

  if (method == "GET" && path == "/ws" && upgrade && wsKey.length()) {
    wsAccept(c, wsKey);                               // keeps the connection open — do NOT stop it
    return;
  } else if (method == "GET" && path == "/data") {
    static char buf[768];
    size_t n = buildMessage(buf, sizeof buf);
    sendHeaders(c, 200, "application/json", n, false);
    c.write((const uint8_t*)buf, n);
  } else if (method == "GET" && (path == "/simple" || path == "/simple.html")) {
    sendHeaders(c, 200, "text/html", SIMPLE_HTML_GZ_LEN, true);
    for (size_t i = 0; i < SIMPLE_HTML_GZ_LEN; i += 1024) {
      size_t len = min((size_t)1024, SIMPLE_HTML_GZ_LEN - i);
      c.write(SIMPLE_HTML_GZ + i, len);
    }
  } else if (method == "GET" && (path == "/" || path == "/index.html")) {
    sendHeaders(c, 200, "text/html", INDEX_HTML_GZ_LEN, true);
    for (size_t i = 0; i < INDEX_HTML_GZ_LEN; i += 1024) {
      size_t len = min((size_t)1024, INDEX_HTML_GZ_LEN - i);
      c.write(INDEX_HTML_GZ + i, len);
    }
  } else if (method == "POST" && path == "/cmd") {
    String body;
    while (contentLength-- > 0 && c.connected() && millis() - start < 1500) {
      if (c.available()) body += (char)c.read(); else { delay(1); contentLength++; }
    }
    Serial.print("[cmd] "); Serial.println(body);
    sendHeaders(c, 204, "text/plain", 0, false);
  } else if (method == "OPTIONS") {
    sendHeaders(c, 204, "text/plain", 0, false);
  } else {
    const char* msg = "not found";
    sendHeaders(c, 404, "text/plain", strlen(msg), false);
    c.print(msg);
  }
  c.flush();
  delay(1);
  c.stop();
}


// ================================================================ SERIAL COMMANDS
void handleSerial() {
  if (!Serial.available()) return;
  char c = Serial.read();
  switch (c) {
    case 'd': verbose = !verbose; Serial.println(verbose ? "[dbg] verbose ON" : "[dbg] verbose OFF"); break;
    case 'g': plotMode = (plotMode == 1) ? 0 : 1; verbose = false; timingMode = false; Serial.println(plotMode ? "[plot] temperature ON (open Tools > Serial Plotter)" : "[plot] OFF"); break;
    case 'G': plotMode = (plotMode == 2) ? 0 : 2; verbose = false; timingMode = false; Serial.println(plotMode ? "[plot] CH1 volts ON (open Tools > Serial Plotter)" : "[plot] OFF"); break;
    case 'B': stabCommand(); break;
    case 'T': timingMode = !timingMode; timingStart = true; timingT0 = millis(); verbose = false; plotMode = 0;
              Serial.println(timingMode ? "[time] ON: printing every CH1 poll with the time since T was typed" : "[time] OFF"); break;
#if SOURCE == SOURCE_MODBUS
    case 's': scanBus(32);  break;
    case 'S': scanBus(247); break;
    case 'r': dumpRegisters(false); break;
    case 'R': dumpRegisters(true);  break;
    case 'w': writeCommand(); break;
    case 'p': printStatus(); break;
#endif
#if LATENCY_TEST
    case 'c': testPulseC(); break;
#endif
    case 'h': case '?':
      Serial.println("commands: d = verbose on/off, g = plot temperature, G = plot CH1 volts,"
                     " B = plot CH1 stabilisation (settled value = current reading; B 120.3 sets it; B again = off),"
                     " T = print every CH1 poll with the time since T was typed"
#if SOURCE == SOURCE_MODBUS
                     ", s = scan addr 1-32, S = scan 1-247, r = dump meter registers, R = dump temp-sensor registers, p = status,"
                     " w <addr> <register> <value> = write one holding register (fn 06), e.g. w 1 256 2"
#endif
#if LATENCY_TEST
                     ", c = close the wire-c output for 1 s (wiring check)"
#endif
      );
      break;
    default: break;                                   // ignore newlines etc.
  }
}

// ================================================================ LATENCY TEST ('wire c')
#if LATENCY_TEST
// Runs on every CH1 poll. Closes the wire-c relay the first time the stable rule is met after a
// switch-on, and opens it when CH1 drops below OFF_V (ready for the next trial). A missed poll
// resets the run of readings but never changes the output.
static float    tHist[3];
static uint8_t  tCount = 0;
static bool     tLatched = false;
static uint32_t tPulseUntil = 0;

void testSetC(bool on) { digitalWrite(TEST_C_PIN, on ? HIGH : LOW); digitalWrite(TEST_C_LED, on ? HIGH : LOW); }

void testOnCh1(float v, bool newReading, uint32_t now) {
  if (isnan(v)) { tCount = 0; return; }                         // miss: start the run over
  if (v < OFF_V) {                                              // voltage off: open c, re-arm
    if (tLatched) { testSetC(false); Serial.print("[test] off   t="); Serial.print(now); Serial.println(" ms  wire c OPEN"); }
    tLatched = false; tCount = 0; return;
  }
  if (!newReading) return;                                      // same meter sample polled again
  if (v < STABLE_MIN_V) { tCount = 0; return; }                 // still rising
  tHist[0] = tHist[1]; tHist[1] = tHist[2]; tHist[2] = v;
  if (tCount < 3) tCount++;
  if (tCount < 3 || tLatched) return;
  float m = (tHist[0] + tHist[1] + tHist[2]) / 3.0f, b = m * STABLE_BAND_PCT / 100.0f;
  for (int k = 0; k < 3; k++) if (fabsf(tHist[k] - m) > b) return;
  tLatched = true; testSetC(true);
  Serial.print("[test] stable t="); Serial.print(now); Serial.print(" ms  V="); Serial.print(m, 2);
  Serial.print("  seq="); Serial.print(ch1Seq); Serial.println("  wire c CLOSED");
}

void testPulseC() {                                             // 'c': wiring check, closes c for 1 s
  testSetC(true); tPulseUntil = millis() + 1000;
  Serial.println("[test] wire c CLOSED for 1 s (wiring check)");
}

void testTick() {
  if (tPulseUntil && (int32_t)(millis() - tPulseUntil) >= 0) { tPulseUntil = 0; if (!tLatched) testSetC(false); Serial.println("[test] wire c OPEN"); }
}

void testSetup() {
  pinMode(TEST_C_PIN, OUTPUT); pinMode(TEST_C_LED, OUTPUT); testSetC(false);
  Serial.print("[test] LATENCY TEST BUILD: wire c on relay output D"); Serial.print(TEST_C_PIN == D0 ? 0 : TEST_C_PIN == D1 ? 1 : TEST_C_PIN == D2 ? 2 : 3);
  Serial.print(", stable = 3 new readings > "); Serial.print(STABLE_MIN_V, 0); Serial.print(" V within ±");
  Serial.print(STABLE_BAND_PCT, 1); Serial.println("% of their average");
}
#endif

// ================================================================ TIMING PRINTOUT ('T')
// Like 'd', but only CH1 and with a timestamp: one line for EVERY poll of the meter (repeats included),
// with the time since 'T' was typed. A poll with no reply prints MISS.
//      time        CH1
//      0.000 s   118.37 V
//      0.102 s   118.37 V
//      0.205 s      MISS
void timingReport(float v, uint32_t now) {
  if (timingStart) { Serial.println("    time        CH1"); timingStart = false; }
  char line[40];
  if (isnan(v)) snprintf(line, sizeof line, "%8.3f s      MISS", (int32_t)(now - timingT0) / 1000.0f);
  else          snprintf(line, sizeof line, "%8.3f s  %8.2f V", (int32_t)(now - timingT0) / 1000.0f, v);
  Serial.println(line);
}

// ================================================================ PLOTTER OUTPUT
// "B"          → stabilisation plot ON, settled value = the current CH1 reading (apply the voltage, let it settle, then type B)
// "B 120.35"   → stabilisation plot ON with that settled value
// "B" while ON → OFF
void stabCommand() {
  String line = Serial.readStringUntil('\n'); line.trim();
  if (line.length() == 0 && plotMode == 3) { plotMode = 0; Serial.println("[plot] OFF"); return; }
  if (line.length() > 0) {
    float t = line.toFloat();
    if (t <= 0) { Serial.println("[plot] usage: B  or  B <settled volts>, e.g. B 120.3"); return; }
    stabTarget = t;
  } else if (ch[0].report && !isnan(ch[0].v) && ch[0].v > 5.0f) {
    stabTarget = ch[0].v;
  } else {
    Serial.print("[plot] no live CH1 reading above 5 V, using the last settled value ");
    Serial.print(stabTarget, 2); Serial.println(" V");
  }
  plotMode = 3; verbose = false; timingMode = false;
  Serial.print("[plot] CH1 stabilisation ON: settled value "); Serial.print(stabTarget, 2);
  Serial.print(" V, band ±"); Serial.print(stabTarget * STAB_BAND_PCT / 100.0f, 2);
  Serial.println(" V (open Tools > Serial Plotter)");
}

// Serial Plotter format: "Label:value" pairs on one line. Plots the latest reading every 0.5 s;
// if the device stops answering (temp stale > 5 s, or CH1 missing), the line stops instead of flat-lining.
void plotTick() {
  static uint32_t last = 0;
  if (!plotMode || millis() - last < (plotMode == 3 ? STAB_PLOT_MS : PLOT_INTERVAL_MS)) return;
  last = millis();
  if (plotMode == 3) {
    // CH1_V = the CH1 voltage. Between the Upper/Lower lines = inside the band.
    // The plot is zoomed to settled ± 5 × band: while the voltage is off or still rising, the trace sits
    // pinned at the bottom edge, then climbs into the band.
    if (!ch[0].report || isnan(ch[0].v)) return;
    const float band = stabTarget * STAB_BAND_PCT / 100.0f;
    const float lo = stabTarget - band * STAB_CLAMP_X, hi = stabTarget + band * STAB_CLAMP_X;
    float v = ch[0].v;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    Serial.print("CH1_V:"); Serial.print(v, 2);
    Serial.print(",Upper_band:"); Serial.print(stabTarget + band, 2);
    Serial.print(",Lower_band:"); Serial.println(stabTarget - band, 2);
    return;
  }
  if (plotMode == 1) {
    if (isnan(unitTemp)) return;
    Serial.print("TempC:"); Serial.println(unitTemp, 1);
  } else {
    if (!ch[0].report || isnan(ch[0].v)) return;
    Serial.print("CH1_V:"); Serial.println(ch[0].v, 1);
  }
}

// ================================================================ SETUP / LOOP
void setup() {
  Serial.begin(115200);
  uint32_t t0 = millis(); while (!Serial && millis() - t0 < 3000) {}   // don't hang without USB
  Serial.println("\nEVR Remote Voltmeter — Opta firmware " + String(FW_VERSION));
  pinMode(LED_D0, OUTPUT);

  measurementSetup();
#if LATENCY_TEST
  testSetup();
#endif

  if (WiFi.status() == WL_NO_MODULE) {
    Serial.println("[wifi] Wi-Fi module not responding. Run the WiFiFirmwareUpdater example once (see README).");
    while (true) { digitalWrite(LED_D0, !digitalRead(LED_D0)); delay(200); }
  }
  WiFi.config(IPAddress(192, 168, 4, 1));
  wifiStatus = WiFi.beginAP(AP_SSID, AP_PASS);
  if (wifiStatus != WL_AP_LISTENING) {
    Serial.println("[wifi] Creating access point failed.");
    while (true) { digitalWrite(LED_D0, !digitalRead(LED_D0)); delay(200); }
  }
  delay(1000);
  server.begin();
  Serial.print("[wifi] AP \""); Serial.print(AP_SSID); Serial.print("\" up at http://"); Serial.println(WiFi.localIP());
  digitalWrite(LED_D0, HIGH);                                            // LED 1 on = AP running
  randomSeed(analogRead(A7));
  Serial.println("type h + Enter for serial commands");
}

void loop() {
  measurementTick();                                  // Modbus: one meter per pass

  int s = WiFi.status();
  if (s != wifiStatus) {
    wifiStatus = s;
    Serial.println(s == WL_AP_CONNECTED ? "[wifi] device joined" : "[wifi] no devices connected");
  }

  WiFiClient client = server.accept();
  if (client) handleClient(client);

  wsService();                                        // push readings to every WebSocket viewer

  handleSerial();
  plotTick();
#if LATENCY_TEST
  testTick();
#endif
}

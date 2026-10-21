/*
  ARCHIVED — ESP32 proof-of-concept (Sept 2026). Current firmware: Opta_Voltmeter/
  EVR Remote Voltmeter — ESP32 prototype firmware, rev 0.1 ("Step 2: real radio, fake numbers")
  ELEC 491 · Group 208 · Bruno — Communication & HMI

  What this does
    1. Starts a Wi-Fi access point:  SSID "EVR-Voltmeter", password "voltmeter1", IP 192.168.4.1
    2. Runs a DNS catch-all so any address the phone tries lands on our page (captive portal)
    3. Serves the HMI (gzipped, from index_html.h) at  http://192.168.4.1/  and  http://voltmeter.local/
    4. Pushes the JSON channel message over a WebSocket at /ws, 5 times a second
    5. Generates SIMULATED channel data (same behaviour as the browser simulator).
       The one function to replace when the ADC exists is  readChannels().

  Boards: any ESP32 with Wi-Fi (classic ESP32-WROOM DevKit, ESP32-S3 DevKitC, etc.)
  Libraries (Arduino IDE → Library Manager):
    - "ESP Async WebServer"  by ESP32Async
    - "Async TCP"            by ESP32Async
  See README.md for board setup and the acceptance test.

  Message contract (must match the comment block at the top of the HMI file):
    { "t": <uptime ms>, "unit": {"batt":87,"temp":31.5,"fw":"0.1.0"},
      "ch": [ {"v":239.6,"hz":60.0,"f":0}, ... 8 entries ... ] }
    f: 0 ok, 1 fuse open, 2 over-range, 3 adc fault.  v may be null.
    A channel entry may be omitted (null) to simulate "not reporting" → page marks it STALE.
*/

#include <WiFi.h>
#include <DNSServer.h>
#include <ESPmDNS.h>
#include <AsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include "index_html.h"

// ---------------------------------------------------------------- config
static const char* AP_SSID     = "EVR-Voltmeter";
static const char* AP_PASS     = "voltmeter1";      // >= 8 chars, or set to nullptr for an open network
static const char* MDNS_NAME   = "voltmeter";       // → http://voltmeter.local
static const char* FW_VERSION  = "0.1.0-sim";
static const uint32_t PUSH_INTERVAL_MS = 200;       // 5 Hz
static const int N = 8;

// ---------------------------------------------------------------- state
struct Channel {
  float v;        // volts RMS; NAN = not measurable
  float hz;       // NAN = unknown
  uint8_t f;      // fault code
  bool report;    // false → omit from message (simulates a channel not reporting)
};
Channel ch[N];
float unitBatt = 86.0f;
float unitTemp = 31.4f;

DNSServer dns;
AsyncWebServer server(80);
AsyncWebSocket ws("/ws");
const IPAddress apIP(192, 168, 4, 1);
const IPAddress apMask(255, 255, 255, 0);

// ---------------------------------------------------------------- simulator
// Mirrors the browser simulator: CH1-4 & CH7 ≈ 120 V, CH5-6 ≈ 240 V, CH8 open.
// Random transient events: fuse open, dropout, over-range, not-reporting.
struct SimEvent { int ch; uint8_t kind; uint32_t until; };
SimEvent simEvents[6];
int simEventCount = 0;

float nominalFor(int i) {
  static const float nom[N] = {120, 120, 120, 120, 240, 240, 120, 0};   // CH8 unconnected
  return nom[i];
}

void simInject(uint8_t kind) {
  if (simEventCount >= 6) return;
  simEvents[simEventCount++] = { (int)random(0, 7), kind, millis() + 4000 + (uint32_t)random(0, 4000) };
}

void simTick() {
  uint32_t now = millis();
  // expire old events
  int k = 0;
  for (int i = 0; i < simEventCount; i++) if (simEvents[i].until > now) simEvents[k++] = simEvents[i];
  simEventCount = k;
  if (random(0, 100) < 1) simInject(random(0, 4));   // ~1 % chance per tick → an event every ~20 s

  float t = now / 1000.0f;
  for (int i = 0; i < N; i++) {
    float nom = nominalFor(i);
    float v = nom > 0 ? nom * (1.0f + (random(-600, 600) / 100000.0f)) + 0.8f * sinf(t / 3.0f + i)
                      : 0.3f * random(0, 100) / 100.0f;
    ch[i] = { v, nom > 0 ? 60.0f + random(-2, 2) / 100.0f : NAN, 0, true };
    for (int e = 0; e < simEventCount; e++) {
      if (simEvents[e].ch != i) continue;
      switch (simEvents[e].kind) {
        case 0: ch[i].f = 1; ch[i].v = NAN; break;                    // fuse open
        case 1: ch[i].v = 0.2f * random(0, 100) / 100.0f; break;      // dropout
        case 2: ch[i].f = 2; ch[i].v = NAN; break;                    // over-range
        case 3: ch[i].report = false; break;                          // not reporting → STALE on page
      }
    }
  }
  unitBatt = 86.0f - (now / 90000.0f);
  unitTemp = 31.4f + 1.5f * sinf(t / 20.0f);
}

// ---------------------------------------------------------------- measurement hook
// Step 3 replaces this with real ADC reads (ADS1115 / ADS8688). Keep the same output shape.
void readChannels() {
  simTick();
}

// ---------------------------------------------------------------- JSON
// Hand-built to avoid a dependency; ~700 bytes max.
size_t buildMessage(char* buf, size_t cap) {
  size_t n = 0;
  n += snprintf(buf + n, cap - n, "{\"t\":%lu,\"unit\":{\"batt\":%d,\"temp\":%.1f,\"fw\":\"%s\"},\"ch\":[",
                (unsigned long)millis(), (int)unitBatt, unitTemp, FW_VERSION);
  for (int i = 0; i < N; i++) {
    if (i) n += snprintf(buf + n, cap - n, ",");
    if (!ch[i].report) { n += snprintf(buf + n, cap - n, "null"); continue; }
    n += snprintf(buf + n, cap - n, "{\"v\":");
    if (isnan(ch[i].v)) n += snprintf(buf + n, cap - n, "null"); else n += snprintf(buf + n, cap - n, "%.1f", ch[i].v);
    if (!isnan(ch[i].hz)) n += snprintf(buf + n, cap - n, ",\"hz\":%.2f", ch[i].hz);
    n += snprintf(buf + n, cap - n, ",\"f\":%u}", ch[i].f);
  }
  n += snprintf(buf + n, cap - n, "]}");
  return n;
}

// ---------------------------------------------------------------- websocket
void onWsEvent(AsyncWebSocket* srv, AsyncWebSocketClient* client, AwsEventType type, void* arg, uint8_t* data, size_t len) {
  switch (type) {
    case WS_EVT_CONNECT:
      Serial.printf("[ws] client #%u connected from %s\n", client->id(), client->remoteIP().toString().c_str());
      break;
    case WS_EVT_DISCONNECT:
      Serial.printf("[ws] client #%u disconnected\n", client->id());
      break;
    case WS_EVT_DATA: {
      // Commands from the page, e.g. {"cmd":"reset_minmax"}. Nothing to do on the unit yet; just log.
      AwsFrameInfo* info = (AwsFrameInfo*)arg;
      if (info->final && info->index == 0 && info->len == len && info->opcode == WS_TEXT) {
        Serial.printf("[ws] cmd from #%u: %.*s\n", client->id(), (int)len, (const char*)data);
      }
      break;
    }
    default: break;
  }
}

// ---------------------------------------------------------------- captive portal helpers
bool isOurHost(AsyncWebServerRequest* r) {
  String h = r->host();
  return h == apIP.toString() || h == String(MDNS_NAME) + ".local";
}
void redirectHome(AsyncWebServerRequest* r) {
  r->redirect("http://" + apIP.toString() + "/");
}

// ---------------------------------------------------------------- setup
void setup() {
  Serial.begin(115200);
  delay(200);
  Serial.println("\nEVR Remote Voltmeter — firmware " + String(FW_VERSION));

  // Access point
  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(apIP, apIP, apMask);
  WiFi.softAP(AP_SSID, AP_PASS, 6 /*channel*/, false /*hidden*/, 4 /*max clients*/);
  Serial.printf("[wifi] AP \"%s\" up at %s\n", AP_SSID, WiFi.softAPIP().toString().c_str());

  // DNS catch-all → captive portal
  dns.setErrorReplyCode(DNSReplyCode::NoError);
  dns.start(53, "*", apIP);

  // mDNS → voltmeter.local
  if (MDNS.begin(MDNS_NAME)) { MDNS.addService("http", "tcp", 80); Serial.printf("[mdns] http://%s.local\n", MDNS_NAME); }

  // HMI page (gzipped from flash)
  server.on("/", HTTP_GET, [](AsyncWebServerRequest* r) {
    AsyncWebServerResponse* res = r->beginResponse(200, "text/html", INDEX_HTML_GZ, INDEX_HTML_GZ_LEN);
    res->addHeader("Content-Encoding", "gzip");
    res->addHeader("Cache-Control", "no-cache");
    r->send(res);
  });

  // OS connectivity probes → answer so the phone pops the portal, then lands on "/"
  server.on("/generate_204",        HTTP_GET, redirectHome);   // Android
  server.on("/gen_204",             HTTP_GET, redirectHome);   // Android
  server.on("/hotspot-detect.html", HTTP_GET, redirectHome);   // iOS / macOS
  server.on("/library/test/success.html", HTTP_GET, redirectHome);
  server.on("/connecttest.txt",     HTTP_GET, redirectHome);   // Windows
  server.on("/ncsi.txt",            HTTP_GET, redirectHome);   // Windows
  server.on("/canonical.html",      HTTP_GET, redirectHome);   // Firefox
  server.on("/success.txt",         HTTP_GET, redirectHome);   // Firefox
  server.onNotFound([](AsyncWebServerRequest* r) {
    if (isOurHost(r)) r->send(404, "text/plain", "not found"); else redirectHome(r);
  });

  // WebSocket
  ws.onEvent(onWsEvent);
  server.addHandler(&ws);

  server.begin();
  Serial.println("[http] server started");
  randomSeed(esp_random());
}

// ---------------------------------------------------------------- loop
void loop() {
  static uint32_t lastPush = 0;
  static char buf[1024];

  dns.processNextRequest();
  ws.cleanupClients();

  uint32_t now = millis();
  if (now - lastPush >= PUSH_INTERVAL_MS) {
    lastPush = now;
    readChannels();
    if (ws.count() > 0) {
      size_t n = buildMessage(buf, sizeof buf);
      ws.textAll(buf, n);
    }
  }

  // Serial commands for bench testing:  f = inject fault,  s = stop pushing for 3 s (link-lost test)
  if (Serial.available()) {
    char c = Serial.read();
    if (c == 'f') { simInject(random(0, 3)); Serial.println("[sim] fault injected"); }
    if (c == 's') { Serial.println("[sim] pausing 3 s"); delay(3000); }
  }
}

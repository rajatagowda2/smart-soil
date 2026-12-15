/*
  Smart Soil Monitoring - ESP32 firmware
  ======================================
  Board   : ESP32 Dev Module (ESP32 DevKit V1, 30-pin) on the ESP32S 30P expansion board
  Core    : esp32 by Espressif Systems 3.3.x
  Libraries (Library Manager):
    - DHT sensor library (Adafruit) + Adafruit Unified Sensor   (DHT22 sensor)
    - Adafruit SSD1306 + Adafruit GFX
  Built in: WiFi, WebServer, HTTPClient, WiFiClientSecure, Preferences, Wire

  Wiring (expansion board rows, S = signal, V = 3.3V, G = GND)
    DHT22 (air temp/humidity) : D13 row   (D->S, V->V, G->G)
    Test button               : onboard BOOT button (GPIO0) - no wiring
    Moisture module (HW-103)  : D34 row   (AO->S, VCC->V, GND->G, DO unused)
    OLED (optional)           : SDA->D21, SCK->D22

  How data flows
    1. ESP32 joins your phone hotspot (WIFI_SSID in config.h).
    2. A test runs when the button is pressed OR the website writes /soil/command.
    3. Results go to Firebase: /soil/latest (newest) and /soil/history (all tests).
    4. The website (GitHub Pages) shows them live.
    Backup: ESP32 also makes its own hotspot "SoilTester" with a local page at http://192.168.4.1
*/

#include <WiFi.h>
#include <WebServer.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <Preferences.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <DHT.h>
#include "config.h"

// ---------------- Pins ----------------
const int PIN_DHT     = 13;
const int PIN_BUTTON  = 0;    // onboard BOOT button
const int PIN_MOIST   = 34;
const int PIN_SDA     = 21;
const int PIN_SCL     = 22;

// ---------------- Objects ----------------
DHT dht(PIN_DHT, DHT22);
Adafruit_SSD1306 display(128, 64, &Wire, -1);
WebServer server(80);
Preferences prefs;

// ---------------- Calibration (saved in flash) ----------------
struct Calibration {
  float moistDryV;   // moisture module output with fork in dry air
  float moistWetV;   // moisture module output with fork in water
} cal;
const Calibration CAL_DEFAULTS = {3.10f, 1.20f};

// ---------------- Last test ----------------
struct Reading {
  bool      valid;
  long long testId;     // website command id, or 0 for button tests
  String    source;     // "button" or "web"
  float moistV, moistPct;
  float airTemp, airHum; bool airOk;
};
Reading last;

// ---------------- State ----------------
bool      cloudReady = false;      // WiFi with internet connected
long long lastCmdId = 0;
bool      cmdInitialised = false;
unsigned long lastPoll = 0, lastBeat = 0;

// Function declarations
void showLines(const String &l1, const String &l2 = "", const String &l3 = "", const String &l4 = "");

// =====================================================================
//                              Sensors
// =====================================================================

// Average of many readings with the highest and lowest quarter thrown away
float readVolts(int pin, int samples = 32) {
  int v[64];
  if (samples > 64) samples = 64;
  for (int i = 0; i < samples; i++) { v[i] = analogReadMilliVolts(pin); delay(3); }
  for (int i = 1; i < samples; i++) {                 // insertion sort
    int key = v[i], j = i - 1;
    while (j >= 0 && v[j] > key) { v[j + 1] = v[j]; j--; }
    v[j + 1] = key;
  }
  int from = samples / 4, to = samples - samples / 4;
  long sum = 0;
  for (int i = from; i < to; i++) sum += v[i];
  return sum / (float)(to - from) / 1000.0f;
}

float moisturePercent(float v) {
  float span = cal.moistDryV - cal.moistWetV;
  if (fabs(span) < 0.05f) return NAN;
  return constrain((cal.moistDryV - v) / span * 100.0f, 0.0f, 100.0f);
}

bool readAir(float &t, float &h) {
  for (int i = 0; i < 2; i++) {
    t = dht.readTemperature();
    h = dht.readHumidity();
    if (!isnan(t) && !isnan(h)) return true;
    delay(2100);                             // DHT22 needs 2 s between reads
  }
  return false;
}

// =====================================================================
//                              Firebase (REST)
// =====================================================================

bool fbRequest(const char *method, const String &path, const String &body, String *resp = nullptr) {
  if (WiFi.status() != WL_CONNECTED) return false;
  WiFiClientSecure client;
  client.setInsecure();                    // skip certificate check (fine for a student project)
  HTTPClient http;
  String url = String(FIREBASE_URL) + path + ".json";
  if (!http.begin(client, url)) return false;
  http.setTimeout(8000);
  int code;
  if (strcmp(method, "GET") == 0) {
    code = http.GET();
  } else {
    http.addHeader("Content-Type", "application/json");
    code = http.sendRequest(method, body);
  }
  if (resp && code > 0) *resp = http.getString();
  http.end();
  if (code < 200 || code >= 300) {
    Serial.printf("Firebase %s %s failed: %d\n", method, path.c_str(), code);
    return false;
  }
  return true;
}

String num(float v, int decimals, bool ok = true) {
  if (!ok || isnan(v) || isinf(v)) return "null";
  return String(v, decimals);
}

String llToString(long long v) {
  char buf[24];
  snprintf(buf, sizeof(buf), "%lld", v);
  return String(buf);
}

String readingJson(bool forCloud) {
  const Reading &r = last;
  String j = "{";
  j += "\"valid\":" + String(r.valid ? "true" : "false");
  j += ",\"testId\":" + llToString(r.testId);
  j += ",\"source\":\"" + r.source + "\"";
  j += ",\"moistureV\":"   + num(r.moistV, 3);
  j += ",\"moisturePct\":" + num(r.moistPct, 1);
  j += ",\"airTemp\":"     + num(r.airTemp, 1, r.airOk);
  j += ",\"airHum\":"      + num(r.airHum, 0, r.airOk);
  if (forCloud) j += ",\"time\":{\".sv\":\"timestamp\"}";   // Firebase fills in server time
  j += "}";
  return j;
}

void uploadReading() {
  if (!cloudReady) return;
  String body = readingJson(true);
  bool ok1 = fbRequest("PUT",  "/soil/latest", body);
  bool ok2 = fbRequest("POST", "/soil/history", body);
  Serial.println(ok1 && ok2 ? "Uploaded to Firebase" : "Upload failed");
}

void sendHeartbeat() {
  String body = "{\"online\":true,\"ip\":\"" + WiFi.localIP().toString() +
                "\",\"lastSeen\":{\".sv\":\"timestamp\"}}";
  fbRequest("PUT", "/soil/device", body);
}

// Reads /soil/command, e.g. {"id":1765500000000,"at":...}. Returns true if there is a NEW command.
bool checkCommand(long long &id) {
  String resp;
  if (!fbRequest("GET", "/soil/command", "", &resp)) return false;
  int p = resp.indexOf("\"id\":");
  if (p < 0) { cmdInitialised = true; return false; }
  id = atoll(resp.c_str() + p + 5);
  if (!cmdInitialised) {                 // ignore an old command left from before this boot
    lastCmdId = id;
    cmdInitialised = true;
    return false;
  }
  if (id != lastCmdId) { lastCmdId = id; return true; }
  return false;
}

// =====================================================================
//                              Soil test
// =====================================================================

void runTest(long long testId, const String &source) {
  Serial.printf("\n--- Soil test (%s) ---\n", source.c_str());
  showLines("Testing...", "Keep probes still");

  Reading r;
  r.testId = testId;
  r.source = source;

  r.moistV   = readVolts(PIN_MOIST);
  r.moistPct = moisturePercent(r.moistV);

  r.airOk = readAir(r.airTemp, r.airHum);
  r.valid = true;
  last = r;

  Serial.printf("Moisture : %.3f V -> %.0f %%\n", r.moistV, r.moistPct);
  Serial.printf("Air      : %s %.1f C, %.0f %%\n", r.airOk ? "" : "(DHT22 not found)", r.airTemp, r.airHum);

  showLines("Moist " + num(r.moistPct, 0) + " %",
            "Air " + num(r.airTemp, 1, r.airOk) + "C",
            "Humidity " + num(r.airHum, 0, r.airOk) + "%");

  uploadReading();
}

// =====================================================================
//                              OLED (optional)
// =====================================================================

void showLines(const String &l1, const String &l2, const String &l3, const String &l4) {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.setTextSize(1);
  display.setCursor(0, 0);  display.println(l1);
  display.setCursor(0, 16); display.println(l2);
  display.setCursor(0, 32); display.println(l3);
  display.setCursor(0, 48); display.println(l4);
  display.display();
}

// =====================================================================
//                              Calibration storage
// =====================================================================

void loadCalibration() {
  prefs.begin("soilcal", true);
  cal.moistDryV = prefs.getFloat("mDry", CAL_DEFAULTS.moistDryV);
  cal.moistWetV = prefs.getFloat("mWet", CAL_DEFAULTS.moistWetV);
  prefs.end();
}

void saveCalibration() {
  prefs.begin("soilcal", false);
  prefs.putFloat("mDry", cal.moistDryV);
  prefs.putFloat("mWet", cal.moistWetV);
  prefs.end();
}

// =====================================================================
//                              Local web page (backup, no internet needed)
// =====================================================================

const char LOCAL_HTML[] = R"rawliteral(
<!DOCTYPE html><html><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Soil Tester (local)</title>
<style>
body{font-family:sans-serif;margin:0;background:#f3f5f1;color:#222}
header{background:#3b6d11;color:#fff;padding:14px 16px;font-size:20px}
main{padding:14px;max-width:520px;margin:auto}
.btn{display:block;width:100%;padding:15px;font-size:17px;border:0;border-radius:10px;background:#3b6d11;color:#fff;margin-top:8px}
.small{padding:10px;font-size:15px;background:#555}
.grid{display:grid;grid-template-columns:1fr 1fr;gap:10px;margin-top:14px}
.card{background:#fff;border-radius:10px;padding:12px;box-shadow:0 1px 3px rgba(0,0,0,.1)}
.l{font-size:13px;color:#666}.v{font-size:24px;margin-top:4px}
#st{margin-top:10px;font-size:14px;color:#555;text-align:center}
details{margin-top:16px;background:#fff;border-radius:10px;padding:12px}
input{width:100%;padding:10px;font-size:16px;box-sizing:border-box;margin-top:6px}
#live{font-family:monospace;font-size:13px;white-space:pre;margin-top:8px}
</style></head><body>
<header>Smart Soil Tester (local)</header><main>
<button class="btn" onclick="runTest()">Run soil test</button><div id="st">Local backup page</div>
<div class="grid">
<div class="card"><div class="l">Soil moisture</div><div class="v" id="m">--</div>%</div>
<div class="card"><div class="l">Air temp</div><div class="v" id="a">--</div>&deg;C</div>
<div class="card"><div class="l">Humidity</div><div class="v" id="h">--</div>%</div>
</div>
<details><summary>Calibration</summary>
<button class="btn small" onclick="live()">Show live voltages</button><div id="live"></div>
<p>Moisture: fork in dry air, then tap</p><button class="btn small" onclick="cal('moist-dry')">Save DRY</button>
<p>Fork in a glass of water, then tap</p><button class="btn small" onclick="cal('moist-wet')">Save WET</button>
<button class="btn small" onclick="cal('reset')">Reset calibration</button>
</details></main>
<script>
const f=(v,d)=>v===null||v===undefined?'--':Number(v).toFixed(d);
function show(r){if(!r.valid)return;m.textContent=f(r.moisturePct,0);
a.textContent=f(r.airTemp,1);h.textContent=f(r.airHum,0);}
async function runTest(){st.textContent='Testing...';try{show(await (await fetch('/api/test',{method:'POST'})).json());st.textContent='Done';}catch(x){st.textContent='Could not reach the tester';}}
async function live(){const r=await (await fetch('/api/live')).json();document.getElementById('live').textContent='Moisture '+f(r.moistureV,3)+' V';}
async function cal(n){const r=await (await fetch('/api/cal/'+n,{method:'POST'})).json();st.textContent=r.msg;}
fetch('/api/reading').then(r=>r.json()).then(show);
</script></body></html>
)rawliteral";

void sendMsg(const String &msg) {
  server.send(200, "application/json", "{\"msg\":\"" + msg + "\"}");
}

void setupRoutes() {
  server.on("/", HTTP_GET, []() { server.send(200, "text/html", LOCAL_HTML); });
  server.on("/api/reading", HTTP_GET, []() { server.send(200, "application/json", readingJson(false)); });
  server.on("/api/test", HTTP_POST, []() {
    runTest(0, "local");
    server.send(200, "application/json", readingJson(false));
  });
  server.on("/api/live", HTTP_GET, []() {
    server.send(200, "application/json",
      "{\"moistureV\":" + num(readVolts(PIN_MOIST), 3) + "}");
  });
  server.on("/api/cal/moist-dry", HTTP_POST, []() {
    cal.moistDryV = readVolts(PIN_MOIST, 64); saveCalibration();
    sendMsg("Dry saved: " + String(cal.moistDryV, 3) + " V");
  });
  server.on("/api/cal/moist-wet", HTTP_POST, []() {
    cal.moistWetV = readVolts(PIN_MOIST, 64); saveCalibration();
    sendMsg("Wet saved: " + String(cal.moistWetV, 3) + " V");
  });
  server.on("/api/cal/reset", HTTP_POST, []() {
    cal = CAL_DEFAULTS; saveCalibration();
    sendMsg("Calibration reset");
  });
}

// =====================================================================
//                              Setup / loop
// =====================================================================

void setup() {
  Serial.begin(115200);
  delay(300);
  Serial.println("\nSmart Soil Monitor starting");

  pinMode(PIN_BUTTON, INPUT_PULLUP);
  analogSetAttenuation(ADC_11db);          // analog range 0 - ~3.1 V
  Wire.begin(PIN_SDA, PIN_SCL);
  display.begin(SSD1306_SWITCHCAPVCC, 0x3C);
  dht.begin();
  loadCalibration();
  last.valid = false;

  // WiFi: join the phone hotspot AND make our own backup hotspot
  WiFi.mode(WIFI_AP_STA);
  WiFi.softAP(AP_SSID, AP_PASS);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  showLines("Connecting WiFi...", WIFI_SSID);
  Serial.printf("Connecting to %s", WIFI_SSID);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 15000) { delay(500); Serial.print("."); }
  Serial.println();

  cloudReady = (WiFi.status() == WL_CONNECTED);
  if (cloudReady) {
    Serial.print("WiFi connected. Local page: http://"); Serial.println(WiFi.localIP());
    sendHeartbeat();
  } else {
    Serial.println("WiFi not connected - running offline. Join hotspot SoilTester, open http://192.168.4.1");
  }

  setupRoutes();
  server.begin();

  showLines("Soil Tester ready",
            cloudReady ? "Online (Firebase)" : "Offline mode",
            cloudReady ? WiFi.localIP().toString() : "WiFi: " + String(AP_SSID),
            "Press button to test");
}

void loop() {
  server.handleClient();

  // Physical button (debounced)
  static int lastState = HIGH;
  static unsigned long changedAt = 0;
  static bool handled = false;
  int s = digitalRead(PIN_BUTTON);
  if (s != lastState) { changedAt = millis(); lastState = s; handled = false; }
  if (s == LOW && !handled && millis() - changedAt > 50) {
    handled = true;
    runTest(0, "button");
  }

  // Reconnect WiFi if it dropped
  cloudReady = (WiFi.status() == WL_CONNECTED);

  // Check the website's "Run soil test" button every 3 s
  if (cloudReady && millis() - lastPoll > 3000) {
    lastPoll = millis();
    long long id;
    if (checkCommand(id)) runTest(id, "web");
  }

  // Tell the website we are online every 20 s
  if (cloudReady && millis() - lastBeat > 20000) {
    lastBeat = millis();
    sendHeartbeat();
  }
}

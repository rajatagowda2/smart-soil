/*
  Smart Soil Monitoring - ESP32 firmware
  ======================================
  Board   : ESP32 Dev Module (ESP32 DevKit V1, 30-pin) on the ESP32S 30P expansion board
  Core    : esp32 by Espressif Systems 3.3.x
  Libraries (Library Manager):
    - DHT sensor library (Adafruit) + Adafruit Unified Sensor
    - OneWire 2.3.8
    - DallasTemperature
    - Adafruit SSD1306 + Adafruit GFX
  Built in: WiFi, WebServer, HTTPClient, WiFiClientSecure, Preferences, Wire

  Wiring (expansion board rows, S = signal, V = 3.3V, G = GND)
    DHT11 (air temp/humidity) : D26 row   (D->S, V->V, G->G)
    Test button               : D13 row   (one leg S, diagonal leg G)
    TDS module                : D34 row   (A->S, +->V, -->G)
    Moisture module (HW-103)  : D35 row   (AO->S, VCC->V, GND->G, DO unused)
    DS18B20 probe             : D33 row   (yellow->S, red->V, black->G, 4.7k between yellow and red)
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
#include <OneWire.h>
#include <DallasTemperature.h>
#include "config.h"

// ---------------- Pins ----------------
const int PIN_DHT     = 26;
const int PIN_BUTTON  = 13;
const int PIN_TDS     = 34;
const int PIN_MOIST   = 35;
const int PIN_DS18B20 = 33;
const int PIN_SDA     = 21;
const int PIN_SCL     = 22;

// ---------------- Objects ----------------
DHT dht(PIN_DHT, DHT11);
OneWire oneWire(PIN_DS18B20);
DallasTemperature ds18b20(&oneWire);
Adafruit_SSD1306 display(128, 64, &Wire, -1);
WebServer server(80);
Preferences prefs;

// ---------------- Calibration (saved in flash) ----------------
struct Calibration {
  float moistDryV;   // moisture module output with fork in dry air
  float moistWetV;   // moisture module output with fork in water
  float tdsK;        // TDS correction factor
} cal;
const Calibration CAL_DEFAULTS = {3.10f, 1.20f, 1.00f};

// ---------------- Last test ----------------
struct Reading {
  bool      valid;
  long long testId;     // website command id, or 0 for button tests
  String    source;     // "button" or "web"
  float moistV, moistPct;
  float tdsV, tdsPpm, ecUs;
  float waterTemp; bool waterTempOk;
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

// DFRobot TDS formula with temperature compensation (reference 25 C)
float tdsFromVoltage(float v, float tempC, float k) {
  if (v < 0.16f) v = 0;                    // ESP32 reads ~0.14 V when the input is 0 V
  float coef  = 1.0f + 0.02f * (tempC - 25.0f);
  float cv    = v / coef;
  float tds   = (133.42f * cv * cv * cv - 255.86f * cv * cv + 857.39f * cv) * 0.5f * k;
  return tds < 0 ? 0 : tds;
}

bool readWaterTemp(float &t) {
  ds18b20.requestTemperatures();
  t = ds18b20.getTempCByIndex(0);
  return t != DEVICE_DISCONNECTED_C && t > -20 && t < 80;
}

bool readAir(float &t, float &h) {
  for (int i = 0; i < 2; i++) {
    t = dht.readTemperature();
    h = dht.readHumidity();
    if (!isnan(t) && !isnan(h)) return true;
    delay(1100);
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
  j += ",\"tdsV\":"        + num(r.tdsV, 3);
  j += ",\"tdsPpm\":"      + num(r.tdsPpm, 0);
  j += ",\"ecUs\":"        + num(r.ecUs, 0);
  j += ",\"waterTemp\":"   + num(r.waterTemp, 1, r.waterTempOk);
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

  r.waterTempOk = readWaterTemp(r.waterTemp);
  float compT = r.waterTempOk ? r.waterTemp : 25.0f;

  r.tdsV   = readVolts(PIN_TDS);
  r.tdsPpm = tdsFromVoltage(r.tdsV, compT, cal.tdsK);
  r.ecUs   = r.tdsPpm * 2.0f;              // TDS factor 0.5

  r.airOk = readAir(r.airTemp, r.airHum);
  r.valid = true;
  last = r;

  Serial.printf("Moisture : %.3f V -> %.0f %%\n", r.moistV, r.moistPct);
  Serial.printf("TDS      : %.3f V -> %.0f ppm, EC %.0f uS/cm\n", r.tdsV, r.tdsPpm, r.ecUs);
  Serial.printf("Sample T : %s %.1f C\n", r.waterTempOk ? "" : "(probe not found)", r.waterTemp);
  Serial.printf("Air      : %s %.1f C, %.0f %%\n", r.airOk ? "" : "(DHT11 not found)", r.airTemp, r.airHum);

  showLines("Moist " + num(r.moistPct, 0) + " %",
            "TDS " + num(r.tdsPpm, 0) + " ppm",
            "Sample " + num(r.waterTemp, 1, r.waterTempOk) + " C",
            "Air " + num(r.airTemp, 1, r.airOk) + "C " + num(r.airHum, 0, r.airOk) + "%");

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
  cal.tdsK      = prefs.getFloat("tdsK", CAL_DEFAULTS.tdsK);
  prefs.end();
}

void saveCalibration() {
  prefs.begin("soilcal", false);
  prefs.putFloat("mDry", cal.moistDryV);
  prefs.putFloat("mWet", cal.moistWetV);
  prefs.putFloat("tdsK", cal.tdsK);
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
<div class="card"><div class="l">TDS</div><div class="v" id="t">--</div>ppm</div>
<div class="card"><div class="l">EC</div><div class="v" id="e">--</div>&micro;S/cm</div>
<div class="card"><div class="l">Sample temp</div><div class="v" id="w">--</div>&deg;C</div>
<div class="card"><div class="l">Air temp</div><div class="v" id="a">--</div>&deg;C</div>
<div class="card"><div class="l">Humidity</div><div class="v" id="h">--</div>%</div>
</div>
<details><summary>Calibration</summary>
<button class="btn small" onclick="live()">Show live voltages</button><div id="live"></div>
<p>Moisture: fork in dry air, then tap</p><button class="btn small" onclick="cal('moist-dry')">Save DRY</button>
<p>Fork in a glass of water, then tap</p><button class="btn small" onclick="cal('moist-wet')">Save WET</button>
<p>TDS (optional, needs a solution of known TDS)</p><input id="k" type="number" placeholder="Known TDS ppm">
<button class="btn small" onclick="calTds()">Save TDS</button>
<button class="btn small" onclick="cal('reset')">Reset calibration</button>
</details></main>
<script>
const f=(v,d)=>v===null||v===undefined?'--':Number(v).toFixed(d);
function show(r){if(!r.valid)return;m.textContent=f(r.moisturePct,0);t.textContent=f(r.tdsPpm,0);
e.textContent=f(r.ecUs,0);w.textContent=f(r.waterTemp,1);a.textContent=f(r.airTemp,1);h.textContent=f(r.airHum,0);}
async function runTest(){st.textContent='Testing...';try{show(await (await fetch('/api/test',{method:'POST'})).json());st.textContent='Done';}catch(x){st.textContent='Could not reach the tester';}}
async function live(){const r=await (await fetch('/api/live')).json();document.getElementById('live').textContent='Moisture '+f(r.moistureV,3)+' V\nTDS      '+f(r.tdsV,3)+' V';}
async function cal(n){const r=await (await fetch('/api/cal/'+n,{method:'POST'})).json();st.textContent=r.msg;}
async function calTds(){const v=k.value;if(!v||v<=0){st.textContent='Enter the known TDS first';return;}
const r=await (await fetch('/api/cal/tds?known='+v,{method:'POST'})).json();st.textContent=r.msg;}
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
      "{\"moistureV\":" + num(readVolts(PIN_MOIST), 3) + ",\"tdsV\":" + num(readVolts(PIN_TDS), 3) + "}");
  });
  server.on("/api/cal/moist-dry", HTTP_POST, []() {
    cal.moistDryV = readVolts(PIN_MOIST, 64); saveCalibration();
    sendMsg("Dry saved: " + String(cal.moistDryV, 3) + " V");
  });
  server.on("/api/cal/moist-wet", HTTP_POST, []() {
    cal.moistWetV = readVolts(PIN_MOIST, 64); saveCalibration();
    sendMsg("Wet saved: " + String(cal.moistWetV, 3) + " V");
  });
  server.on("/api/cal/tds", HTTP_POST, []() {
    float known = server.arg("known").toFloat();
    float t; float temp = readWaterTemp(t) ? t : 25.0f;
    float raw = tdsFromVoltage(readVolts(PIN_TDS, 64), temp, 1.0f);
    if (known <= 0 || raw < 1) { sendMsg("TDS calibration failed - is the probe in the solution?"); return; }
    cal.tdsK = known / raw; saveCalibration();
    sendMsg("TDS factor saved: " + String(cal.tdsK, 3));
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
  ds18b20.begin();
  ds18b20.setResolution(12);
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

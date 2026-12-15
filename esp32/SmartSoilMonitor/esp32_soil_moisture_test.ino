// Soil moisture sensor test: read analog value, print raw + % to Serial
// Board: ESP32 Dev Module | No extra libraries needed
// Sensor AO/AOUT -> GPIO34 (ADC1 pin, keeps working when WiFi is on)

#define SOIL_PIN 34

// ---- Calibration: replace with your own readings (see Serial output) ----
// DRY_VALUE = raw reading with sensor in open air / dry soil
// WET_VALUE = raw reading with sensor in a glass of water (up to the line, not the electronics)
int DRY_VALUE = 4095;
int WET_VALUE = 1500;

const int SAMPLES = 10;   // average several reads to smooth out noise

int readSoilRaw() {
  long sum = 0;
  for (int i = 0; i < SAMPLES; i++) {
    sum += analogRead(SOIL_PIN);
    delay(10);
  }
  return sum / SAMPLES;
}

void setup() {
  Serial.begin(115200);
  delay(1000);
  analogReadResolution(12);         // 0 - 4095
  analogSetAttenuation(ADC_11db);   // full 0 - ~3.3V input range
  Serial.println("\n=== Soil moisture sensor test ===");
}

void loop() {
  int raw = readSoilRaw();

  // Higher raw = drier. Map to 0% (dry) .. 100% (wet)
  int percent = map(raw, DRY_VALUE, WET_VALUE, 0, 100);
  percent = constrain(percent, 0, 100);

  Serial.printf("Raw: %4d | Moisture: %3d %%\n", raw, percent);
  delay(1000);
}

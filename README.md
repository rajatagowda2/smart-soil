# Smart Soil Monitoring

ESP32 soil tester that measures **soil moisture, TDS / EC (nutrient level), sample temperature, air temperature and humidity**, and shows the results live on a website.

## How it works

```
 [Sensors] -> [ESP32] --WiFi (phone hotspot)--> [Firebase Realtime Database] <-- [Website on GitHub Pages]
                 ^                                         |
                 |______ "Run soil test" command __________|
```

1. The ESP32 joins your phone hotspot.
2. A test runs when you press the **button on the device** or **"Run soil test" on the website**.
3. The ESP32 uploads the readings to Firebase (`soil/latest` and `soil/history`).
4. The website reads Firebase and updates instantly on any phone or laptop.
5. **Backup without internet:** the ESP32 also creates its own WiFi `SoilTester` (password `soil1234`). Connect a phone to it and open `http://192.168.4.1`.

## Tech stack

| Part | Technology |
|---|---|
| Device | ESP32 DevKit V1, Arduino C++ (Arduino IDE 2, esp32 core 3.3.x) |
| Database | Firebase Realtime Database (free Spark plan) |
| Website | HTML + CSS + JavaScript, Firebase JS SDK |
| Hosting | GitHub Pages (from the `docs` folder) |

## Folder layout

```
SmartSoilMonitor/
├── README.md                 this guide
├── database.rules.json       Firebase database rules
├── .gitignore                keeps config.h (WiFi password) off GitHub
├── docs/                     the website (GitHub Pages serves this folder)
│   ├── index.html
│   ├── style.css
│   ├── app.js
│   └── firebase-config.js    <- paste your Firebase config here
└── esp32/SmartSoilMonitor/   the Arduino sketch
    ├── SmartSoilMonitor.ino
    ├── config.example.h      template
    └── config.h              <- your WiFi + Firebase URL (private)
```

## Wiring (ESP32S 30P expansion board, jumper on V + 3.3V)

| Part | Row | Connection |
|---|---|---|
| DHT11 | D26 | D -> S, V -> V, G -> G |
| Test button | D13 | one leg -> S, diagonal leg -> G |
| TDS module | D34 | A -> S, + -> V, - -> G |
| Moisture module (HW-103) | D35 | AO -> S, VCC -> V, GND -> G (DO unused) |
| DS18B20 probe | D33 | yellow -> S, red -> V, black -> G, 4.7k between yellow and red |
| OLED (optional) | I2C block | GND -> GND, VDD -> VCC, SDA -> D21, SCK -> D22 |

## Setup step 1: Firebase (about 10 minutes)

1. Go to https://console.firebase.google.com and sign in with your Google account.
2. **Add project**, name it e.g. `smart-soil`. Google Analytics is not needed.
3. Left menu **Build -> Realtime Database -> Create database**. Pick a location (Singapore is closest to India) and choose **Start in locked mode**.
4. Open the **Rules** tab, paste the contents of `database.rules.json`, and click **Publish**.
5. Copy the **database URL** shown at the top of the Data tab (looks like `https://smart-soil-xxxxx-default-rtdb.asia-southeast1.firebasedatabase.app`).
6. **Project settings (gear icon) -> General -> Your apps -> Web (`</>`)**. Register an app (no hosting needed) and copy the `firebaseConfig` values.

> The rules let anyone who knows the URL read and write the `soil` data. That's fine for a project demo. Don't store anything private there.

## Setup step 2: fill in the settings

- `docs/firebase-config.js`: paste the values from step 1.6.
- `esp32/SmartSoilMonitor/config.h`: set `WIFI_SSID`, `WIFI_PASSWORD` (your phone hotspot; it must be **2.4 GHz**) and `FIREBASE_URL` (step 1.5, no trailing `/`).

## Setup step 3: upload to the ESP32

1. Arduino IDE: **File -> Open -> esp32/SmartSoilMonitor/SmartSoilMonitor.ino**.
2. Libraries (Library Manager): DHT sensor library, Adafruit Unified Sensor, OneWire, DallasTemperature, Adafruit SSD1306, Adafruit GFX.
3. **Tools -> Board -> esp32 -> ESP32 Dev Module**, **Port -> COMx**, then Upload. If it sticks at "Connecting...", hold **BOOT**.
4. Serial Monitor at 115200 shows the WiFi status and every test.

## Setup step 4: put the website live on GitHub Pages

1. Create a new repository on GitHub, e.g. `smart-soil-monitoring` (Public).
2. Upload this whole folder. `config.h` is skipped automatically by `.gitignore` when you use git:
   ```
   cd Documents/SmartSoilMonitor
   git init
   git add .
   git commit -m "Smart Soil Monitoring"
   git branch -M main
   git remote add origin https://github.com/<your-username>/smart-soil-monitoring.git
   git push -u origin main
   ```
3. Repository **Settings -> Pages -> Source: Deploy from a branch -> Branch `main`, folder `/docs`** -> Save.
4. After about a minute the site is live at `https://<your-username>.github.io/smart-soil-monitoring/`.

## Doing a soil test

1. Turn on the phone hotspot, then power the ESP32. The website shows **Device online** within about 20 seconds.
2. Push the moisture fork into unmixed soil.
3. Mix soil with distilled water (about 1 part soil : 2.5 parts water), stir, and let it settle. Put the TDS probe and the DS18B20 probe in the water.
4. Press the device button or **Run soil test** on the website. Results appear in a few seconds.

## Calibration (do once, on the local page)

Connect to WiFi `SoilTester`, open `http://192.168.4.1`, then open **Calibration**:

- **Moisture:** fork in dry air -> **Save DRY**; fork in a glass of water -> **Save WET**.
- **TDS (optional):** probe in a solution of known TDS -> enter the value -> **Save TDS**.

Values are saved on the ESP32 and kept after a restart.

## Future scope

- pH sensor and NPK (nitrogen, phosphorus, potassium) sensor
- Fertilizer recommendations based on the readings
- ADS1115 16-bit converter for more accurate analog readings
- Automatic irrigation, SMS alerts, and charts of history

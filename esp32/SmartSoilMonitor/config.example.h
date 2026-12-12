// Copy this file to "config.h" (same folder) and fill in your values.
// config.h is in .gitignore so your WiFi password never goes to GitHub.
#pragma once

// WiFi that has internet - e.g. your phone hotspot
#define WIFI_SSID     "YourHotspotName"
#define WIFI_PASSWORD "YourHotspotPassword"

// Firebase Realtime Database URL - from the Firebase console, no trailing slash
// Example: "https://smart-soil-12345-default-rtdb.asia-southeast1.firebasedatabase.app"
#define FIREBASE_URL  "https://YOUR-PROJECT-default-rtdb.asia-southeast1.firebasedatabase.app"

// Backup hotspot the ESP32 creates itself (works without internet)
#define AP_SSID "SoilTester"
#define AP_PASS "soil1234"   // at least 8 characters

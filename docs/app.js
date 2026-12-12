// Smart Soil Monitoring - website logic
// Reads live data from Firebase Realtime Database and sends "run test" commands to the ESP32.
import { initializeApp } from "https://www.gstatic.com/firebasejs/10.12.2/firebase-app.js";
import {
  getDatabase, ref, onValue, set, query, limitToLast, serverTimestamp
} from "https://www.gstatic.com/firebasejs/10.12.2/firebase-database.js";
import { firebaseConfig } from "./firebase-config.js";

const app = initializeApp(firebaseConfig);
const db = getDatabase(app);

const $ = (id) => document.getElementById(id);
const fmt = (v, d) => (v === null || v === undefined || Number.isNaN(v)) ? "--" : Number(v).toFixed(d);
const timeText = (ms) => ms ? new Date(ms).toLocaleString() : "--";

let serverOffset = 0;      // difference between Firebase server time and this computer's clock
let lastSeen = 0;          // last heartbeat from the ESP32
let pendingId = null;      // id of the test we asked for
let pendingTimer = null;

// ---------- Server time offset ----------
onValue(ref(db, ".info/serverTimeOffset"), (snap) => { serverOffset = snap.val() || 0; });

// ---------- Device online / offline ----------
onValue(ref(db, "soil/device"), (snap) => {
  const d = snap.val();
  lastSeen = d && d.lastSeen ? d.lastSeen : 0;
  updateOnline();
});

function updateOnline() {
  const now = Date.now() + serverOffset;
  const online = lastSeen && now - lastSeen < 60000;   // heartbeat every 20 s
  const pill = $("deviceStatus");
  pill.textContent = online ? "Device online" : "Device offline";
  pill.className = "pill " + (online ? "online" : "offline");
}
setInterval(updateOnline, 5000);

// ---------- Latest reading ----------
onValue(ref(db, "soil/latest"), (snap) => {
  const r = snap.val();
  if (!r) return;
  $("moisture").textContent  = fmt(r.moisturePct, 0);
  $("tds").textContent       = fmt(r.tdsPpm, 0);
  $("ec").textContent        = fmt(r.ecUs, 0);
  $("waterTemp").textContent = fmt(r.waterTemp, 1);
  $("airTemp").textContent   = fmt(r.airTemp, 1);
  $("airHum").textContent    = fmt(r.airHum, 0);
  $("lastTime").textContent  = `Last test: ${timeText(r.time)} (${sourceText(r.source)})`;

  if (pendingId !== null && r.testId === pendingId) {
    clearTimeout(pendingTimer);
    pendingId = null;
    $("testBtn").disabled = false;
    $("status").textContent = "Test complete.";
  }
});

function sourceText(s) {
  return s === "web" ? "website" : s === "button" ? "device button" : s === "local" ? "local page" : (s || "--");
}

// ---------- History (last 10 tests) ----------
onValue(query(ref(db, "soil/history"), limitToLast(10)), (snap) => {
  const rows = [];
  snap.forEach((child) => { rows.push(child.val()); });
  rows.reverse();
  const tbody = $("history");
  if (rows.length === 0) {
    tbody.innerHTML = '<tr><td colspan="8">No tests yet</td></tr>';
    return;
  }
  tbody.innerHTML = rows.map((r) => `
    <tr>
      <td>${timeText(r.time)}</td>
      <td>${sourceText(r.source)}</td>
      <td>${fmt(r.moisturePct, 0)}</td>
      <td>${fmt(r.tdsPpm, 0)}</td>
      <td>${fmt(r.ecUs, 0)}</td>
      <td>${fmt(r.waterTemp, 1)}</td>
      <td>${fmt(r.airTemp, 1)}</td>
      <td>${fmt(r.airHum, 0)}</td>
    </tr>`).join("");
});

// ---------- Run soil test button ----------
$("testBtn").addEventListener("click", async () => {
  pendingId = Date.now();
  $("testBtn").disabled = true;
  $("status").textContent = "Asking the device to test... (takes about 10 seconds)";
  try {
    await set(ref(db, "soil/command"), { id: pendingId, at: serverTimestamp() });
  } catch (err) {
    $("status").textContent = "Could not send the command: " + err.message;
    $("testBtn").disabled = false;
    pendingId = null;
    return;
  }
  pendingTimer = setTimeout(() => {
    if (pendingId !== null) {
      pendingId = null;
      $("testBtn").disabled = false;
      $("status").textContent = "No reply from the device. Is it powered and online?";
    }
  }, 30000);
});

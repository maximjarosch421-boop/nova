/*
  NOVA – Licht-Steuerung für den Joyor S5   (Firmware v3.2)
  Board: ESP32 DevKit (Arduino-IDE, ESP32-Core 4.x – 3.3.x geht auch)

  ===== VOR DEM ERSTEN HOCHLADEN PER USB =====
  1. Unten bei NOVA_PIN deine eigene 6-stellige PIN eintragen (nicht 123456 / 000000).
     Die PIN wird beim ersten Start im ESP32 gespeichert. Spätere Updates aus der App
     (fertige Firmware von GitHub, ohne PIN) behalten deine PIN.
     Ohne PIN im Sketch und ohne gespeicherte PIN erzeugt der ESP32 eine zufällige PIN
     und schreibt sie in den Seriellen Monitor (115200 Baud).
  2. Werkzeuge -> Partition Scheme -> "Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)"
  3. Neue .bin für das Update per App: Sketch -> Kompilierte Binärdatei exportieren

  PIN geändert oder iPhone verbindet nicht mehr („Peer removed pairing information“)?
  Am iPhone: Einstellungen -> Bluetooth -> JoyorS5-Licht -> (i) -> „Dieses Gerät ignorieren“,
  dann neu verbinden.

  Hardware:
    Lichter (je MOSFET, low-side): VL=25, VR=26, HL=27, HR=13  (Zuordnung in der App tauschbar)
    Akku-Messung: 48 V -> 100 kΩ -> GPIO 34 -> 5,1 kΩ -> GND
    12-V-Wandler an/aus: GPIO 4
    MPU6050 (optional): VCC=3,3 V, GND, SDA=21, SCL=22, INT=33 (Aufwecken aus dem Schlafmodus)

  Befehle (Text an CMD-Characteristic – nur nach Kopplung mit PIN):
    m<n>     Modus 0 aus, 1 links, 2 rechts, 3 warn, 4 lauflicht, 5 wechsel, 6 strobo, 7 atmen,
             8 alle, 9 vorne, 10 hinten, 11 polizei, 12 sos, 13 startsequenz, 14 finden,
             15 eigener effekt, 17 herzschlag, 18 feuer, 19 gewitter, 20 glitzer,
             21 knight rider, 22 countdown, 23 startampel
    h0..100 Helligkeit   t200..700 Tempo   a0/a1 Blinker 20 s aus   f0..400 Übergänge in ms
    B0/B1 Bremslicht   K0/K1 Blinker-Aus nach Kurve   D0/D1 Diebstahlalarm   A0/A1 Licht reagiert aufs Gas
    W0/W1 Begrüßung  w<n> Stil   G0/G1 Abschied  g<n> Stil
    C1/C2 Kalibrieren   F0/F1 Sturzerkennung, F2 quittieren   H<°C> Wärmeschutz   S<min> Schlafmodus
    M0/M1 Live-Messwerte   I0/I1 Diagnose-Werte   T<s> Timer (Licht aus nach s Sekunden, 0 = aus)
    L<4 Ziffern> Lichter direkt (Musik/Shows)   J<4 Ziffern> Ausgänge direkt (Diagnose, ohne Zuordnung)
    c<4 Ziffern> Kanal-Zuordnung, z.B. c1023 = vorne links/rechts getauscht
    v<mV> Akku-Spannung abgleichen (echte Spannung in mV, z.B. v51230)
    X / Y<daten> / Z  eigenen Effekt hochladen
    O<bytes> / OE / OA  Firmware-Update
    U<platz>,<bytes>,<schleife>,<name> / UE / UA  Speicherplatz hochladen;  Ux<platz> löschen
    Q<platz> Speicherplatz abspielen   b<n> beim Einschalten starten (-1 nichts, Modus, 100+Platz)
    N<6 Ziffern> neue PIN (gilt für neue Kopplungen)   P0 alle Kopplungen löschen   R1 Neustart
*/

// ================== DEINE PIN ==================
#ifndef NOVA_PIN
#define NOVA_PIN 0          // <- hier deine 6-stellige PIN eintragen, z.B. 482915
#endif
static_assert(NOVA_PIN == 0 || (NOVA_PIN >= 100000 && NOVA_PIN <= 999999), "NOVA_PIN muss 6-stellig sein.");
static_assert(NOVA_PIN != 123456 && NOVA_PIN != 111111 && NOVA_PIN != 654321, "Diese PIN ist zu leicht zu erraten.");
// ===============================================

#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 4
  #define NOVA_BLE4 1
  #include <BLE.h>
#else
  #define NOVA_BLE4 0
  #include <BLEDevice.h>
  #include <BLEServer.h>
  #include <BLEUtils.h>
  #include <BLE2902.h>
  #include <BLESecurity.h>
  #include "esp_gap_ble_api.h"
#endif
#include <Preferences.h>
#include <Wire.h>
#include <Update.h>
#include <LittleFS.h>
#include <vector>
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define FW_VERSION "3.4"

// ================== EINSTELLUNGEN ==================
const char* BLE_NAME = "JoyorS5-Licht";
const int PINS[4] = {25, 26, 27, 13};     // Ausgänge 1–4 (VL, VR, HL, HR ab Werk)
const int PIN_VBAT = 34;
const float VBAT_DIV = (100.0f + 5.1f) / 5.1f;   // 100 kΩ oben, 5,1 kΩ unten
const int PIN_SDA = 21, PIN_SCL = 22;
const int PIN_PWR12 = 4;          // schaltet den 12-V-Wandler ein
const int PIN_INT = 33;           // MPU6050 INT -> weckt den ESP32 auf
const int PWM_HZ = 20000;         // 20 kHz: kein Flackern/Streifen in Handy-Videos
const int PWM_BITS = 10;
const int MAX_FAILS = 5;          // falsche PIN-Versuche, danach Sperre
const unsigned long LOCK_MS = 10UL * 60UL * 1000UL;   // 10 min gesperrt
const int SLOTS = 8;              // Speicherplätze für Effekte/Shows ohne Handy
// ===================================================

#define SERVICE_UUID "7a1e0001-4b2a-4c3d-9e5f-1a2b3c4d5e6f"
#define CMD_UUID     "7a1e0002-4b2a-4c3d-9e5f-1a2b3c4d5e6f"
#define STATE_UUID   "7a1e0003-4b2a-4c3d-9e5f-1a2b3c4d5e6f"
#define OTA_UUID     "7a1e0004-4b2a-4c3d-9e5f-1a2b3c4d5e6f"

enum Mode {
  M_OFF = 0, M_LEFT, M_RIGHT, M_HAZARD, M_CHASE, M_ALT, M_STROBE, M_BREATHE,
  M_ALLON, M_FRONT, M_REAR, M_POLICE, M_SOS, M_START, M_FIND, M_CUSTOM, M_DIRECT,
  M_HEART, M_FIRE, M_STORM, M_SPARKLE, M_KITT, M_COUNTDOWN, M_RACE, M_SLOT
};
const int MODE_MAX = 23;

Mode mode = M_OFF;
unsigned long modeSince = 0;

// Einstellungen (gespeichert)
int  blinkMs = 380, bright = 100, fadeMs = 80;
bool autoOff = true, brakeEn = true, turnEn = true, welcomeEn = true, goodbyeEn = true;
int  welStyle = 0, byeStyle = 0;
bool armed = false, crashEn = true, accelFx = false;
int  heatLim = 65;        // °C, 0 = aus
int  sleepMin = 10;       // Minuten, 0 = aus
int  bootMode = -1;
uint8_t chMap[4] = {0, 1, 2, 3};   // logisches Licht -> Ausgang
float vCal = 1.0f;
uint32_t pinNow = 0;
bool liveEn = false, diagEn = false;
bool streetLock = false;   // Straßen-Sperre: alle NOVA-Lichter aus (auch Blinker/Bremslicht) – bleibt auch ohne App bestehen

// Laufzeit
volatile bool connected = false;
volatile bool stateDirty = true;
float vbat = 0, vbatRaw = 0;
unsigned long welcomeStart = 0, goodbyeStart = 0, alarmUntil = 0, armedSince = 0, timerUntil = 0;
bool braking = false;
int rcBrake = 0, rcGas = 0; uint32_t rcUntil = 0;   // Fernsteuerung aus der App (Bremse/Gas in %), gilt nur solange die App sendet
bool crash = false, hot = false;
unsigned long tiltT = 0, uprightT = 0, lastMotion = 0, directT = 0, liveT = 0;
uint8_t direct[4] = {0, 0, 0, 0};
bool rawTest = false;
float outCur[4] = {0, 0, 0, 0};          // weich geblendete Helligkeit 0..100
float lean = 0, gFwd = 0, gLat = 0, rough = 0, aLP[3] = {0, 0, 1}, vertLP = 1;
float rawA[3] = {0, 0, 0}, rawG[3] = {0, 0, 0};
Preferences prefs;

// Befehle aus dem Bluetooth-Task -> loop()
const int CMD_LEN = 48;
QueueHandle_t cmdQ = nullptr;
volatile bool wantConnect = false, wantDisconnect = false;

// Kopplung
volatile int authFails = 0;
volatile unsigned long lockUntil = 0;

// Eigener Effekt
const int MAX_STEPS = 40;
struct Step { uint8_t lv[4]; uint16_t ms; };
Step steps[MAX_STEPS];
int stepCount = 0;
String patBuf;

// Speicherplätze (Shows/Effekte im ESP32)
struct Frame { uint32_t t; uint8_t lv[4]; };
std::vector<Frame> slotFrames;
bool slotLoop = false;
uint32_t slotDur = 0;
int slotPlaying = -1;
String slotNames[SLOTS];
bool fsOk = false;

// Übertragung (Firmware oder Speicherplatz) – läuft im Bluetooth-Task
volatile bool otaActive = false, otaFirst = false, otaFinish = false;
volatile size_t otaSize = 0, otaDone = 0;
volatile int otaCode = 0;   // 0 –, 1 läuft, 2 ok, 3 fehler, 4 abgebrochen, 5 kein platz, 6 schreibfehler, 7 keine esp32-datei, 8 unvollständig
const char* const OTA_TXT[] = {"", "läuft", "ok", "fehler", "abgebrochen", "kein platz", "schreibfehler", "keine esp32-datei", "unvollständig"};
volatile bool fileActive = false, fileFinish = false;
volatile size_t fileSize = 0, fileDone = 0;
volatile int fileSlot = -1;
int fileLoop = 0;
String fileName;
uint8_t* fileBuf = nullptr;
volatile int fileCode = 0;  // 0 –, 1 läuft, 2 gespeichert, 3 fehler

// Protokoll (Diagnose)
String logBuf[8];
int logPos = 0;
void logEv(const String& s) {
  char t[12]; snprintf(t, sizeof(t), "%lus ", millis() / 1000);
  logBuf[logPos] = String(t) + s; logPos = (logPos + 1) % 8;
  Serial.println(s);
}

// MPU6050
bool mpuOk = false;
float gv[3] = {0, 0, 1};        // Schwerkraft-Richtung (Einheitsvektor)
float fw[3] = {0, 0, 0};        // Fahrtrichtung (Einheitsvektor)
bool fwOk = false;
float afFilt = 0, yawAngle = 0;
float tempC = NAN;               // Temperatur vom MPU6050-Chip
bool turned = false;
unsigned long brakeT = 0, relaxT = 0, calmT = 0;
int  calibStep = 0;
unsigned long calibStart = 0;
float calAcc[3], calBest = 0, calBestV[3];
int calN = 0;

// ---------- Speichern ----------
void saveSettings() {
  prefs.begin("nova", false);
  prefs.putInt("blink", blinkMs); prefs.putInt("bright", bright); prefs.putInt("fade", fadeMs);
  prefs.putBool("auto", autoOff); prefs.putBool("brake", brakeEn); prefs.putBool("turn", turnEn);
  prefs.putBool("wel", welcomeEn); prefs.putBool("bye", goodbyeEn);
  prefs.putInt("welS", welStyle); prefs.putInt("byeS", byeStyle);
  prefs.putBool("crash", crashEn); prefs.putInt("heat", heatLim); prefs.putInt("sleep", sleepMin);
  prefs.putBool("acc", accelFx); prefs.putInt("boot", bootMode); prefs.putBool("street", streetLock);
  prefs.putBytes("map", chMap, 4); prefs.putFloat("vcal", vCal);
  prefs.end();
}
void savePattern() {
  prefs.begin("nova", false);
  prefs.putInt("pn", stepCount);
  prefs.putBytes("pat", steps, sizeof(Step) * stepCount);
  prefs.end();
}
void saveCalib() {
  prefs.begin("nova", false);
  prefs.putBytes("gv", gv, sizeof(gv)); prefs.putBytes("fw", fw, sizeof(fw)); prefs.putBool("fwok", fwOk);
  prefs.end();
}
bool validMap(const uint8_t* m) { bool seen[4] = {0, 0, 0, 0}; for (int i = 0; i < 4; i++) { if (m[i] > 3 || seen[m[i]]) return false; seen[m[i]] = true; } return true; }
void loadAll() {
  prefs.begin("nova", true);
  blinkMs = prefs.getInt("blink", blinkMs); bright = prefs.getInt("bright", bright); fadeMs = prefs.getInt("fade", fadeMs);
  autoOff = prefs.getBool("auto", autoOff); brakeEn = prefs.getBool("brake", brakeEn);
  turnEn = prefs.getBool("turn", turnEn); welcomeEn = prefs.getBool("wel", welcomeEn);
  goodbyeEn = prefs.getBool("bye", goodbyeEn);
  welStyle = prefs.getInt("welS", 0); byeStyle = prefs.getInt("byeS", 0);
  crashEn = prefs.getBool("crash", crashEn); heatLim = prefs.getInt("heat", heatLim);
  sleepMin = prefs.getInt("sleep", sleepMin); armed = prefs.getBool("armSlp", false);
  accelFx = prefs.getBool("acc", false); bootMode = prefs.getInt("boot", -1);
  streetLock = prefs.getBool("street", false);
  uint8_t m[4]; if (prefs.getBytes("map", m, 4) == 4 && validMap(m)) memcpy(chMap, m, 4);
  vCal = prefs.getFloat("vcal", 1.0f);
  pinNow = prefs.getUInt("pin", 0);
  stepCount = constrain(prefs.getInt("pn", 0), 0, MAX_STEPS);
  if (stepCount && prefs.getBytes("pat", steps, sizeof(Step) * stepCount) != sizeof(Step) * stepCount) stepCount = 0;
  if (prefs.isKey("gv")) prefs.getBytes("gv", gv, sizeof(gv));
  if (prefs.isKey("fw")) prefs.getBytes("fw", fw, sizeof(fw));
  fwOk = prefs.getBool("fwok", false);
  prefs.end();
  // kaputte oder alte Werte abfangen
  blinkMs = constrain(blinkMs, 200, 700); bright = constrain(bright, 0, 100); fadeMs = constrain(fadeMs, 0, 400);
  heatLim = constrain(heatLim, 0, 90); sleepMin = constrain(sleepMin, 0, 120);
  welStyle = constrain(welStyle, 0, 3); byeStyle = constrain(byeStyle, 0, 3);
  if (!(vCal > 0.7f && vCal < 1.3f)) vCal = 1.0f;
  if (bootMode != -1 && !(bootMode >= 0 && bootMode <= MODE_MAX && bootMode != 16) && !(bootMode >= 100 && bootMode < 100 + SLOTS)) bootMode = -1;
  for (int i = 0; i < stepCount; i++) { steps[i].ms = constrain(steps[i].ms, 20, 12950); for (int k = 0; k < 4; k++) steps[i].lv[k] = min<uint8_t>(steps[i].lv[k], 100); }
}

void setMode(Mode m) {
  if (streetLock) m = M_OFF;                    // Straßen-Sperre: alles bleibt aus
  mode = m; modeSince = millis();
  yawAngle = 0; turned = false;
  if (m != M_DIRECT) rawTest = false;
  if (m != M_SLOT) slotPlaying = -1;
  stateDirty = true;
}

// ---------- Zustand als JSON ----------
String b(bool v) { return v ? "true" : "false"; }
String jsStr(const String& s) { String o = "\""; for (size_t i = 0; i < s.length(); i++) { char c = s[i]; if (c == '"' || c == '\\') o += '\\'; if ((uint8_t)c >= 32) o += c; } return o + "\""; }
String stateJson() {
  int oc = otaCode;
  String j = "{\"mode\":" + String((int)mode) + ",\"bright\":" + String(bright) +
         ",\"tempo\":" + String(blinkMs) + ",\"auto\":" + b(autoOff) + ",\"fade\":" + String(fadeMs) +
         ",\"v\":" + String(vbat, 1) + ",\"fw\":\"" FW_VERSION "\"" +
         ",\"mpu\":" + b(mpuOk) + ",\"cal\":" + b(fwOk) + ",\"calStep\":" + String(calibStep) +
         ",\"brakeEn\":" + b(brakeEn) + ",\"turnEn\":" + b(turnEn) +
         ",\"armed\":" + b(armed) + ",\"alarm\":" + b(millis() < alarmUntil) +
         ",\"welcome\":" + b(welcomeEn) + ",\"goodbye\":" + b(goodbyeEn) +
         ",\"wel\":" + String(welStyle) + ",\"bye\":" + String(byeStyle) +
         ",\"braking\":" + b(braking) + ",\"acc\":" + b(accelFx) + ",\"street\":" + b(streetLock) + ",\"rc\":" + b(millis() < rcUntil) +
         ",\"crashEn\":" + b(crashEn) + ",\"crash\":" + b(crash) + ",\"heatLim\":" + String(heatLim) +
         ",\"hot\":" + b(hot) + ",\"sleepMin\":" + String(sleepMin) + ",\"live\":" + b(liveEn) +
         ",\"lean\":" + String(lean, 1) + ",\"gF\":" + String(gFwd, 2) + ",\"gL\":" + String(gLat, 2) + ",\"rough\":" + String(rough, 2) +
         ",\"temp\":" + (isnan(tempC) ? String("null") : String(tempC, 1)) +
         ",\"ota\":\"" + String(OTA_TXT[constrain(oc, 0, 8)]) + "\"" +
         ",\"otaP\":" + String(otaSize ? (int)(otaDone * 100 / otaSize) : 0) +
         ",\"file\":" + String((int)fileCode) + ",\"fileP\":" + String(fileSize ? (int)(fileDone * 100 / fileSize) : 0) +
         ",\"timer\":" + String(timerUntil && (long)(timerUntil - millis()) > 0 ? (timerUntil - millis()) / 1000 : 0) +
         ",\"map\":\"" + String(chMap[0]) + String(chMap[1]) + String(chMap[2]) + String(chMap[3]) + "\"" +
         ",\"vcal\":" + String(vCal, 4) + ",\"boot\":" + String(bootMode) + ",\"slot\":" + String(slotPlaying) +
         ",\"slots\":[";
  for (int i = 0; i < SLOTS; i++) { if (i) j += ","; j += jsStr(slotNames[i]); }
  j += "],\"sec\":true";
  if (diagEn) {
    j += ",\"dg\":{\"ax\":" + String(rawA[0], 2) + ",\"ay\":" + String(rawA[1], 2) + ",\"az\":" + String(rawA[2], 2) +
         ",\"gx\":" + String(rawG[0], 1) + ",\"gy\":" + String(rawG[1], 1) + ",\"gz\":" + String(rawG[2], 1) +
         ",\"vr\":" + String(vbatRaw, 2) + ",\"heap\":" + String(ESP.getFreeHeap()) + ",\"up\":" + String(millis() / 1000) +
         ",\"rst\":" + String((int)esp_reset_reason()) + ",\"fs\":" + b(fsOk) +
         ",\"out\":[" + String((int)outCur[0]) + "," + String((int)outCur[1]) + "," + String((int)outCur[2]) + "," + String((int)outCur[3]) + "]" +
         ",\"log\":[";
    bool first = true;
    for (int k = 0; k < 8; k++) { const String& s = logBuf[(logPos + k) % 8]; if (!s.length()) continue; if (!first) j += ","; first = false; j += jsStr(s); }
    j += "]}";
  }
  return j + "}";
}

// ---------- Effekte (gleiche Rechnung wie in der App) ----------
int b36(char c) { return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'z') ? c - 'a' + 10 : 0; }
int lv9(char c) { return (c >= '0' && c <= '9') ? (c - '0') * 100 / 9 : 0; }
float hash01(uint32_t a, uint32_t b) { uint32_t h = a * 374761393u + b * 668265263u; h = (h ^ (h >> 13)) * 1274126177u; h ^= h >> 16; return (h & 0xFFFF) / 65535.0f; }
void parsePattern() {
  stepCount = 0;
  for (int i = 0; i + 6 <= (int)patBuf.length() && stepCount < MAX_STEPS; i += 6) {
    Step& s = steps[stepCount++];
    for (int k = 0; k < 4; k++) s.lv[k] = (uint8_t)lv9(patBuf[i + k]);
    s.ms = constrain((b36(patBuf[i + 4]) * 36 + b36(patBuf[i + 5])) * 10, 20, 12950);
  }
}
// Helligkeiten 0..100 für Modus m zur Zeit t. Gibt false zurück, wenn der Effekt vorbei ist.
bool fxLevels(int m, unsigned long t, int tempo, int* o) {
  o[0] = o[1] = o[2] = o[3] = 0;
  bool p = (t / tempo) % 2 == 0;
  switch (m) {
    case M_LEFT:   o[0] = o[2] = p ? 100 : 0; break;
    case M_RIGHT:  o[1] = o[3] = p ? 100 : 0; break;
    case M_HAZARD: o[0] = o[1] = o[2] = o[3] = p ? 100 : 0; break;
    case M_CHASE: { int s = (t / max(tempo / 2, 50)) % 4; o[0] = s == 0 ? 100 : 0; o[1] = s == 1 ? 100 : 0; o[3] = s == 2 ? 100 : 0; o[2] = s == 3 ? 100 : 0; break; }
    case M_ALT: o[0] = o[2] = p ? 100 : 0; o[1] = o[3] = p ? 0 : 100; break;
    case M_STROBE: { unsigned long c = t % 700; int v = (c < 360 && (c % 120) < 40) ? 100 : 0; o[0] = o[1] = o[2] = o[3] = v; break; }
    case M_BREATHE: { float x = (float)(t % (tempo * 6)) / (tempo * 6); int v = (int)((1.0f - cosf(x * 2.0f * PI)) * 50.0f); o[0] = o[1] = o[2] = o[3] = v; break; }
    case M_ALLON: o[0] = o[1] = o[2] = o[3] = 100; break;
    case M_FRONT: o[0] = o[1] = 100; break;
    case M_REAR:  o[2] = o[3] = 100; break;
    case M_POLICE: { unsigned long c = t % 600; int l = (c < 300 && (c % 100) < 50) ? 100 : 0, r = (c >= 300 && ((c - 300) % 100) < 50) ? 100 : 0; o[0] = o[2] = l; o[1] = o[3] = r; break; }
    case M_SOS: {
      static const uint8_t seq[] = {1,1,1,1,1,3, 3,1,3,1,3,3, 1,1,1,1,1,7};
      unsigned long total = 0; for (uint8_t d : seq) total += d * 150UL;
      unsigned long c = t % total, acc = 0; int v = 0;
      for (int i = 0; i < (int)sizeof(seq); i++) { acc += seq[i] * 150UL; if (c < acc) { v = (i % 2 == 0) ? 100 : 0; break; } }
      o[0] = o[1] = o[2] = o[3] = v; break;
    }
    case M_START:
      if (t < 2800) { int s = t / 700; o[2] = 100; o[3] = s >= 1 ? 100 : 0; o[0] = s >= 2 ? 100 : 0; o[1] = s >= 3 ? 100 : 0; }
      else if (t < 3400) {}
      else if (t < 4600) { int v = ((t - 3400) % 200) < 100 ? 100 : 0; o[0] = o[1] = o[2] = o[3] = v; }
      else return false;
      break;
    case M_FIND: if (t < 3000) { int v = (t % 500) < 250 ? 100 : 0; o[0] = o[1] = o[2] = o[3] = v; } else return false; break;
    case M_CUSTOM: {
      if (!stepCount) break;
      unsigned long total = 0; for (int i = 0; i < stepCount; i++) total += steps[i].ms;
      if (!total) break;
      unsigned long c = t % total, acc = 0;
      for (int i = 0; i < stepCount; i++) { acc += steps[i].ms; if (c < acc) { for (int k = 0; k < 4; k++) o[k] = steps[i].lv[k]; break; } }
      break;
    }
    case M_HEART: { unsigned long P = tempo * 3, c = t % P; int v = c < P * 12 / 100 ? 100 : (c >= P * 20 / 100 && c < P * 32 / 100) ? 70 : 0; o[0] = o[1] = o[2] = o[3] = v; break; }
    case M_FIRE: { uint32_t bkt = t / 70; for (int k = 0; k < 4; k++) o[k] = 30 + (int)(hash01(bkt, k + 1) * 70); break; }
    case M_STORM: { uint32_t bkt = t / 90; float h = hash01(bkt, 7); if (h < 0.09f) { int k = (int)(hash01(bkt, 9) * 5); for (int i = 0; i < 4; i++) o[i] = (k == 4 || k == i) ? 100 : 0; } break; }
    case M_SPARKLE: { uint32_t bkt = t / 80; for (int k = 0; k < 4; k++) o[k] = hash01(bkt, k + 11) > 0.72f ? 100 : 0; break; }
    case M_KITT: {
      static const uint8_t ord[4] = {0, 1, 3, 2};   // VL VR HR HL
      static const uint8_t tri[6] = {0, 1, 2, 3, 2, 1};
      int pos = tri[(t / max(tempo / 2, 60)) % 6];
      for (int i = 0; i < 4; i++) { int d = abs(i - pos); o[ord[i]] = d == 0 ? 100 : d == 1 ? 25 : 0; }
      break;
    }
    case M_COUNTDOWN:
      if (t < 4000) { int s = t / 1000; o[0] = s < 4 ? 100 : 0; o[1] = s < 3 ? 100 : 0; o[3] = s < 2 ? 100 : 0; o[2] = s < 1 ? 100 : 0; }
      else if (t < 5200) { int v = ((t - 4000) % 400) < 200 ? 100 : 0; o[0] = o[1] = o[2] = o[3] = v; }
      else return false;
      break;
    case M_RACE:   // wie in der Formel 1: Lichter gehen nacheinander an, alle aus = LOS (bei 4800 ms)
      if (t < 4000) { int s = t / 1000; o[2] = 100; o[3] = s >= 1 ? 100 : 0; o[0] = s >= 2 ? 100 : 0; o[1] = s >= 3 ? 100 : 0; }
      else if (t < 4800) { o[0] = o[1] = o[2] = o[3] = 100; }
      else if (t < 5400) { int v = ((t - 4800) % 200) < 80 ? 100 : 0; o[0] = o[1] = o[2] = o[3] = v; }
      else return false;
      break;
    default: break;
  }
  return true;
}

// ---------- Kopplungen / PIN ----------
void deleteBonds() {
#if NOVA_BLE4
  BLE.getSecurity().deleteAllBonds();
#else
  int n = esp_ble_get_bond_device_num();
  if (n > 0) {
    esp_ble_bond_dev_t* list = (esp_ble_bond_dev_t*)malloc(sizeof(esp_ble_bond_dev_t) * n);
    if (list) {
      esp_ble_get_bond_device_list(&n, list);
      for (int i = 0; i < n; i++) esp_ble_remove_bond_device(list[i].bd_addr);
      free(list);
    }
  }
#endif
  logEv("Kopplungen gelöscht");
}
// PIN festlegen: PIN aus dem Sketch (wenn neu) > gespeicherte PIN > Zufall
void choosePin() {
  if (NOVA_PIN != 0 && pinNow != (uint32_t)NOVA_PIN) {
    pinNow = NOVA_PIN;
    prefs.begin("nova", false); prefs.putUInt("pin", pinNow); prefs.end();
  } else if (pinNow < 100000 || pinNow > 999999) {
    pinNow = 100000 + esp_random() % 900000;
    prefs.begin("nova", false); prefs.putUInt("pin", pinNow); prefs.end();
  }
  Serial.printf("Bluetooth-PIN: %06lu\n", (unsigned long)pinNow);
}
void applyPin();   // je nach Bluetooth-Version unten

// ---------- Speicherplätze ----------
String slotPath(int s) { return "/s" + String(s) + ".bin"; }
void loadSlotNames() {
  for (int i = 0; i < SLOTS; i++) slotNames[i] = "";
  if (!fsOk) return;
  for (int i = 0; i < SLOTS; i++) {
    File f = LittleFS.open(slotPath(i), "r");
    if (!f) continue;
    uint8_t hdr[4];
    if (f.read(hdr, 4) == 4 && hdr[0] == 'N' && hdr[1] == 'V') {
      uint8_t nl = min<uint8_t>(hdr[3], 24); char nb[25]; f.read((uint8_t*)nb, nl); nb[nl] = 0;
      slotNames[i] = nb; if (!slotNames[i].length()) slotNames[i] = "Platz " + String(i + 1);
    }
    f.close();
  }
}
// Datei: 'N','V',schleife,namenslänge,name, dann je Frame: t (4 Byte), 4 Helligkeiten 0..100
bool playSlot(int s) {
  if (!fsOk || s < 0 || s >= SLOTS) return false;
  File f = LittleFS.open(slotPath(s), "r");
  if (!f) return false;
  uint8_t hdr[4];
  if (f.read(hdr, 4) != 4 || hdr[0] != 'N' || hdr[1] != 'V') { f.close(); return false; }
  slotLoop = hdr[2]; f.seek(4 + hdr[3]);
  size_t n = (f.size() - 4 - hdr[3]) / 8;
  if (n > 12000) n = 12000;
  slotFrames.clear(); slotFrames.reserve(n);
  for (size_t i = 0; i < n; i++) {
    uint8_t raw[8]; if (f.read(raw, 8) != 8) break;
    Frame fr; fr.t = raw[0] | (raw[1] << 8) | (raw[2] << 16) | ((uint32_t)raw[3] << 24);
    for (int k = 0; k < 4; k++) fr.lv[k] = min<uint8_t>(raw[4 + k], 100);
    slotFrames.push_back(fr);
  }
  f.close();
  if (slotFrames.empty()) return false;
  slotDur = slotFrames.back().t + 20;
  setMode(M_SLOT); slotPlaying = s;
  return true;
}
bool slotLevels(unsigned long t, int* o) {
  o[0] = o[1] = o[2] = o[3] = 0;
  if (slotFrames.empty()) return false;
  if (t >= slotDur) { if (!slotLoop) return false; t %= slotDur; }
  int lo = 0, hi = (int)slotFrames.size() - 1, f = -1;
  while (lo <= hi) { int m = (lo + hi) / 2; if (slotFrames[m].t <= t) { f = m; lo = m + 1; } else hi = m - 1; }
  if (f >= 0) for (int k = 0; k < 4; k++) o[k] = slotFrames[f].lv[k];
  return true;
}

// ---------- Befehle (nur in loop()) ----------
void handleCmd(const char* raw) {
  String v(raw);
  v.trim();
  if (v.length() < 1) return;
  char k = v.charAt(0);
  String rest = v.substring(1);
  int n = rest.toInt();
  switch (k) {
    case 'm': if (rest.length() && n >= 0 && n <= MODE_MAX && n != M_DIRECT) setMode((Mode)n); break;
    case 'h': bright = constrain(n, 0, 100); saveSettings(); break;
    case 't': blinkMs = constrain(n, 200, 700); saveSettings(); break;
    case 'f': fadeMs = constrain(n, 0, 400); saveSettings(); break;
    case 'a': autoOff = n == 1; saveSettings(); break;
    case 'A': accelFx = n == 1; saveSettings(); break;
    case 'B': brakeEn = n == 1; saveSettings(); break;
    case 'K': turnEn = n == 1; saveSettings(); break;
    case 'W': welcomeEn = n == 1; saveSettings(); break;
    case 'G': goodbyeEn = n == 1; saveSettings(); break;
    case 'w': welStyle = constrain(n, 0, 3); saveSettings(); if (connected) welcomeStart = millis(); break;
    case 'g': byeStyle = constrain(n, 0, 3); saveSettings(); break;
    case 'D': armed = n == 1; armedSince = millis(); if (!armed) alarmUntil = 0; logEv(armed ? "Alarm scharf" : "Alarm aus"); break;
    case 'C':
      if (mpuOk && (n == 1 || n == 2)) { calibStep = n; calibStart = millis(); calN = 0; calBest = 0; calAcc[0] = calAcc[1] = calAcc[2] = 0; }
      break;
    case 'F': if (n == 2) { crash = false; setMode(M_OFF); } else { crashEn = n == 1; if (!crashEn) crash = false; saveSettings(); } break;
    case 'H': heatLim = constrain(n, 0, 90); saveSettings(); break;
    case 'S': sleepMin = constrain(n, 0, 120); saveSettings(); lastMotion = millis(); break;
    case 'M': liveEn = n == 1; break;
    case 'E': streetLock = n == 1; saveSettings(); welcomeStart = goodbyeStart = 0;
      if (streetLock) setMode(M_OFF);
      logEv(streetLock ? "Strassen-Sperre an" : "Strassen-Sperre aus"); stateDirty = true; break;
    case 'I': diagEn = n == 1; break;
    case 'T': timerUntil = n > 0 ? millis() + (unsigned long)constrain(n, 1, 86400) * 1000UL : 0; break;
    case 'L': case 'J':
      if (streetLock) return;                   // Straßen-Sperre: keine Shows/Musik/Direktwerte
      if (rest.length() >= 4) {
        for (int i = 0; i < 4; i++) direct[i] = (uint8_t)lv9(rest[i]);
        directT = millis();
        if (mode != M_DIRECT) setMode(M_DIRECT);
        rawTest = k == 'J';
      }
      return;                                   // kein Status-Update nötig (sehr häufig)
    case 'c':
      if (rest.length() >= 4) { uint8_t m[4]; for (int i = 0; i < 4; i++) m[i] = rest[i] - '0'; if (validMap(m)) { memcpy(chMap, m, 4); saveSettings(); logEv("Kanäle " + rest.substring(0, 4)); } }
      break;
    case 'v':
      if (n > 20000 && n < 70000 && vbatRaw > 10) { vCal = constrain((n / 1000.0f) / vbatRaw, 0.7f, 1.3f); vbat = vbatRaw * vCal; saveSettings(); logEv("Akku abgeglichen"); }
      break;
    case 'k': {   // k<bremse>,<gas> – Schieberegler „Gas & Bremse“; ohne neue Nachricht nach 400 ms wieder aus
      int c = rest.indexOf(',');
      rcBrake = constrain(rest.toInt(), 0, 100);
      rcGas = c > 0 ? constrain(rest.substring(c + 1).toInt(), 0, 100) : 0;
      rcUntil = (rcBrake || rcGas) ? millis() + 400 : 0;
      break; }
    case 'X': patBuf = ""; break;
    case 'Y': if (patBuf.length() + rest.length() <= MAX_STEPS * 6) patBuf += rest; break;
    case 'Z': parsePattern(); savePattern(); if (stepCount) setMode(M_CUSTOM); break;
    case 'Q': if (!playSlot(n)) logEv("Platz " + String(n + 1) + " leer"); break;
    case 'b': bootMode = (n == -1 || (n >= 0 && n <= MODE_MAX && n != 16) || (n >= 100 && n < 100 + SLOTS)) ? n : -1; saveSettings(); break;
    case 'N': if (rest.length() == 6 && n >= 100000 && n <= 999999) { pinNow = n; prefs.begin("nova", false); prefs.putUInt("pin", pinNow); prefs.end(); applyPin(); logEv("PIN geändert"); } break;
    case 'P': if (n == 0) deleteBonds(); break;
    case 'R': if (n == 1) { logEv("Neustart"); delay(200); ESP.restart(); } break;
  }
  stateDirty = true;
}

// ---------- Firmware-Update / Speicherplatz (im Bluetooth-Task) ----------
void otaCmd(const String& rest) {
  if (rest == "E") {
    otaFinish = true;                            // Abschluss + Neustart macht loop()
  } else if (rest == "A") {
    if (otaActive) Update.abort();
    otaActive = false; otaCode = 4;
  } else {
    long sz = rest.toInt();
    if (otaActive) Update.abort();
    fileActive = false;
    otaSize = sz > 0 ? (size_t)sz : 0; otaDone = 0; otaFirst = true;
    otaActive = otaSize > 0 && Update.begin(otaSize);
    otaCode = otaActive ? 1 : 5;
  }
  stateDirty = true;
}
void fileCmd(const String& rest) {     // U<platz>,<bytes>,<schleife>,<name>   UE   UA   Ux<platz>
  if (rest == "E") { fileFinish = true; return; }
  if (rest == "A") { fileActive = false; fileCode = 3; stateDirty = true; return; }
  if (rest.startsWith("x")) { fileSlot = -(rest.substring(1).toInt() + 10); fileFinish = true; return; }   // Löschen in loop()
  int c1 = rest.indexOf(','), c2 = c1 < 0 ? -1 : rest.indexOf(',', c1 + 1), c3 = c2 < 0 ? -1 : rest.indexOf(',', c2 + 1);
  if (c1 < 0 || c2 < 0) return;
  int s = rest.substring(0, c1).toInt(); long sz = rest.substring(c1 + 1, c2).toInt();
  if (s < 0 || s >= SLOTS || sz <= 0 || sz > 96000 || sz % 8 || otaActive || fileActive) { fileCode = 3; stateDirty = true; return; }
  if (fileBuf) { free(fileBuf); fileBuf = nullptr; }
  fileBuf = (uint8_t*)malloc(sz);
  if (!fileBuf) { fileCode = 3; stateDirty = true; return; }
  fileSlot = s; fileSize = sz; fileDone = 0; fileLoop = rest.substring(c2 + 1, c3 < 0 ? rest.length() : c3).toInt() == 1;
  fileName = c3 < 0 ? String("") : rest.substring(c3 + 1, c3 + 25);
  fileActive = true; fileCode = 1; stateDirty = true;
}
void otaData(const uint8_t* d, size_t len) {
  if (fileActive) {
    if (!fileBuf || fileDone + len > fileSize) { fileActive = false; fileCode = 3; stateDirty = true; return; }
    memcpy(fileBuf + fileDone, d, len); fileDone += len; return;
  }
  if (!otaActive || !len) return;
  if (otaFirst) {                                // jede ESP32-Firmware beginnt mit 0xE9
    otaFirst = false;
    if (d[0] != 0xE9) { Update.abort(); otaActive = false; otaCode = 7; stateDirty = true; return; }
  }
  if (otaDone + len > otaSize || Update.write((uint8_t*)d, len) != len) {
    Update.abort(); otaActive = false; otaCode = 6; stateDirty = true; return;
  }
  otaDone += len;
}
void otaFinishNow() {
  otaFinish = false;
  if (!otaActive) { otaCode = 3; stateDirty = true; return; }
  if (otaDone != otaSize) { Update.abort(); otaActive = false; otaCode = 8; stateDirty = true; return; }
  if (Update.end(true)) {                        // prüft auch die Prüfsumme im Image
    otaActive = false; otaCode = 2;
    prefs.begin("nova", false); prefs.putBool("otaOk", true); prefs.end();
    Serial.println("Update ok – Neustart");
    delay(400); ESP.restart();
  } else { otaActive = false; otaCode = 3; stateDirty = true; logEv("Update fehlgeschlagen"); }
}
void fileFinishNow() {
  fileFinish = false;
  if (fileSlot <= -10) {                         // Löschen
    int s = -fileSlot - 10;
    if (fsOk && s >= 0 && s < SLOTS) LittleFS.remove(slotPath(s));
    if (slotPlaying == s) setMode(M_OFF);
    if (bootMode == 100 + s) { bootMode = -1; saveSettings(); }
    loadSlotNames(); fileSlot = -1; stateDirty = true; return;
  }
  bool ok = false;
  if (fileActive && fileDone == fileSize && fsOk && fileBuf) {
    File f = LittleFS.open(slotPath(fileSlot), "w");
    if (f) {
      uint8_t hdr[4] = {'N', 'V', (uint8_t)(fileLoop ? 1 : 0), (uint8_t)min((int)fileName.length(), 24)};
      ok = f.write(hdr, 4) == 4 && f.write((const uint8_t*)fileName.c_str(), hdr[3]) == hdr[3] && f.write(fileBuf, fileSize) == fileSize;
      f.close();
      if (!ok) LittleFS.remove(slotPath(fileSlot));
    }
  }
  fileActive = false; if (fileBuf) { free(fileBuf); fileBuf = nullptr; }
  fileCode = ok ? 2 : 3; loadSlotNames(); stateDirty = true;
  logEv(ok ? "Platz " + String(fileSlot + 1) + " gespeichert" : String("Platz speichern fehlgeschlagen"));
}

// Ein Befehl kommt an (Bluetooth-Task)
void onCmdWrite(const uint8_t* d, size_t len) {
  if (!d || !len) return;
  if (d[0] == 'O' || d[0] == 'U') {             // Übertragungs-Befehle sofort, damit keine Daten verloren gehen
    String r; for (size_t i = 1; i < len && i < CMD_LEN; i++) r += (char)d[i];
    r.trim(); if (d[0] == 'O') otaCmd(r); else fileCmd(r); return;
  }
  char buf[CMD_LEN];
  size_t n = min(len, (size_t)(CMD_LEN - 1));
  memcpy(buf, d, n); buf[n] = 0;
  if (cmdQ) xQueueSend(cmdQ, buf, 0);           // Warteschlange voll -> Befehl verwerfen
}

// ---------- Bluetooth ----------
#if NOVA_BLE4
static const BLEUUID SVC_U(SERVICE_UUID), CMD_U(CMD_UUID), STA_U(STATE_UUID), OTA_U(OTA_UUID);
BLEServer server;
BLECharacteristic stateChar;
void applyPin() { BLE.getSecurity().setStaticPassKey(pinNow); }

void setupBLE() {
  BLE.begin(BLE_NAME);
  BLE.setMTU(517);

  BLESecurity sec = BLE.getSecurity();
  sec.setStaticPassKey(pinNow);
  sec.setIOCapability(BLEIOCapability::DisplayOnly);
  sec.setAuthenticationMode(true, true, true);          // Kopplung merken, Schutz gegen Mithören, Secure Connections
  sec.onAuthenticationComplete([](const BLEConnInfo& c, bool ok) {
    if (ok) { authFails = 0; return; }
    authFails = authFails + 1;
    if (authFails >= MAX_FAILS) { lockUntil = millis() + LOCK_MS; authFails = 0; }
    server.disconnect(c.getHandle());
  });

  server = BLE.createServer();
  server.onConnect([](BLEServer& s, const BLEConnInfo& c) {
    if (lockUntil && (long)(millis() - lockUntil) < 0) { s.disconnect(c.getHandle()); return; }
    lockUntil = 0;
    wantConnect = true;
  });
  server.onDisconnect([](BLEServer&, const BLEConnInfo&, uint8_t) {
    if (otaActive) { Update.abort(); otaActive = false; otaCode = 4; }
    if (fileActive) { fileActive = false; fileCode = 3; }
    wantDisconnect = true;
  });
  server.advertiseOnDisconnect(true);

  BLEService svc = server.createService(SVC_U);
  BLECharacteristic cmd = svc.createCharacteristic(CMD_U, BLEProperty::Write | BLEProperty::WriteNR, BLEPermission::WriteAuthenticated);
  cmd.onWrite([](BLECharacteristic& c, const BLEConnInfo&) { size_t len = 0; const uint8_t* d = c.getValue(&len); onCmdWrite(d, len); });
  BLECharacteristic ota = svc.createCharacteristic(OTA_U, BLEProperty::Write, BLEPermission::WriteAuthenticated);
  ota.onWrite([](BLECharacteristic& c, const BLEConnInfo&) { size_t len = 0; const uint8_t* d = c.getValue(&len); otaData(d, len); });
  stateChar = svc.createCharacteristic(STA_U, BLEProperty::Read | BLEProperty::Notify, BLEPermission::ReadAuthenticated);
  stateChar.setValue(stateJson());
  server.start();

  BLEAdvertising adv = BLE.getAdvertising();
  adv.addServiceUUID(SVC_U);
  adv.setScanResponse(true);
  BLE.startAdvertising();
}
void publishState() { stateChar.setValue(stateJson()); if (connected) stateChar.notify(); }
void restartAdvertising() {}                    // macht advertiseOnDisconnect

#else   // ===== ESP32-Core 3.3.x =====
BLECharacteristic* stateChar = nullptr;
volatile bool restartAdv = false;
void applyPin() { BLESecurity::setPassKey(true, pinNow); }
class ServerCB : public BLEServerCallbacks {
  void onConnect(BLEServer*) override { wantConnect = true; }
  void onDisconnect(BLEServer*) override {
    if (otaActive) { Update.abort(); otaActive = false; otaCode = 4; }
    if (fileActive) { fileActive = false; fileCode = 3; }
    wantDisconnect = true; restartAdv = true;
  }
};
class CmdCB : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* c) override { onCmdWrite(c->getData(), c->getLength()); }
};
class OtaCB : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* c) override { otaData(c->getData(), c->getLength()); }
};
void setupBLE() {
  BLEDevice::init(BLE_NAME);
  BLEDevice::setMTU(517);
  BLESecurity* sec = new BLESecurity();
  sec->setPassKey(true, pinNow);
  sec->setCapability(ESP_IO_CAP_OUT);
  sec->setAuthenticationMode(true, true, true);
  BLEServer* srv = BLEDevice::createServer();
  srv->setCallbacks(new ServerCB());
  BLEService* svc = srv->createService(SERVICE_UUID);
  BLECharacteristic* cmd = svc->createCharacteristic(CMD_UUID,
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  cmd->setAccessPermissions(ESP_GATT_PERM_WRITE_ENC_MITM);
  cmd->setCallbacks(new CmdCB());
  BLECharacteristic* ota = svc->createCharacteristic(OTA_UUID, BLECharacteristic::PROPERTY_WRITE);
  ota->setAccessPermissions(ESP_GATT_PERM_WRITE_ENC_MITM);
  ota->setCallbacks(new OtaCB());
  stateChar = svc->createCharacteristic(STATE_UUID,
      BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
  stateChar->setAccessPermissions(ESP_GATT_PERM_READ_ENC_MITM);
  stateChar->addDescriptor(new BLE2902());
  stateChar->setValue(stateJson());
  svc->start();
  BLEAdvertising* adv = BLEDevice::getAdvertising();
  adv->addServiceUUID(SERVICE_UUID);
  adv->setScanResponse(true);
  BLEDevice::startAdvertising();
}
void publishState() { stateChar->setValue(stateJson()); if (connected) stateChar->notify(); }
void restartAdvertising() { if (restartAdv) { restartAdv = false; delay(200); BLEDevice::startAdvertising(); } }
#endif

// ---------- MPU6050 ----------
void mpuWrite(uint8_t r, uint8_t v) { Wire.beginTransmission(0x68); Wire.write(r); Wire.write(v); Wire.endTransmission(); }
void setupMPU() {
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.beginTransmission(0x68);
  mpuOk = Wire.endTransmission() == 0;
  if (!mpuOk) return;
  mpuWrite(0x6B, 0x00);   // aufwecken
  mpuWrite(0x1A, 0x03);   // Tiefpass 44 Hz
  mpuWrite(0x1B, 0x08);   // Gyro ±500 °/s
  mpuWrite(0x1C, 0x09);   // Beschl. ±4 g, Hochpass 5 Hz für Bewegungs-Interrupt
  mpuWrite(0x1F, 12);     // Bewegungs-Schwelle (~24 mg)
  mpuWrite(0x20, 3);      // Dauer 3 ms
  mpuWrite(0x37, 0x20);   // INT aktiv high, bleibt bis zum Lesen
  mpuWrite(0x38, 0x40);   // Bewegungs-Interrupt an
}
bool readMPU(float a[3], float g[3]) {
  Wire.beginTransmission(0x68); Wire.write(0x3B);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom(0x68, 14) != 14) return false;
  int16_t r[7];
  for (int i = 0; i < 7; i++) r[i] = (Wire.read() << 8) | Wire.read();
  for (int i = 0; i < 3; i++) { a[i] = r[i] / 8192.0f; g[i] = r[i + 4] / 65.5f; }
  float tc = r[3] / 340.0f + 36.53f;           // Datenblatt-Formel
  tempC = isnan(tempC) ? tc : tempC * 0.98f + tc * 0.02f;   // glätten
  return true;
}
float dot3(const float* x, const float* y) { return x[0]*y[0] + x[1]*y[1] + x[2]*y[2]; }
void norm3(float* x) { float l = sqrtf(dot3(x, x)); if (l > 1e-6f) for (int i = 0; i < 3; i++) x[i] /= l; }

void updateMPU() {
  static unsigned long last = 0;
  unsigned long now = millis();
  if (!mpuOk || now - last < 10) return;      // 100 Hz
  float dt = (now - last) / 1000.0f;
  last = now;
  if (dt > 0.1f) dt = 0.1f;                    // nach langen Pausen nicht springen
  float a[3], g[3];
  if (!readMPU(a, g)) return;
  memcpy(rawA, a, sizeof(rawA)); memcpy(rawG, g, sizeof(rawG));

  // Kalibrierung 1: still stehen -> Schwerkraft-Richtung
  if (calibStep == 1) {
    for (int i = 0; i < 3; i++) calAcc[i] += a[i];
    calN++;
    if (now - calibStart > 1500) {
      for (int i = 0; i < 3; i++) gv[i] = calAcc[i] / max(1, calN);
      norm3(gv); calibStep = 0; saveCalib(); stateDirty = true; logEv("Kalibrierung 1 fertig");
    }
    return;
  }
  float lin[3];
  float gdot = dot3(a, gv);
  for (int i = 0; i < 3; i++) lin[i] = a[i] - gdot * gv[i];   // waagerechter Anteil

  // Kalibrierung 2: nach vorne schieben -> stärkste waagerechte Beschleunigung = vorne
  if (calibStep == 2) {
    float m = sqrtf(dot3(lin, lin));
    if (m > calBest) { calBest = m; for (int i = 0; i < 3; i++) calBestV[i] = lin[i]; }
    if (now - calibStart > 3000) {
      if (calBest > 0.08f) { for (int i = 0; i < 3; i++) fw[i] = calBestV[i]; norm3(fw); fwOk = true; saveCalib(); logEv("Kalibrierung 2 fertig"); }
      else logEv("Kalibrierung 2: zu wenig geschoben");
      calibStep = 0; stateDirty = true;
    }
    return;
  }

  // Straßenqualität: Rütteln nach oben/unten (Hochpass auf die senkrechte Beschleunigung)
  vertLP = vertLP * 0.97f + gdot * 0.03f;
  rough = rough * 0.96f + fabsf(gdot - vertLP) * 0.04f;

  // Bremslicht
  if (brakeEn && fwOk) {
    float af = dot3(lin, fw);
    afFilt = afFilt * 0.8f + af * 0.2f;
    if (afFilt < -0.12f) { if (!brakeT) brakeT = now; relaxT = 0; if (!braking && now - brakeT > 80) { braking = true; stateDirty = true; } }
    else if (afFilt > -0.04f) { brakeT = 0; if (!relaxT) relaxT = now; if (braking && now - relaxT > 300) { braking = false; stateDirty = true; } }
  } else if (braking) { braking = false; stateDirty = true; }

  // Bewegung merken (für den Schlafmodus)
  float movA = sqrtf(dot3(lin, lin)), rotA = sqrtf(dot3(g, g));
  if (movA > 0.06f || rotA > 12) lastMotion = now;

  // Messwerte: Schräglage (Gyro + Schwerkraft), G-Kraft längs/quer
  for (int i = 0; i < 3; i++) aLP[i] = aLP[i] * 0.9f + a[i] * 0.1f;
  if (fwOk) {
    float sd[3] = {gv[1]*fw[2] - gv[2]*fw[1], gv[2]*fw[0] - gv[0]*fw[2], gv[0]*fw[1] - gv[1]*fw[0]};   // Seitenachse
    float accLean = atan2f(dot3(aLP, sd), dot3(aLP, gv)) * 57.2958f;
    float rollRate = dot3(g, fw);
    lean = 0.98f * (lean + rollRate * dt) + 0.02f * accLean;
    gFwd = gFwd * 0.85f + dot3(lin, fw) * 0.15f;
    gLat = gLat * 0.85f + dot3(lin, sd) * 0.15f;
  }

  // Sturzerkennung: Roller liegt länger als 1,5 s um mehr als 55° gekippt
  if (crashEn) {
    float c = dot3(aLP, gv) / max(0.3f, sqrtf(dot3(aLP, aLP)));
    float tilt = acosf(constrain(c, -1.0f, 1.0f)) * 57.2958f;
    if (tilt > 55) { uprightT = 0; if (!tiltT) tiltT = now; if (!crash && now - tiltT > 1500) { crash = true; setMode(M_HAZARD); logEv("Sturz erkannt"); } }
    else { tiltT = 0; if (crash && tilt < 25) { if (!uprightT) uprightT = now; } }
  }

  // Blinker nach Kurve aus
  float yaw = dot3(g, gv);   // Drehrate um die Hochachse
  if (turnEn && (mode == M_LEFT || mode == M_RIGHT)) {
    yawAngle += yaw * dt;
    if (fabsf(yawAngle) > 50) turned = true;
    if (turned) {
      if (fabsf(yaw) < 8) { if (!calmT) calmT = now; if (now - calmT > 800) setMode(M_OFF); }
      else calmT = 0;
    }
  }

  // Diebstahlalarm (scharf 10 s nach dem Einschalten)
  if (armed && now - armedSince > 10000 && now > alarmUntil) {
    float mov = sqrtf(dot3(lin, lin));
    float rot = sqrtf(dot3(g, g));
    static int hits = 0;
    hits = (mov > 0.08f || rot > 15) ? hits + 1 : max(0, hits - 1);
    if (hits > 4) { alarmUntil = now + 30000; hits = 0; stateDirty = true; logEv("Alarm ausgelöst"); }
  }
}

// ---------- Licht ----------
// Begrüßung: 0 Lauflicht, 1 Doppelblitz, 2 Aufblenden, 3 Knight Rider
bool welcomeLevels(unsigned long g, int* o) {
  o[0] = o[1] = o[2] = o[3] = 0;
  switch (welStyle) {
    case 1: if (g >= 1000) return false; { int v = (g < 150 || (g >= 300 && g < 450)) ? 100 : 0; o[0] = o[1] = o[2] = o[3] = v; } break;
    case 2: if (g >= 1600) return false; { int v = g < 800 ? g * 100 / 800 : (1600 - g) * 100 / 800; o[0] = o[1] = o[2] = o[3] = v; } break;
    case 3: if (g >= 1800) return false; fxLevels(M_KITT, g, 300, o); break;
    default: if (g >= 1600) return false; { int s = (g / 100) % 4; o[0] = s == 0 ? 100 : 0; o[1] = s == 1 ? 100 : 0; o[3] = s == 2 ? 100 : 0; o[2] = s == 3 ? 100 : 0; } break;
  }
  return true;
}
// Abschied: 0 Ausblenden, 1 Lauflicht rückwärts, 2 Doppelblinken, 3 Knight Rider, das ausblendet
bool goodbyeLevels(unsigned long g, int* o) {
  o[0] = o[1] = o[2] = o[3] = 0;
  switch (byeStyle) {
    case 1: if (g >= 1600) return false; { int s = 3 - (int)((g / 100) % 4); o[0] = s == 0 ? 100 : 0; o[1] = s == 1 ? 100 : 0; o[3] = s == 2 ? 100 : 0; o[2] = s == 3 ? 100 : 0; } break;
    case 2: if (g >= 900) return false; { int v = (g < 150 || (g >= 300 && g < 450)) ? 100 : 0; o[0] = o[1] = o[2] = o[3] = v; } break;
    case 3: if (g >= 1800) return false; fxLevels(M_KITT, g, 300, o); { int f = 100 - (int)(g * 100 / 1800); for (int i = 0; i < 4; i++) o[i] = o[i] * f / 100; } break;
    default: if (g >= 1800) return false; { int v = (int)(100.0f * (1.0f - g / 1800.0f)); o[0] = o[1] = o[2] = o[3] = v; } break;
  }
  return true;
}
bool isFlash(Mode m) { return m == M_STROBE || m == M_POLICE || m == M_DIRECT || m == M_SPARKLE || m == M_STORM || m == M_SLOT; }

void updateLights() {
  static unsigned long lastT = 0;
  unsigned long now = millis();
  float dt = lastT ? (float)(now - lastT) : 0.0f; lastT = now;
  if (autoOff && (mode == M_LEFT || mode == M_RIGHT) && now - modeSince > 20000) setMode(M_OFF);
  if (timerUntil && (long)(now - timerUntil) >= 0) { timerUntil = 0; setMode(M_OFF); logEv("Timer abgelaufen"); }

  unsigned long t = now - modeSince;
  int lv[4] = {0, 0, 0, 0};
  if (mode == M_DIRECT) {
    if (now - directT > 2000) setMode(M_OFF);
    for (int i = 0; i < 4; i++) lv[i] = direct[i];
  } else if (mode == M_SLOT) {
    if (!slotLevels(t, lv)) setMode(M_OFF);
  } else if (!fxLevels(mode, t, blinkMs, lv)) {
    setMode(M_OFF);
  }

  // Licht reagiert aufs Gas (vorne), wenn die Lichter dauerhaft an sind
  if (accelFx && fwOk && (mode == M_ALLON || mode == M_FRONT)) {
    int v = 35 + (int)(constrain(gFwd / 0.3f, 0.0f, 1.0f) * 65); lv[0] = lv[1] = v;
  }
  // Fernsteuerung: Gas hellt vorne auf (wenn vorne an ist), Bremse schaltet das Bremslicht stufenlos
  if (millis() < rcUntil) {
    if (rcGas && (mode == M_ALLON || mode == M_FRONT)) { int v = 35 + rcGas * 65 / 100; lv[0] = max(lv[0], v); lv[1] = max(lv[1], v); }
    if (rcBrake) {
      bool lb = mode == M_LEFT || mode == M_HAZARD, rb = mode == M_RIGHT || mode == M_HAZARD;
      int v = 25 + rcBrake * 75 / 100;
      if (!lb) lv[2] = max(lv[2], v);
      if (!rb) lv[3] = max(lv[3], v);
    }
  }
  // Bremslicht: hinten voll, außer die Seite blinkt gerade
  if (braking) {
    bool lb = mode == M_LEFT || mode == M_HAZARD, rb = mode == M_RIGHT || mode == M_HAZARD;
    if (!lb) lv[2] = 100;
    if (!rb) lv[3] = 100;
  }
  if (streetLock) welcomeStart = 0;
  if (welcomeStart) { int w[4]; if (welcomeLevels(now - welcomeStart, w)) memcpy(lv, w, sizeof(lv)); else welcomeStart = 0; }
  if (goodbyeStart && streetLock) { goodbyeStart = 0; setMode(M_OFF); }
  if (goodbyeStart) { int g[4]; if (goodbyeLevels(now - goodbyeStart, g)) memcpy(lv, g, sizeof(lv)); else { goodbyeStart = 0; setMode(M_OFF); } }
  if (now < alarmUntil) { int o = (now % 300) < 150 ? 100 : 0; lv[0] = lv[1] = lv[2] = lv[3] = o; }

  // weich ein- und ausblenden
  float tau = fadeMs / 3.0f; if (isFlash(mode) || now < alarmUntil) tau /= 4.0f;
  float a = (tau < 1 || dt <= 0) ? 1.0f : 1.0f - expf(-dt / tau);
  int br = hot ? min(bright, 40) : bright;   // Wärmeschutz: gedimmt
  for (int i = 0; i < 4; i++) {
    float target = constrain(lv[i], 0, 100);
    float aa = target < outCur[i] ? a * 0.8f : a;      // ausblenden etwas weicher
    outCur[i] += (target - outCur[i]) * aa;
    if (fabsf(target - outCur[i]) < 0.3f) outCur[i] = target;
    float p = outCur[i] / 100.0f * br / 100.0f;
    int duty = (int)(powf(p, 1.8f) * ((1 << PWM_BITS) - 1) + 0.5f);   // Helligkeitskurve fürs Auge
    if (streetLock) { duty = 0; outCur[i] = 0; }      // Straßen-Sperre: Ausgänge hart aus, egal was sonst läuft
    int pin = rawTest ? PINS[i] : PINS[chMap[i]];
    ledcWrite(pin, duty);
  }
}

void readBattery() {
  static unsigned long last = 0;
  if (millis() - last < 1000) return;
  last = millis();
  float v = analogReadMilliVolts(PIN_VBAT) / 1000.0f * VBAT_DIV;
  vbatRaw = (vbatRaw == 0) ? v : vbatRaw * 0.7f + v * 0.3f;
  vbat = vbatRaw * vCal;
  static float sent = 0, sentT = -100;
  if (fabsf(vbat - sent) >= 0.1f) { sent = vbat; stateDirty = true; }
  if (!isnan(tempC) && fabsf(tempC - sentT) >= 0.5f) { sentT = tempC; stateDirty = true; }
  // Wärmeschutz mit 3 °C Hysterese
  if (heatLim > 0 && !isnan(tempC)) {
    if (!hot && tempC >= heatLim) { hot = true; stateDirty = true; logEv("Wärmeschutz an"); }
    else if (hot && tempC < heatLim - 3) { hot = false; stateDirty = true; }
  } else if (hot) { hot = false; stateDirty = true; }
}

// ---------- Schlafmodus ----------
void goSleep() {
  for (int p : PINS) ledcWrite(p, 0);
  digitalWrite(PIN_PWR12, LOW);                 // 12-V-Wandler aus
  prefs.begin("nova", false); prefs.putBool("armSlp", armed); prefs.end();
  Wire.beginTransmission(0x68); Wire.write(0x3A); Wire.endTransmission(false);
  Wire.requestFrom(0x68, 1); Wire.read();       // Interrupt zurücksetzen
  esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_INT, 1);
  Serial.println("Schlafmodus");
  delay(50);
  esp_deep_sleep_start();
}
void checkSleep() {
  if (!sleepMin || !mpuOk || connected || otaActive || fileActive || timerUntil) return;
  unsigned long now = millis();
  if (now < alarmUntil || crash) return;
  if (mode != M_OFF && mode != M_DIRECT) { lastMotion = max(lastMotion, modeSince); }
  if (mode != M_OFF) return;
  if (now - lastMotion > (unsigned long)sleepMin * 60000UL) goSleep();
}

void startBoot() {
  if (bootMode >= 100) playSlot(bootMode - 100);
  else if (bootMode >= 0 && bootMode <= MODE_MAX && bootMode != 16) setMode((Mode)bootMode);
}

// ---------- Setup / Loop ----------
void setup() {
  Serial.begin(115200);
  for (int p : PINS) { ledcAttach(p, PWM_HZ, PWM_BITS); ledcWrite(p, 0); }
  pinMode(PIN_PWR12, OUTPUT); digitalWrite(PIN_PWR12, HIGH);   // Lichter-Strom an
  pinMode(PIN_INT, INPUT_PULLDOWN);
  bool wokeByMotion = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0;
  analogSetPinAttenuation(PIN_VBAT, ADC_11db);
  cmdQ = xQueueCreate(48, CMD_LEN);
  loadAll();
  uint32_t oldPin = pinNow;
  choosePin();
  fsOk = LittleFS.begin(true);
  loadSlotNames();
  setupMPU();
  setupBLE();
  if (oldPin && oldPin != pinNow) deleteBonds();          // neue PIN aus dem Sketch -> alte Kopplungen weg
  {
    static const char* const rs[] = {"?", "Einschalten", "extern", "Software", "Absturz", "Interrupt-Watchdog", "Task-Watchdog", "Watchdog", "Schlaf", "Spannungseinbruch", "SDIO"};
    int rr = (int)esp_reset_reason();
    logEv(String("Start: ") + (rr >= 0 && rr <= 10 ? rs[rr] : "?"));
  }
  prefs.begin("nova", false); if (prefs.getBool("otaOk", false)) { prefs.putBool("otaOk", false); logEv("Update auf " FW_VERSION " ok"); } prefs.end();
  Serial.printf("NOVA %s bereit, MPU6050: %s, Speicher: %s\n", FW_VERSION, mpuOk ? "ja" : "nein", fsOk ? "ok" : "fehlt");
  lastMotion = millis();
  prefs.begin("nova", false); prefs.putBool("armSlp", false); prefs.end();
  if (wokeByMotion && armed) { alarmUntil = millis() + 30000; armedSince = 0; logEv("Alarm nach Aufwachen"); return; }
  if (wokeByMotion) return;                     // leise aufwachen, kein Lichttest
  if (streetLock) return;                       // Straßen-Sperre: kein Lichttest, keine Startanimation
  for (int p : PINS) ledcWrite(p, (1 << PWM_BITS) - 1);
  delay(400);
  for (int p : PINS) ledcWrite(p, 0);
  startBoot();
}

void loop() {
  // Verbindungs-Ereignisse aus dem Bluetooth-Task
  if (wantConnect) {
    wantConnect = false; connected = true; stateDirty = true; goodbyeStart = 0; lastMotion = millis();
    if (welcomeEn) welcomeStart = millis();
  }
  if (wantDisconnect) {
    wantDisconnect = false; connected = false; liveEn = false; diagEn = false;
    if (mode == M_DIRECT) setMode(M_OFF);
    goodbyeStart = goodbyeEn ? millis() : 0;
  }
  if (authFails == 0 && lockUntil && (long)(millis() - lockUntil) >= 0) lockUntil = 0;
  // Befehle abarbeiten
  char buf[CMD_LEN];
  for (int i = 0; i < 16 && cmdQ && xQueueReceive(cmdQ, buf, 0) == pdTRUE; i++) handleCmd(buf);
  if (otaFinish) otaFinishNow();
  if (fileFinish) fileFinishNow();

  updateMPU();
  updateLights();
  readBattery();
  checkSleep();
  if (crash && uprightT && millis() - uprightT > 3000) { crash = false; uprightT = 0; setMode(M_OFF); }
  if ((liveEn || diagEn) && connected && millis() - liveT > 200) { liveT = millis(); stateDirty = true; }
  if (otaActive || fileActive || timerUntil) { static unsigned long otaT = 0; if (millis() - otaT > 1000) { otaT = millis(); stateDirty = true; } }

  restartAdvertising();

  static unsigned long lastNotify = 0;
  if (stateDirty && millis() - lastNotify > 60) {
    stateDirty = false; lastNotify = millis();
    publishState();
  }
  delay(2);
}

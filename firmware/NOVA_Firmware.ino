/*
  NOVA – Licht-Steuerung für den Joyor S5   (Firmware v3.1)
  Board: ESP32 DevKit (Arduino-IDE, ESP32-Core 4.x – 3.3.x geht auch)

  ===== VOR DEM HOCHLADEN =====
  1. Unten bei NOVA_PIN deine eigene 6-stellige PIN eintragen (nicht 123456 / 000000).
     Ohne PIN kann sich jeder in Bluetooth-Reichweite verbinden, den Diebstahlalarm
     ausschalten oder fremde Firmware aufspielen. Mit PIN fragt das iPhone beim
     ersten Verbinden einmal danach und merkt sich die Kopplung.
  2. Werkzeuge -> Partition Scheme -> "Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS)"
  3. Neue .bin für das Update per App: Sketch -> Kompilierte Binärdatei exportieren

  PIN geändert oder iPhone verbindet nicht mehr („Peer removed pairing information“)?
  Am iPhone: Einstellungen -> Bluetooth -> JoyorS5-Licht -> (i) -> „Dieses Gerät ignorieren“,
  dann neu verbinden. Eine neue PIN löscht beim Start automatisch alle alten Kopplungen.

  Hardware:
    Lichter (je MOSFET, low-side): VL=25, VR=26, HL=27, HR=13
    Akku-Messung: 48 V -> 100 kΩ -> GPIO 34 -> 5,1 kΩ -> GND
    12-V-Wandler an/aus: GPIO 4
    MPU6050 (optional): VCC=3,3 V, GND, SDA=21, SCL=22, INT=33 (Aufwecken aus dem Schlafmodus)

  Befehle (Text, max. 31 Zeichen, an CMD-Characteristic – nur nach Kopplung mit PIN):
    m0..m15  Modus (0 aus, 1 links, 2 rechts, 3 warn, 4 lauflicht, 5 wechsel,
             6 strobo, 7 atmen, 8 alle, 9 vorne, 10 hinten, 11 polizei, 12 sos,
             13 startsequenz, 14 finden, 15 eigener effekt)
    h0..100  Helligkeit      t200..700 Tempo      a0/a1 Blinker 20 s aus
    B0/B1 Bremslicht   K0/K1 Blinker-Aus nach Kurve   D0/D1 Diebstahlalarm
    W0/W1 Begrüßung    G0/G1 Abschied
    C1 Kalibrieren (Roller steht still)   C2 Kalibrieren (Roller nach vorne schieben)
    X  eigenen Effekt neu   Y<daten> anhängen   Z speichern + abspielen
       Daten je Schritt 6 Zeichen: 4x Helligkeit '0'-'9' (VL VR HL HR) + Dauer (2 Zeichen Basis 36, x10 ms)
    O<bytes> Firmware-Update starten, Daten an OTA-Characteristic, OE beenden, OA abbrechen
    F0/F1 Sturzerkennung, F2 Sturz quittieren
    H<°C> Wärmeschutz-Grenze (0 = aus)       S<min> Schlafmodus nach x Minuten (0 = aus)
    M0/M1 Live-Messwerte (Schräglage, G-Kraft)
    L<4 Ziffern> Lichter direkt setzen (Musik-Modus), z.B. L9050
    P0 alle Kopplungen löschen (danach am iPhone „Dieses Gerät ignorieren“)
*/

// ================== DEINE PIN ==================
#ifndef NOVA_PIN
#define NOVA_PIN 0          // <- hier deine 6-stellige PIN eintragen, z.B. 482915
#endif
static_assert(NOVA_PIN >= 100000 && NOVA_PIN <= 999999, "Bitte oben bei NOVA_PIN eine eigene 6-stellige PIN eintragen.");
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
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#define FW_VERSION "3.1"

// ================== EINSTELLUNGEN ==================
const char* BLE_NAME = "JoyorS5-Licht";
const int PIN_FL = 25, PIN_FR = 26, PIN_RL = 27, PIN_RR = 13;
const int PIN_VBAT = 34;
const float VBAT_DIV = (100.0f + 5.1f) / 5.1f;   // 100 kΩ oben, 5,1 kΩ unten
const float VBAT_CAL = 1.00f;      // echte Spannung / angezeigte Spannung
const int PIN_SDA = 21, PIN_SCL = 22;
const int PIN_PWR12 = 4;          // schaltet den 12-V-Wandler ein
const int PIN_INT = 33;           // MPU6050 INT -> weckt den ESP32 auf
const int MAX_FAILS = 5;          // falsche PIN-Versuche, danach Sperre
const unsigned long LOCK_MS = 10UL * 60UL * 1000UL;   // 10 min gesperrt
// ===================================================

#define SERVICE_UUID "7a1e0001-4b2a-4c3d-9e5f-1a2b3c4d5e6f"
#define CMD_UUID     "7a1e0002-4b2a-4c3d-9e5f-1a2b3c4d5e6f"
#define STATE_UUID   "7a1e0003-4b2a-4c3d-9e5f-1a2b3c4d5e6f"
#define OTA_UUID     "7a1e0004-4b2a-4c3d-9e5f-1a2b3c4d5e6f"

enum Mode {
  M_OFF = 0, M_LEFT, M_RIGHT, M_HAZARD, M_CHASE, M_ALT, M_STROBE, M_BREATHE,
  M_ALLON, M_FRONT, M_REAR, M_POLICE, M_SOS, M_START, M_FIND, M_CUSTOM, M_DIRECT
};
const int MODE_MAX = 15;

Mode mode = M_OFF;
unsigned long modeSince = 0;

// Einstellungen (gespeichert)
int  blinkMs = 380, bright = 100;
bool autoOff = true, brakeEn = true, turnEn = true, welcomeEn = true, goodbyeEn = true;
bool armed = false;
bool crashEn = true;
int  heatLim = 65;        // °C, 0 = aus
int  sleepMin = 10;       // Minuten, 0 = aus
bool liveEn = false;      // Live-Messwerte senden

// Laufzeit
volatile bool connected = false;
volatile bool stateDirty = true;
float vbat = 0;
unsigned long welcomeUntil = 0, goodbyeStart = 0, alarmUntil = 0, armedSince = 0;
bool braking = false;
bool crash = false, hot = false;
unsigned long tiltT = 0, uprightT = 0, lastMotion = 0, directT = 0, liveT = 0;
uint8_t direct[4] = {0, 0, 0, 0};
float lean = 0, gFwd = 0, gLat = 0, aLP[3] = {0, 0, 1};
Preferences prefs;

// Befehle kommen im Bluetooth-Task an und werden erst in loop() ausgeführt,
// damit sich die beiden Tasks nicht gegenseitig die Daten zerschießen.
const int CMD_LEN = 32;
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

// OTA (läuft komplett im Bluetooth-Task, loop() fasst nur die Meldung an)
volatile bool otaActive = false, otaFirst = false, otaFinish = false;
volatile size_t otaSize = 0, otaDone = 0;
volatile int otaCode = 0;   // 0 –, 1 läuft, 2 ok, 3 fehler, 4 abgebrochen, 5 kein platz, 6 schreibfehler, 7 keine esp32-datei, 8 unvollständig
const char* const OTA_TXT[] = {"", "läuft", "ok", "fehler", "abgebrochen", "kein platz", "schreibfehler", "keine esp32-datei", "unvollständig"};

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
  prefs.putInt("blink", blinkMs); prefs.putInt("bright", bright);
  prefs.putBool("auto", autoOff); prefs.putBool("brake", brakeEn); prefs.putBool("turn", turnEn);
  prefs.putBool("wel", welcomeEn); prefs.putBool("bye", goodbyeEn);
  prefs.putBool("crash", crashEn); prefs.putInt("heat", heatLim); prefs.putInt("sleep", sleepMin);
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
void loadAll() {
  prefs.begin("nova", true);
  blinkMs = prefs.getInt("blink", blinkMs); bright = prefs.getInt("bright", bright);
  autoOff = prefs.getBool("auto", autoOff); brakeEn = prefs.getBool("brake", brakeEn);
  turnEn = prefs.getBool("turn", turnEn); welcomeEn = prefs.getBool("wel", welcomeEn);
  goodbyeEn = prefs.getBool("bye", goodbyeEn);
  crashEn = prefs.getBool("crash", crashEn); heatLim = prefs.getInt("heat", heatLim);
  sleepMin = prefs.getInt("sleep", sleepMin); armed = prefs.getBool("armSlp", false);
  stepCount = constrain(prefs.getInt("pn", 0), 0, MAX_STEPS);
  if (stepCount && prefs.getBytes("pat", steps, sizeof(Step) * stepCount) != sizeof(Step) * stepCount) stepCount = 0;
  if (prefs.isKey("gv")) prefs.getBytes("gv", gv, sizeof(gv));
  if (prefs.isKey("fw")) prefs.getBytes("fw", fw, sizeof(fw));
  fwOk = prefs.getBool("fwok", false);
  prefs.end();
  // kaputte oder alte Werte abfangen (z.B. Tempo 0 -> Division durch null)
  blinkMs = constrain(blinkMs, 200, 700); bright = constrain(bright, 0, 100);
  heatLim = constrain(heatLim, 0, 90); sleepMin = constrain(sleepMin, 0, 120);
  for (int i = 0; i < stepCount; i++) { steps[i].ms = constrain(steps[i].ms, 20, 12950); for (int k = 0; k < 4; k++) steps[i].lv[k] = min<uint8_t>(steps[i].lv[k], 100); }
}

void setMode(Mode m) {
  mode = m; modeSince = millis();
  yawAngle = 0; turned = false;
  stateDirty = true;
}

String b(bool v) { return v ? "true" : "false"; }
String stateJson() {
  int oc = otaCode;
  return "{\"mode\":" + String((int)mode) + ",\"bright\":" + String(bright) +
         ",\"tempo\":" + String(blinkMs) + ",\"auto\":" + b(autoOff) +
         ",\"v\":" + String(vbat, 1) + ",\"fw\":\"" FW_VERSION "\"" +
         ",\"mpu\":" + b(mpuOk) + ",\"cal\":" + b(fwOk) + ",\"calStep\":" + String(calibStep) +
         ",\"brakeEn\":" + b(brakeEn) + ",\"turnEn\":" + b(turnEn) +
         ",\"armed\":" + b(armed) + ",\"alarm\":" + b(millis() < alarmUntil) +
         ",\"welcome\":" + b(welcomeEn) + ",\"goodbye\":" + b(goodbyeEn) +
         ",\"braking\":" + b(braking) +
         ",\"crashEn\":" + b(crashEn) + ",\"crash\":" + b(crash) + ",\"heatLim\":" + String(heatLim) +
         ",\"hot\":" + b(hot) + ",\"sleepMin\":" + String(sleepMin) + ",\"live\":" + b(liveEn) +
         ",\"lean\":" + String(lean, 1) + ",\"gF\":" + String(gFwd, 2) + ",\"gL\":" + String(gLat, 2) +
         ",\"temp\":" + (isnan(tempC) ? String("null") : String(tempC, 1)) +
         ",\"ota\":\"" + String(OTA_TXT[constrain(oc, 0, 8)]) + "\"" +
         ",\"otaP\":" + String(otaSize ? (int)(otaDone * 100 / otaSize) : 0) + ",\"sec\":true}";
}

// ---------- Eigener Effekt ----------
int b36(char c) { return (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'z') ? c - 'a' + 10 : 0; }
int lv9(char c) { return (c >= '0' && c <= '9') ? (c - '0') * 100 / 9 : 0; }
void parsePattern() {
  stepCount = 0;
  for (int i = 0; i + 6 <= (int)patBuf.length() && stepCount < MAX_STEPS; i += 6) {
    Step& s = steps[stepCount++];
    for (int k = 0; k < 4; k++) s.lv[k] = (uint8_t)lv9(patBuf[i + k]);
    s.ms = constrain((b36(patBuf[i + 4]) * 36 + b36(patBuf[i + 5])) * 10, 20, 12950);
  }
}

// ---------- Kopplungen ----------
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
  Serial.println("Alle Kopplungen gelöscht");
}
// Neue PIN -> alte Kopplungen sind wertlos und werden gelöscht
void checkPinChanged() {
  prefs.begin("nova", true);
  uint32_t old = prefs.getUInt("pinH", 0);
  prefs.end();
  uint32_t h = (uint32_t)NOVA_PIN * 2654435761u ^ 0x5a17c0deu;   // nur ein Fingerabdruck, nicht die PIN
  if (old != h) {
    if (old != 0) deleteBonds();
    prefs.begin("nova", false); prefs.putUInt("pinH", h); prefs.end();
  }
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
    case 'm': if (rest.length() && n >= 0 && n <= MODE_MAX) setMode((Mode)n); break;
    case 'h': bright = constrain(n, 0, 100); saveSettings(); break;
    case 't': blinkMs = constrain(n, 200, 700); saveSettings(); break;
    case 'a': autoOff = n == 1; saveSettings(); break;
    case 'B': brakeEn = n == 1; saveSettings(); break;
    case 'K': turnEn = n == 1; saveSettings(); break;
    case 'W': welcomeEn = n == 1; saveSettings(); break;
    case 'G': goodbyeEn = n == 1; saveSettings(); break;
    case 'D': armed = n == 1; armedSince = millis(); if (!armed) alarmUntil = 0; break;
    case 'C':
      if (mpuOk && (n == 1 || n == 2)) { calibStep = n; calibStart = millis(); calN = 0; calBest = 0;
                   calAcc[0] = calAcc[1] = calAcc[2] = 0; }
      break;
    case 'F': if (n == 2) { crash = false; setMode(M_OFF); } else { crashEn = n == 1; if (!crashEn) crash = false; saveSettings(); } break;
    case 'H': heatLim = constrain(n, 0, 90); saveSettings(); break;
    case 'S': sleepMin = constrain(n, 0, 120); saveSettings(); lastMotion = millis(); break;
    case 'M': liveEn = n == 1; break;
    case 'L':
      if (rest.length() >= 4) {
        for (int i = 0; i < 4; i++) direct[i] = (uint8_t)lv9(rest[i]);
        directT = millis();
        if (mode != M_DIRECT) setMode(M_DIRECT);
      }
      return;                                   // kein Status-Update nötig (sehr häufig)
    case 'X': patBuf = ""; break;
    case 'Y': if (patBuf.length() + rest.length() <= MAX_STEPS * 6) patBuf += rest; break;
    case 'Z': parsePattern(); savePattern(); if (stepCount) setMode(M_CUSTOM); break;
    case 'P': if (n == 0) deleteBonds(); break;
  }
  stateDirty = true;
}

// ---------- Firmware-Update (im Bluetooth-Task) ----------
void otaCmd(const String& rest) {
  if (rest == "E") {
    otaFinish = true;                            // Abschluss + Neustart macht loop()
  } else if (rest == "A") {
    if (otaActive) Update.abort();
    otaActive = false; otaCode = 4;
  } else {
    long sz = rest.toInt();
    if (otaActive) Update.abort();
    otaSize = sz > 0 ? (size_t)sz : 0; otaDone = 0; otaFirst = true;
    otaActive = otaSize > 0 && Update.begin(otaSize);
    otaCode = otaActive ? 1 : 5;
  }
  stateDirty = true;
}
void otaData(const uint8_t* d, size_t len) {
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
    Serial.println("Update ok – Neustart");
    delay(400); ESP.restart();
  } else { otaActive = false; otaCode = 3; stateDirty = true; }
}

// Ein Befehl kommt an (Bluetooth-Task)
void onCmdWrite(const uint8_t* d, size_t len) {
  if (!d || !len) return;
  if (d[0] == 'O') {                             // Update-Befehle sofort, damit keine Daten verloren gehen
    String r; for (size_t i = 1; i < len && i < CMD_LEN; i++) r += (char)d[i];
    r.trim(); otaCmd(r); return;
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

void setupBLE() {
  BLE.begin(BLE_NAME);
  BLE.setMTU(517);

  BLESecurity sec = BLE.getSecurity();
  sec.setStaticPassKey(NOVA_PIN);
  sec.setIOCapability(BLEIOCapability::DisplayOnly);
  sec.setAuthenticationMode(true, true, true);          // Kopplung merken, Schutz gegen Mithören, Secure Connections
  sec.onAuthenticationComplete([](const BLEConnInfo& c, bool ok) {
    if (ok) { authFails = 0; return; }
    authFails = authFails + 1;
    if (authFails >= MAX_FAILS) { lockUntil = millis() + LOCK_MS; authFails = 0; Serial.println("Zu viele falsche PINs – 10 min gesperrt"); }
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
class ServerCB : public BLEServerCallbacks {
  void onConnect(BLEServer*) override { wantConnect = true; }
  void onDisconnect(BLEServer*) override {
    if (otaActive) { Update.abort(); otaActive = false; otaCode = 4; }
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
  sec->setPassKey(true, NOVA_PIN);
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

  // Kalibrierung 1: still stehen -> Schwerkraft-Richtung
  if (calibStep == 1) {
    for (int i = 0; i < 3; i++) calAcc[i] += a[i];
    calN++;
    if (now - calibStart > 1500) {
      for (int i = 0; i < 3; i++) gv[i] = calAcc[i] / max(1, calN);
      norm3(gv); calibStep = 0; saveCalib(); stateDirty = true;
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
      if (calBest > 0.08f) { for (int i = 0; i < 3; i++) fw[i] = calBestV[i]; norm3(fw); fwOk = true; saveCalib(); }
      calibStep = 0; stateDirty = true;
    }
    return;
  }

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
    if (tilt > 55) { uprightT = 0; if (!tiltT) tiltT = now; if (!crash && now - tiltT > 1500) { crash = true; setMode(M_HAZARD); } }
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
    if (hits > 4) { alarmUntil = now + 30000; hits = 0; stateDirty = true; }
  }
}

// ---------- Licht ----------
void writePct(int pin, int pct) {
  int br = hot ? min(bright, 40) : bright;   // Wärmeschutz: gedimmt
  pct = constrain(pct, 0, 100) * br / 100;
  ledcWrite(pin, (pct * 255) / 100);
}

void updateLights() {
  unsigned long now = millis();
  if (autoOff && (mode == M_LEFT || mode == M_RIGHT) && now - modeSince > 20000) setMode(M_OFF);

  unsigned long t = now - modeSince;
  bool phase = (t / blinkMs) % 2 == 0;
  int fl = 0, fr = 0, rl = 0, rr = 0;

  switch (mode) {
    case M_LEFT:   fl = rl = phase ? 100 : 0; break;
    case M_RIGHT:  fr = rr = phase ? 100 : 0; break;
    case M_HAZARD: fl = fr = rl = rr = phase ? 100 : 0; break;
    case M_CHASE: {
      int s = (t / max(blinkMs / 2, 50)) % 4;
      fl = s == 0 ? 100 : 0; fr = s == 1 ? 100 : 0; rr = s == 2 ? 100 : 0; rl = s == 3 ? 100 : 0;
      break;
    }
    case M_ALT: fl = rl = phase ? 100 : 0; fr = rr = phase ? 0 : 100; break;
    case M_STROBE: { unsigned long c = t % 700; int o = (c < 360 && (c % 120) < 40) ? 100 : 0; fl = fr = rl = rr = o; break; }
    case M_BREATHE: {
      float x = (float)(t % (blinkMs * 6)) / (blinkMs * 6);
      fl = fr = rl = rr = (int)((1.0f - cosf(x * 2.0f * PI)) * 50.0f);
      break;
    }
    case M_ALLON: fl = fr = rl = rr = 100; break;
    case M_FRONT: fl = fr = 100; break;
    case M_REAR:  rl = rr = 100; break;
    case M_POLICE: {
      unsigned long c = t % 600;
      int l = (c < 300 && (c % 100) < 50) ? 100 : 0, r = (c >= 300 && ((c - 300) % 100) < 50) ? 100 : 0;
      fl = rl = l; fr = rr = r;
      break;
    }
    case M_SOS: {
      static const uint8_t seq[] = {1,1,1,1,1,3, 3,1,3,1,3,3, 1,1,1,1,1,7};
      unsigned long total = 0; for (uint8_t d : seq) total += d * 150UL;
      unsigned long c = t % total, acc = 0; int o = 0;
      for (int i = 0; i < (int)sizeof(seq); i++) { acc += seq[i] * 150UL; if (c < acc) { o = (i % 2 == 0) ? 100 : 0; break; } }
      fl = fr = rl = rr = o;
      break;
    }
    case M_START:
      if (t < 2800) { int s = t / 700; rl = 100; rr = s >= 1 ? 100 : 0; fl = s >= 2 ? 100 : 0; fr = s >= 3 ? 100 : 0; }
      else if (t < 3400) {}
      else if (t < 4600) { int o = ((t - 3400) % 200) < 100 ? 100 : 0; fl = fr = rl = rr = o; }
      else setMode(M_OFF);
      break;
    case M_FIND:
      if (t < 3000) { int o = (t % 500) < 250 ? 100 : 0; fl = fr = rl = rr = o; } else setMode(M_OFF);
      break;
    case M_DIRECT:
      if (now - directT > 2000) setMode(M_OFF);
      fl = direct[0]; fr = direct[1]; rl = direct[2]; rr = direct[3];
      break;
    case M_CUSTOM: {
      if (!stepCount) break;
      unsigned long total = 0; for (int i = 0; i < stepCount; i++) total += steps[i].ms;
      if (!total) break;
      unsigned long c = t % total, acc = 0;
      for (int i = 0; i < stepCount; i++) {
        acc += steps[i].ms;
        if (c < acc) { fl = steps[i].lv[0]; fr = steps[i].lv[1]; rl = steps[i].lv[2]; rr = steps[i].lv[3]; break; }
      }
      break;
    }
    default: break;
  }

  // Bremslicht: hinten voll, außer die Seite blinkt gerade
  if (braking) {
    bool lb = mode == M_LEFT || mode == M_HAZARD, rb = mode == M_RIGHT || mode == M_HAZARD;
    if (!lb) rl = 100;
    if (!rb) rr = 100;
  }
  // Begrüßung: 2 schnelle Runden
  if (now < welcomeUntil) {
    int s = ((welcomeUntil - now) / 100) % 4;
    fl = s == 3 ? 100 : 0; fr = s == 2 ? 100 : 0; rr = s == 1 ? 100 : 0; rl = s == 0 ? 100 : 0;
  }
  // Abschied: alles an, langsam ausblenden, dann aus
  if (goodbyeStart) {
    unsigned long g = now - goodbyeStart;
    if (g < 1800) { int lv = (int)(100.0f * (1.0f - g / 1800.0f)); fl = fr = rl = rr = lv; }
    else { goodbyeStart = 0; setMode(M_OFF); }
  }
  // Alarm hat Vorrang
  if (now < alarmUntil) { int o = (now % 300) < 150 ? 100 : 0; fl = fr = rl = rr = o; }

  writePct(PIN_FL, fl); writePct(PIN_FR, fr); writePct(PIN_RL, rl); writePct(PIN_RR, rr);
}

void readBattery() {
  static unsigned long last = 0;
  if (millis() - last < 2000) return;
  last = millis();
  float v = analogReadMilliVolts(PIN_VBAT) / 1000.0f * VBAT_DIV * VBAT_CAL;
  vbat = (vbat == 0) ? v : vbat * 0.8f + v * 0.2f;
  static float sent = 0, sentT = -100;
  if (fabsf(vbat - sent) >= 0.1f) { sent = vbat; stateDirty = true; }
  if (!isnan(tempC) && fabsf(tempC - sentT) >= 0.5f) { sentT = tempC; stateDirty = true; }
  // Wärmeschutz mit 3 °C Hysterese
  if (heatLim > 0 && !isnan(tempC)) {
    if (!hot && tempC >= heatLim) { hot = true; stateDirty = true; }
    else if (hot && tempC < heatLim - 3) { hot = false; stateDirty = true; }
  } else if (hot) { hot = false; stateDirty = true; }
}

// ---------- Schlafmodus ----------
void goSleep() {
  int outs[] = {PIN_FL, PIN_FR, PIN_RL, PIN_RR};
  for (int p : outs) ledcWrite(p, 0);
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
  if (!sleepMin || !mpuOk || connected || otaActive) return;
  unsigned long now = millis();
  if (now < alarmUntil || crash) return;
  if (mode != M_OFF && mode != M_DIRECT) { lastMotion = max(lastMotion, modeSince); }
  if (mode != M_OFF) return;
  if (now - lastMotion > (unsigned long)sleepMin * 60000UL) goSleep();
}

// ---------- Setup / Loop ----------
void setup() {
  Serial.begin(115200);
  int outs[] = {PIN_FL, PIN_FR, PIN_RL, PIN_RR};
  for (int p : outs) { ledcAttach(p, 1000, 8); ledcWrite(p, 0); }
  pinMode(PIN_PWR12, OUTPUT); digitalWrite(PIN_PWR12, HIGH);   // Lichter-Strom an
  pinMode(PIN_INT, INPUT_PULLDOWN);
  bool wokeByMotion = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0;
  analogSetPinAttenuation(PIN_VBAT, ADC_11db);
  cmdQ = xQueueCreate(48, CMD_LEN);
  loadAll();
  setupMPU();
  setupBLE();
  checkPinChanged();
  Serial.printf("NOVA %s bereit, MPU6050: %s\n", FW_VERSION, mpuOk ? "ja" : "nein");
  lastMotion = millis();
  prefs.begin("nova", false); prefs.putBool("armSlp", false); prefs.end();
  if (wokeByMotion && armed) { alarmUntil = millis() + 30000; armedSince = 0; return; }   // Alarm!
  if (wokeByMotion) return;                     // leise aufwachen, kein Lichttest
  for (int p : outs) ledcWrite(p, 255);
  delay(400);
  for (int p : outs) ledcWrite(p, 0);
}

void loop() {
  // Verbindungs-Ereignisse aus dem Bluetooth-Task
  if (wantConnect) {
    wantConnect = false; connected = true; stateDirty = true; goodbyeStart = 0; lastMotion = millis();
    if (welcomeEn) welcomeUntil = millis() + 1600;
  }
  if (wantDisconnect) {
    wantDisconnect = false; connected = false; liveEn = false;
    goodbyeStart = goodbyeEn ? millis() : 0;
  }
  // Befehle abarbeiten
  char buf[CMD_LEN];
  for (int i = 0; i < 16 && cmdQ && xQueueReceive(cmdQ, buf, 0) == pdTRUE; i++) handleCmd(buf);
  if (otaFinish) otaFinishNow();

  updateMPU();
  updateLights();
  readBattery();
  checkSleep();
  if (crash && uprightT && millis() - uprightT > 3000) { crash = false; uprightT = 0; setMode(M_OFF); }
  if (liveEn && connected && millis() - liveT > 200) { liveT = millis(); stateDirty = true; }
  if (otaActive) { static unsigned long otaT = 0; if (millis() - otaT > 1000) { otaT = millis(); stateDirty = true; } }

  restartAdvertising();

  static unsigned long lastNotify = 0;
  if (stateDirty && millis() - lastNotify > 60) {
    stateDirty = false; lastNotify = millis();
    publishState();
  }
  delay(2);
}

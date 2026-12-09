# NOVA – Licht-Steuerung für den Joyor S5

ESP32 + Bluetooth + App fürs iPhone (eigene App per SideStore, oder die Web-App in **Bluefy**).

## App
- `index.html` – Web-App, wird über GitHub Pages ausgeliefert. Läuft komplett offline (keine fremden Server, keine Schriften/Icons aus dem Netz).
- `ios/` – iPhone-App (WKWebView + Bluetooth-Brücke). Wird bei jeder Änderung automatisch gebaut → Release „app“ → `NOVA.ipa`.
- Kurzbefehle in der iPhone-App: `nova://licht?m=3` (Warnblinker), `m=8` (alle an) usw.

## Firmware & Sicherheit
- `firmware/NOVA_Firmware.ino` (v3.2) – ESP32-Core **4.x** (3.3.x geht auch). Partition „Minimal SPIFFS (1.9MB APP with OTA)“.
- **Beim ersten Hochladen per USB oben bei `NOVA_PIN` deine 6-stellige PIN eintragen.** Sie wird im ESP32 gespeichert.
  Danach geht Bluetooth nur nach Kopplung mit dieser PIN (das iPhone fragt einmal danach).
- Spätere Updates direkt in der App: Mehr → Firmware → „Neueste von GitHub aufspielen“ (`fw/nova.bin`, ohne PIN gebaut, mit Prüfsumme). Die gespeicherte PIN bleibt.
- PIN ändern: Mehr → PIN ändern. 5 falsche PINs → 10 Minuten gesperrt.
- Verbindet das iPhone nicht mehr: Einstellungen → Bluetooth → JoyorS5-Licht → „Dieses Gerät ignorieren“, neu verbinden.
- Der Workflow „Firmware prüfen“ baut mit beiden Cores und legt die fertige Firmware nach `fw/`.

## Ordner
| Ordner | Inhalt |
|---|---|
| `firmware/` | `NOVA_Firmware.ino` (v3.1) – Arduino-IDE |
| `platine/v1/` | Platine für einfarbige 12-V-Lichter (z. B. TrottOne): Gerber, BOM, CPL |
| `platine/v2-rgb/` | Platine für RGB-LEDs (WS2812/WS2815) |
| `3d-druck/` | Licht-Abdeckungen im TrottOne-Stil für RGB-Scheiben (23 mm) |
| `plaene/` | Verkabelung, Masse-Plan, Steckbrett, Lochraster |
| `logo/` | App-Logo |

## Pins (ESP32 DevKit V1)
Lichter VL 25 · VR 26 · HL 27 · HR 13 · Akku 34 · I²C 21/22 · MPU-INT 33 · 12-V-Wandler 4

> Hinweis: Zusatzlichter ohne Prüfzeichen sind im öffentlichen Straßenverkehr in Deutschland nicht erlaubt.

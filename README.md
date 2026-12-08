# NOVA – Licht-Steuerung für den Joyor S5

ESP32 + Bluetooth + Web-App fürs iPhone (läuft in **Bluefy**).

## App
`index.html` – wird über GitHub Pages ausgeliefert. In Bluefy die Pages-Adresse öffnen.

## Ordner
| Ordner | Inhalt |
|---|---|
| `firmware/` | `NOVA_Firmware.ino` (v3.0) – Arduino-IDE, Partition „Minimal SPIFFS (1.9MB APP with OTA)“ |
| `platine/v1/` | Platine für einfarbige 12-V-Lichter (z. B. TrottOne): Gerber, BOM, CPL |
| `platine/v2-rgb/` | Platine für RGB-LEDs (WS2812/WS2815) |
| `3d-druck/` | Licht-Abdeckungen im TrottOne-Stil für RGB-Scheiben (23 mm) |
| `plaene/` | Verkabelung, Masse-Plan, Steckbrett, Lochraster |
| `logo/` | App-Logo |

## Pins (ESP32 DevKit V1)
Lichter VL 25 · VR 26 · HL 27 · HR 13 · Akku 34 · I²C 21/22 · MPU-INT 33 · 12-V-Wandler 4

> Hinweis: Zusatzlichter ohne Prüfzeichen sind im öffentlichen Straßenverkehr in Deutschland nicht erlaubt.

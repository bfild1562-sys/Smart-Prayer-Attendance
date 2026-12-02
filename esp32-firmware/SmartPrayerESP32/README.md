# Smart Prayer firmware 5.0.0 — classic ESP32-WROOM-32
## Hardware
R503Pro TX -> GPIO16 (RX2), RX -> GPIO17 (TX2), WAKEUP -> GPIO32 input, touch-supply and sensor supply per module documentation, common GND. ST7735 CS27 DC26 RESET33, shared SPI SCK18 MISO19 MOSI23, SD CS5, DS3231 SDA21 SCL22, passive buzzer GPIO25 with suitable driver. GPIO5 is a boot strap pin; SD hardware must not force an incompatible level at reset.
## Flash
Flash only SmartPrayer-v5.0.0-merged.bin at 0x0 using esptool. This is a fresh-install image; on existing devices back up NVS first. No sensor template erase is performed. Do not format the SD.
## First boot
Open USB serial at 115200, reset ESP32, read generated Wi-Fi password and administration key; send SHOW_SETUP with newline if needed. Connect to SmartPrayer-Device, open http://192.168.4.1. Use the generated admin key for protected actions. Set RTC from phone and test a spare student number. No internet or prior configuration is required for the setup AP or raw scan journal.
## Data
Preserves 300-student paired slot mapping from main (native 2N-1 and 2N). Six captures per template, both read back on completion. Never mix with the 750-student mapping branch. Raw recognized scans are stored in /scans-v5.jsonl on SD, exportable from dashboard. A raw scan is NOT marked PRESENT without correct UTC RTC, mapped roster, configured prayer window and cloud device ID. Cloud settings require private USB PROVISION JSON; see REPAIR_V4.2.2.md. Retains /queue.jsonl and existing cloud protocol.
## Tests
Build/central tests are not physical tests. Verify cold boot, AP, SD, RTC, enrollment, power-cycle storage and scan journal before deploying. The physical pin map is taken from firmware/complete-esp32-v1, not measured on your board. Test board alone if it becomes hot or repeatedly resets. No raw fingerprint templates are uploaded or backed up by this release.

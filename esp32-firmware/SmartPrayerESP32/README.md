# Smart Prayer Attendance — ESP32 / R503Pro Firmware

This branch contains the ESP32 firmware work-in-progress for the Smart Prayer Attendance system. It is not approved for flashing or live attendance use until the CI build and supervised hardware tests pass.

## Fingerprint design

- 750 logical primary slots: **1–750**.
- 750 logical secondary slots: **751–1500**.
- Student 1 maps to logical slots 1 and 751; student 750 maps to 750 and 1500.
- The R503Pro native PageID is zero-based (0–1499). Firmware translates logical slot N to native PageID N-1 and converts matches back to logical slots.
- Each finger is registered as one template using the R503Pro's native AutoEnroll command (0x31), which performs six image captures and merges them into one template.
- AutoIdentify (0x32) searches from native PageID 0 across the sensor-reported capacity.
- Duplicate-fingerprint checking is enabled for both slots, so the secondary template must be a different finger.
- Secondary registration is controlled by a saved on/off setting. If enabled at first registration, the device registers primary then secondary. If enabled later and primary already exists, the next registration can add only the secondary finger.
- Existing templates are never overwritten automatically. Delete is an explicit staff action and checks both logical slots.

The R503Pro manual specifies 1,500 templates and native PageIDs 0–1499. Actual capacity is still read from the connected sensor at startup; enrollment is blocked if the selected native ID is outside the reported capacity.

## Student lookup

The web console accepts the student's **index/admission number** and looks up the matching roster record from the device's downloaded configuration. The student's name and class are shown automatically. The roster's internal `fingerprint_number` (1–750) is used for slot allocation.

## Registration feedback

- Separate registration-start, sample-accepted, lift/place, and completion buzzer patterns.
- Dedicated ST7735 registration screen showing student name, admission/index number, primary/secondary finger, six-sample progress, and current instruction.
- Display refresh is immediate at the next screen refresh; no decorative animation is used.

## Confirmed wiring used by the existing working hardware test

| Component | ESP32 connection |
|---|---|
| R503Pro TX → ESP32 RX2 | GPIO16 |
| R503Pro RX → ESP32 TX2 | GPIO17 |
| TFT ST7735 CS | GPIO27 |
| TFT DC | GPIO26 |
| TFT RESET | GPIO33 |
| TFT + SD shared SPI SCK | GPIO18 |
| TFT + SD shared SPI MISO | GPIO19 |
| TFT + SD shared SPI MOSI | GPIO23 |
| SD card CS | GPIO5 |
| DS3231 SDA / SCL | GPIO21 / GPIO22 |
| Passive buzzer | GPIO25 |

TFT and SD share the SPI bus. They must have separate chip-select pins; the firmware deselects both before initializing the display and SD card. The SD card and TFT must not be selected simultaneously. The previous README pin values were incorrect; use this table for this firmware branch.

## Libraries and build

- ESP32 Arduino core 3.0.7
- Adafruit Fingerprint Sensor Library
- Adafruit GFX Library
- Adafruit ST7735 and ST7789 Library
- RTClib
- ArduinoJson

Compile target: `esp32:esp32:esp32` (classic ESP32-WROOM-32).

## Configuration and safety

Configure `config.h` privately with a unique AP password, admin key, Wi-Fi credentials, server URL, device ID/key and HTTPS root certificate. Never commit real credentials.

Do not flash this branch until the GitHub Actions build succeeds and the exact R503Pro model, capacity, UART wiring, TFT, SD and buzzer are checked on the actual device. Do not erase the fingerprint library as a troubleshooting step.

# Smart Prayer Attendance — Standalone ESP32 / R503Pro Firmware

This firmware runs the fingerprint device as a self-contained local Wi-Fi access point. It does **not** connect to Railway, the internet, a phone hotspot, or any remote server. It does not use a `config.h` file.

## Connect from the Android phone

1. Power the ESP32.
2. On the phone, connect to Wi-Fi **SmartPrayer-Device**.
3. Wi-Fi password: **PrayerDevice26**.
4. Open `http://192.168.4.1`.
5. The device login username is `admin`. The first-boot password is generated and printed in Arduino Serial Monitor at 115200 baud. It is saved in ESP32 NVS and remains the same after restart.

The Android app's existing Register Fingerprint action opens this local device address with the selected student's internal fingerprint number.

## Fingerprint storage

- Up to 750 primary student slots: logical slots 1–750.
- Optional second finger slots: logical slots 751–1500.
- Each finger template uses six captures through R503Pro AutoEnroll.
- AutoIdentify searches the sensor library.
- Duplicate-fingerprint checking is enabled.
- Existing templates are never overwritten automatically.
- The second slot is intended for a different finger.

## Local records

Successful matches are appended to `/attendance.jsonl` on the SD card. Each record contains sequence number, student fingerprint number, logical slot, confidence, RTC timestamp (if the RTC has been set), uptime, and device ID.

Download records from the protected endpoint:

`http://192.168.4.1/attendance.jsonl`

The device web console also provides fingerprint enrollment, deletion, one-shot scanning, continuous scanning, status, and diagnostic CSV export. Attendance is recorded locally whenever a fingerprint is recognized; prayer-window rules and central synchronization remain the responsibility of the Android app.

The Android app can set the RTC through the protected `POST /time` endpoint with a Unix timestamp in the `unix` form field. If the RTC has not been set, records still save with `timestamp_ms: 0` and a valid device uptime.

## Hardware pins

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

TFT and SD share SPI and use separate chip-select pins.

## Libraries / build

- ESP32 Arduino core 3.0.7
- Adafruit Fingerprint Sensor Library
- Adafruit GFX Library
- Adafruit ST7735 and ST7789 Library
- RTClib
- ArduinoJson

Compile target: `esp32:esp32:esp32` (classic ESP32-WROOM-32).

**Safety:** because the board was previously reported hot, do not power it while it is abnormally hot. Test the ESP32 board alone first; firmware changes cannot fix a short circuit, damaged regulator, or bad power supply.

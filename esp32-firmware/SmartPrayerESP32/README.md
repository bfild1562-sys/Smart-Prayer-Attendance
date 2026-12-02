# ESP32 Device Firmware — prototype integration

This firmware uses native R503Pro AutoEnroll (six captures per template) and AutoIdentify. It adds the ST7735 dashboard, RTC, SD-first attendance queue, persistent fingerprint log, and local configuration upload from the Android app. CI compilation is being validated; physical hardware verification is still required.

Libraries: Adafruit Fingerprint Sensor Library, Adafruit GFX Library, Adafruit ST7735 and ST7789 Library, RTClib, ArduinoJson v6, ESP32 board core.

Pins: R503 TX→GPIO16, RX→GPIO17, VCC→3.3V, GND→GND; 1.8-inch ST7735 TFT CS27 DC26 RST25, SCK18 MOSI23 MISO19; SD CS13 shares SPI bus; DS3231 SDA21 SCL22; transistor-driven passive buzzer GPIO14. TFT backlight control GPIO32 where module supports it. Supply ratings must be checked.

`config.h` is a non-secret template. Set `SPA_AP_PASSWORD` (at least 12 characters) as a private GitHub Actions secret named `SPA_AP_PASSWORD`; optionally set `SPA_ADMIN_KEY` as another secret. The build workflow injects these only during compilation and never commits them. The device AP SSID is `SmartPrayer-Device`. Cloud settings are optional and should remain blank for local-only operation. Compile for classic ESP32-WROOM-32.

The local SD attendance journal is `/queue.jsonl`; acknowledged byte offset `/sync.pos`; cached configuration `/config.json`; persistent fingerprint diagnostic export is `/fingerprint.csv`. Primary sensor IDs 0–749 represent displayed slots 1–750; optional secondary sensor IDs 750–1499 represent displayed slots 751–1500. The secondary template is optional and disabled by default. When enabled it must be a different finger. The Android app sends the active roster, prayer schedules and events to the device at `http://192.168.4.1/config`; the ESP32 validates and saves them to SD. Enroll in a supervised setting only.

**Clock:** RTC stores UTC; NTP sync updates RTC when Wi-Fi is available. Display and attendance scheduling use Asia/Colombo (+05:30). If RTC is unset, attendance is not accepted.

**Caveat:** TFT/SD share SPI, so electrical compatibility and chip-select timing need hardware verification. `SPA_ROOT_CA` is required only if central HTTPS upload is enabled. Local-only AP mode does not need a cloud server or TLS certificate.

**Important fingerprint migration warning:** Existing R503Pro templates from the previous firmware use the old two-consecutive-slot layout. The new 750-student layout does not automatically migrate those templates. Do not use attendance scanning with old templates still stored; the firmware will block scanning and registration and show a warning in the device console at `http://192.168.4.1`. Use its explicit **Clear old fingerprint database** action only if you accept deleting every stored template, then re-enroll using the new mapping. No templates are deleted automatically.
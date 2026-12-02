# v4.2.2 candidate - USB configuration and test procedure

This branch preserves main's existing student-to-slot mapping: N -> 2N-1 and 2N (1–300 students). Do not mix firmware or server builds from the separate 750-student mapping branch. Do not erase sensor memory, format SD, uninstall the app or replace the central database.

Firmware artifacts are compiled without passwords or keys. Set configuration using the physical USB serial connection at 115200 baud, newline line ending. Send one line beginning with PROVISION and a space, followed by a JSON object with all these string fields:

```
PROVISION {"ap_ssid":"SmartPrayer-Setup","ap_password":"YOUR_UNIQUE_12_PLUS_PASSWORD","admin_key":"YOUR_UNIQUE_16_PLUS_ADMIN_KEY","wifi_ssid":"","wifi_password":"","api_url":"","device_id":"","device_key":"","root_ca":""}
```

For central mode fill wifi_ssid, wifi_password, api_url (HTTPS origin, no trailing slash), device_id, device_key and root_ca (PEM, newlines escaped as JSON \n). Use the existing central server and credential created by its administrator. Do not post these values in issues or chat. The device reboots after saving; config is retained in ESP32 NVS across normal app-only updates, but is not flash-encrypted by this code. Physical access must be restricted. Use a trusted local network; the device setup HTTP page is not TLS. Do not expose it to the Internet.

The local-only configuration lets you verify fingerprint enrollment but not mark attendance until a central roster and schedules are downloaded. For any public GitHub build never embed real keys. If a prior public build artifact contains keys, revoke and rotate those credentials.

## Acceptance tests

1. Back up Android records, server DB, SD and sensor templates if supported. Use a test student and unused slots. Verify correct module capacity.
2. On the setup page enroll the same finger using 6+6 native captures. Check both slot readbacks, reboot ESP32 and sensor, and confirm the template count and recognition. Verify that failed/cancelled enrollment does not display success; partial slots require supervised cleanup.
3. Log into the central server in the Android Cloud tab. Assign the test student its fingerprint number, set a valid prayer window, and sync. The firmware refreshes config about every five minutes.
4. Scan within the open window, check the SD journal and then confirm the central record and phone dashboard after sync. Check boundary times, late marks, unmapped and closed scans, power cycle and Wi-Fi outage/recovery. Confirm failed SD writes are not successful attendance.
5. Install the APK as an update with the original signing certificate; never uninstall the old app to work around signing errors.
6. Confirm central server tests and both build jobs complete before any live trial. Actual R503Pro protocol, wiring and physical persistence still require hardware testing.

This is a candidate, not a production deployment. SD corrupt-tail recovery, robust conflict handling and biometric template backup/restore need separate testing. Existing attendance and sensor records must be preserved.

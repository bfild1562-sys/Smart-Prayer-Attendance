# Smart Prayer Attendance — Integrated v4 Source

A real Android app + Python central service + ESP32/R503Pro firmware codebase. This replaces the previous sequence of small demonstration releases. The chosen mosque illustration is included as the Android launcher icon and on the login screen.

**Android package:** `lk.skilltech.prayer`. **Timezone:** Asia/Colombo. **Capacity:** 750 students / one primary slot plus an optional secondary slot per student.

**Important fingerprint migration warning:** Existing R503Pro templates from the previous firmware use the old two-consecutive-slot layout. The new 750-student layout does not automatically migrate those templates. Do not use attendance scanning with old templates still stored; the firmware will block scanning and registration and show a warning in the device console at `http://192.168.4.1`. Use its explicit **Clear old fingerprint database** action only if you accept deleting every stored template, then re-enroll using the new mapping. No templates are deleted automatically.
## Included features

**Android (local/offline):** Staff login and one-use invitations, student records, fingerprint number assignment (1–750), persistent schedules for Fajr/Dhuhr/Asr/Maghrib/Isha, linked minute shifts, individual RED MARK allowances, countdown, special events, manual attendance corrections and audit logs, filters and CSV export, monthly summary, on-device SQLite persistence.

**Central server (when deployed):** Shared staff accounts/invitations, authenticated attendance sync, cloud roster/configuration, conflict checking and idempotent event ingestion from an ESP32, device credentials, scan journal, prayer deadline enforcement, admin-controlled Google Drive authorization and AES-encrypted daily backups. No per-staff Gmail connection. Sync is triggered on phone edits and periodically while the app is open and logged in to central service.

**ESP32 source:** R503Pro native AutoEnroll (six captures per finger) and AutoIdentify across all 1500 slots, local AP dashboard, optional different-finger secondary template, passive buzzer, 1.8-inch ST7735 TFT, DS3231 clock, SD attendance queue and persistent fingerprint CSV logs. The Android app can sync students and prayer schedules directly to the ESP32 over its local access point. Central HTTPS upload remains optional. Physical R503Pro, TFT, RTC and SD acceptance testing is still required.

## Important limitations (not a UI demo, but not a finished deployment)

- A centralized system requires a deployed HTTPS server and Google Cloud **Web OAuth** client. The previously created Android OAuth client is not sufficient for server-side backup authorization.
- The Android APK now builds through GitHub Actions with the permanent signing identity. The local-device connection is implemented in the repair branch; verify it against the physical ESP32 access point before production.
- Firmware compilation is covered by the new GitHub Actions workflow. The flashable artifact requires the private Actions secret `SPA_AP_PASSWORD` (12+ characters); without it CI performs compile-only validation and withholds the binary. Physical ESP32, SD/TFT and R503Pro tests are still mandatory.
- Fingerprint template export/restore to SD/Drive is **not yet implemented**. The R503Pro keeps its enrolled templates internally. Backups presently cover attendance and configuration, not biometric templates.
- The Android app has an existing on-device staff login in addition to the central staff login. For production across multiple staff phones, require central sign-in and harden enrollment/role provisioning before live use.
- Synchronization currently reads a recent server snapshot (last 500 attendance records), rather than fully paginating several months to every phone. The central server and SD journal hold the longer history.
- Scheduled Google Drive backup runs on the server's hourly maintenance cycle once an admin authorizes Drive. It does not require each staff member to upload anything.
- Android signing for production should use one stable release key rather than a rotating debug key.

**Local-only reporting limitation:** The ESP32 writes attendance events to its SD queue and exposes persistent fingerprint diagnostic logs in its device console. The Android dashboard currently reads ESP32 health and syncs roster/schedules to the device, but it does not yet import the ESP32 SD attendance queue back into Android SQLite reports. That two-way local attendance pull is a separate remaining integration task; do not assume the phone's attendance totals include scans made while offline.

## Repository structure

```
.github/workflows/build-android.yml   GitHub APK build
android-client/                      Android Java WebView + local app UI + SQLite
cloud-server/                        Python HTTPS API + device intake + backups
esp32-firmware/SmartPrayerESP32/      ESP32 Arduino sketch + configuration
```

## Recommended one-time setup

### Local-only setup (no Railway or central server required)

1. In GitHub repository **Settings → Secrets and variables → Actions**, create `SPA_AP_PASSWORD` with the private Wi-Fi password for the ESP32 access point (at least 12 characters). Do not put the password in source code.
2. Run **Build Smart Prayer ESP32 Firmware**. With the secret configured, the workflow uploads a flashable `.bin` artifact. Without it, the workflow only compiles with a temporary build-only value and does not upload a firmware binary.
3. Flash the ESP32 firmware. The access point is named `SmartPrayer-Device`. Connect the Android phone to that Wi-Fi network.
4. Install the Android APK over the existing app (do not uninstall; local SQLite records are stored on the phone). Sign in as the local administrator, open the dashboard, enter the device password and press **Sync students & schedules to ESP32**.
5. Assign fingerprint numbers 1–750 to students. Primary sensor IDs are 0–749 internally (displayed as slots 1–750); optional secondary IDs are 750–1499 internally (displayed as slots 751–1500) and must be a different finger. Each enabled template uses six native R503Pro captures.
6. Configure prayer times, deadlines, late allowances and special events in the app, then sync again after changes. The ESP32 stores the configuration and attendance queue on SD. Fingerprint diagnostic history is saved separately as `/fingerprint.csv`.

### Optional central-server setup

Deploy `cloud-server` using a real HTTPS domain and persistent disk. See `DEPLOY_CENTRAL.md`. Central sign-in, cross-phone synchronization, device HTTPS upload and institutional Google Drive backups are optional and are not required for the local-only workflow.

Detailed deployment: `DEPLOY_CENTRAL.md`. Device details: `esp32-firmware/SmartPrayerESP32/README.md`.

## Data correctness

Each fingerprint event receives an immutable event ID. The ESP32 attempts to append it to SD before acknowledging locally, and later uploads via HTTPS. The server rejects unmapped or closed scans, records each received event, and never downgrades a previously marked PRESENT student to RED MARK. Manual changes preserve staff identity and correction history. Local SD failures must be treated as errors, not successful attendance.

## Safety and privacy

Do not commit passwords, device keys, OAuth secrets or any real fingerprint templates to GitHub. Keep the source repository private, limit staff permissions, and obtain school/guardian authorization for student biometric processing. Keep an alternative manual attendance method available.

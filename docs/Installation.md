# Install the Smart Prayer Attendance development build

## Blank ESP32-WROOM-32

1. Use a blank classic ESP32-WROOM-32 with at least 4 MB flash. Connect its USB programming port with a data cable. Close any serial monitor.
2. With esptool 5 installed, replace COM5 with the board's port and run the following command. For a browser flashing tool, select ESP32, select the one merged file, set the address to 0x0, and start programming. The 4 MB image includes the bootloader, table and application. Use this full-flash procedure only on a blank board.
   
   `esptool --chip esp32 --port COM5 --baud 460800 write-flash 0x0 SmartPrayer-ESP32-merged.bin`

3. Open a USB serial monitor at 115200 baud, select newline, and press EN/RESET. Look for AP STARTED and BOOT COMPLETE. Send SHOW_SETUP to display the generated SSID, Wi-Fi password and administration key. Keep the output private. Join the printed network, usually SmartPrayer-Device, choose to stay on it if Android reports no internet, and open http://192.168.4.1. Enter the device key.
4. Connect the components shown in Wiring.pdf with power disconnected. Check the connector drawing on your module. GROW's R503Pro-UART manual v1.1 specifies pin 1 at 3.3 V, pin 2 ground, pins 3/4 TX/RX, pin 5 wake, pin 6 touch supply. A 3.3 V touch supply is within its specified range. Verify the connector orientation and standby-high/touch-low signal on your module. Check that SD CS on GPIO5 allows a repeatable cold boot. The external module's power input must suit that breakout. Use 3.3 V logic on signals connected to ESP32, including I²C pull-ups. The ST7735 and SD share SCK/MOSI. Use separate CS lines.
5. Insert a backed-up FAT32 SD card. Check sensor capacity, SD and RTC on the console. Select **Set RTC from phone** with the phone clock correct. The RTC holds UTC. The display converts to Colombo time.

## Android

1. On a school phone with existing data, first use its encrypted backup and record the passphrase. Open SmartPrayer-Attendance.apk and allow installation from that source if Android asks. Alternatively run `adb install -r SmartPrayer-Attendance.apk` with USB debugging enabled. The minimum Android version is 8.0.
2. Retain the existing app if Android reports an incompatible certificate or lower version code. Compare the installed signing certificate and version code with the release before planning a supervised migration.
3. On first installation create the local administrator and sign in. Under Cloud sign in to the central account. The app uses the institution Railway hostname compiled into CentralSync.java. The local login and central login are separate.
4. Create a student with a unique admission number, class and fingerprint number. Upload the roster and schedules through Cloud. Create a device credential as a central administrator. Deploy the matching backend from this package on a backed-up staging volume first. Version 5.1 firmware requires the config-page, slots and heartbeat routes.

## Configure the reader

Use the USB serial command PROVISION followed by a space and one JSON object on a single line. The JSON example below contains placeholders. Replace every placeholder locally. Use escaped newline sequences inside the CA certificate string and the issuing root CA for the actual HTTPS endpoint.

```json
{"ap_ssid":"SmartPrayer-Device","ap_password":"<local AP password>","admin_key":"<device administration key>","wifi_ssid":"<institution Wi-Fi>","wifi_password":"<Wi-Fi password>","api_url":"https://smart-prayer-attendance-production.up.railway.app","device_id":"<server device ID>","device_key":"<server device key>","root_ca":"-----BEGIN CERTIFICATE-----\n<base64 certificate>\n-----END CERTIFICATE-----\n"}
```

After reboot allow the initial roster download. For offline commissioning on a fresh card, run `python tools/prepare_offline_sd.py central-copy.sqlite new-cache` on a trusted computer using a backed-up database. Put device.json and offline-roster.jsonl in the root of the fresh card. Keep each student's institutional ID and assignment consistent when later enabling sync. A blank roster permits diagnostics. Enrollment requires an active student entry.

## Record a test attendance

Find the student under Students by name or admission number. Join the scanner Wi-Fi, tap **Register finger**, and check the selected number and student profile using **Verify student slots**. Choose **Primary** and lift and reposition the same finger for six samples. Wait for the reader's storage confirmation. For a secondary finger select **Secondary** and present a different finger. Verify both slots, then restart and verify again.

Start continuous scanning on the console. Scan during an open prayer session. The reader writes the raw event and the attendance queue on SD before showing PRESENT or RED_MARK. A raw scan without an eligible session is a diagnostic record. Rejoin the internet-connected network on the phone and refresh Cloud. Compare admission, date, session, status and latest entry across phone and server.

## References

- GROW R503Pro User Manual v1.1, connector and native commands. https://robu-prod-media.s3.ap-south-1.amazonaws.com/uploads/2024/08/R503Pro-fingerprint-module-user-manual-V1.1.pdf
- Espressif merged-image and flashing commands. https://docs.espressif.com/projects/esptool/en/latest/esp32/esptool/basic-commands.html

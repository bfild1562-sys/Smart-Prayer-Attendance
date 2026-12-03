# Smart Prayer Attendance

Development build for the classic ESP32-WROOM-32 with GROW R503Pro, ST7735, DS3231, FAT32 microSD and Android. The central Python service stores attendance in SQLite and performs institutional Google Drive backups.

Start with [installation and first attendance](docs/Installation.md), [fingerprint mapping and recovery](docs/Migration-Recovery.md), and [institutional Google Drive](docs/Institutional-Drive.md). The signal wiring is in [Wiring.dot](docs/Wiring.dot). Run `dot -Tpdf docs/Wiring.dot -o Wiring.pdf` to print it.

Firmware and signed Android builds are defined in .github/workflows. Run `python -m unittest discover -s cloud-server/tests -v` after installing cloud-server/requirements.txt. The Android acceptance script is intended for a disposable emulator. Historical branch notes describe older releases.

Hardware acceptance and institution account validation are required before deployment. The full 4 MB image is for blank boards.

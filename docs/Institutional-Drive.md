# Institutional Google Drive

1. Enable the Google Drive API in the institutional Google Cloud project. Create a Web application OAuth client with the exact HTTPS callback /oauth/drive/callback under the service's public hostname. For the configured Railway service this is https://smart-prayer-attendance-production.up.railway.app/oauth/drive/callback. When consent is in testing, allow the institution account as a test user.
2. Set SPA_PUBLIC_URL, SPA_GOOGLE_CLIENT_ID, SPA_GOOGLE_CLIENT_SECRET and SPA_TOKEN_KEY on the backend. Generate the last value once with Fernet.generate_key(). Keep it in the institution's secrets manager and a separate recovery location. Keep the database on a persistent encrypted volume. These values do not belong in firmware, the APK, or the repository.
3. In Android Cloud, sign in as the central administrator and select the institution Drive authorization action. Complete Google consent in the browser and return to Cloud. Verify that authorization is reported by the server.
4. Run a manual backup. The server creates an authenticated encrypted archive with a complete SQLite snapshot and CSV files for attendance, students and schedules. It compares Drive's returned checksum to the encrypted bytes before recording success. The server's hourly task retries and checks whether the Colombo calendar day already has a verified backup. The server reserves a Drive file ID and retains the exact encrypted payload for retry. After a lost response it reconciles the existing remote ID and checksum. Use the verified file ID in drive_backups for recovery.
5. Download SmartPrayer_YYYY-MM-DD_database.spabackup to a protected computer with Python 3.11+ and cryptography installed. Set SPA_TOKEN_KEY through your secret manager and run the following from the source root.

   `python cloud-server/tools/restore_database.py backup.spabackup new-recovery-directory`

   The tool authenticates the archive, checks SQLite integrity and foreign keys, and writes to a newly created private directory. It refuses an existing destination. The restored database contains sensitive account state, device key hashes and institution credentials in their stored form. Restrict access and review active sessions before returning it to service.

6. Older files ending in _encrypted.spabackup contain an encrypted logical JSON export. Use cloud-server/tools/decrypt_central_backup.py for those files. Review missing account and configuration tables before attempting any manual recovery.
7. The institution should set its retention period, authorized roles, and deletion schedule for SD cards, phones, server volumes, backups and exported CSVs. Automatic expiry and device-level encryption of SD records are outside this build. Remove temporary decrypted exports after the approved recovery procedure.

The implementation uses the drive.file scope. Staff can use the shared system without authorizing separate Google accounts.

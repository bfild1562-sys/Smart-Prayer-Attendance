# Preserve existing data and fingerprint identities

## Inventory before upgrading

Record the installed firmware commit, app package, Android signing certificate, SQLite user_version, reader capacity and which firmware created the templates. Back up the Android database through its encrypted backup feature. With the device off, copy the complete SD card. Preserve ESP32 configuration and the existing firmware before any full-image flash. Keep the original sensor with its data. The attendance database and SD exports contain no fingerprint templates.

| Reader history | Treatment |
|---|---|
| Empty reader, fresh board | A successful count of zero enables mapping version 2. For student number N, primary is 2N−2 and secondary is 2N−1. Both the student number and each slot are checked against capacity. N=750 needs slots 1498 and 1499. |
| Documented legacy 300-student paired reader | Primary 2N−1 and secondary 2N. Match the old firmware, roster and supervised identities first. On an uninitialized board with that reader, send CONFIRM LEGACY PAIRED 300 over private USB to enable version 1. Existing one-based queue records remain compatible. |
| Any other nonempty reader, mixed layouts or uncertain provenance | Keep the original reader intact. Identify a supervised sample against the original system and the old roster. Commission a separate empty sensor for supervised re-enrollment if the layout cannot be proven. |
| Spare or replaced reader on an already provisioned board | Mapping selection is stored on the board. Treat a sensor replacement as a fresh commissioning operation and verify the reader's identity and all assignments before enabling attendance. |

Do not reassign an enrolled number to another student. Version 2 stores a student-ID binding on SD. Keep the SD card and reader together. Reconcile mismatched bindings under supervision. Preserve both copies of a partially migrated roster. Local slot verification can reissue a missing enrollment receipt.

## Server migration

Test the new server against an SQLite online backup on a separate volume. Use SQLite's backup API or CLI .backup command. The startup migrations in server.init_db, device_api.create_schema and google_drive.schema add tables and indexes. Check PRAGMA integrity_check and PRAGMA foreign_key_check, compare student IDs, admission numbers, attendance totals by session and the latest device event IDs before and after. Duplicate or ambiguous mappings require review. Do not clear a table to make an index succeed.

Android opens students.sqlite at version 8 and includes non-destructive upgrades. Test an encrypted copy from the school's oldest and newest phones. A failed upgrade should leave the original phone and backup available. Preserve the passphrase separately.

## SD or synchronization recovery

Preserve the complete card before repair. scans-v5.jsonl records recognitions, queue.jsonl holds attendance for upload, and slots.jsonl holds enrollment receipts. sync.pos and slots.pos are byte checkpoints. The uploader records malformed journal lines in queue-recovery.log before moving past them. A server rejection is kept for investigation. After a reset, acknowledged events can replay with the same event ID.

Compare raw events, eligible attendance, queue and server receipts. A power cut between raw append and queue append may leave a raw event requiring a staff correction. Record the reason in the audit trail. SD readback confirms the reopened file content. A physical power-interruption test is required for the chosen card and supply.

## Restore rehearsal

Use the offline restore command in Institutional-Drive.md to produce a separate database. Compare integrity, foreign keys, student and attendance counts, schema, roster assignments and a sample of attendance events. Start a staging backend without external OAuth access. Obtain owner approval before replacing any live database. Keep the production snapshot for rollback.

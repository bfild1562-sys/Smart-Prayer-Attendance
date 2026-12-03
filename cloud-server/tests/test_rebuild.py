import os
import sqlite3
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import device_api
import google_drive
import server
from tools.restore_database import restore
from cryptography.fernet import Fernet, InvalidToken

class ReleaseChecks(unittest.TestCase):
    def setUp(self):
        self.tmp=tempfile.TemporaryDirectory()
        self.db=server.connect(str(Path(self.tmp.name)/'live.sqlite'))
        server.init_db(self.db)
        self.db.executemany("INSERT INTO students VALUES(?,?,?,?,?,?,?)",[
            (f's{i}',f'A{i}',f'Student {i}','A','2026-01-01',1,i) for i in range(1,751)])
        self.db.execute("INSERT OR REPLACE INTO prayer_schedule VALUES('Asr','15:15','15:30','15:35',30,0)")
        device=device_api.create_device(self.db,'Test reader')
        self.device=device_api.device_auth(self.db,'Device '+device['device_key'])
    def tearDown(self):
        self.db.close()
        self.tmp.cleanup()
    def scan(self,slot,student):
        from datetime import datetime
        at=datetime(2026,11,25,15,20,tzinfo=device_api.ZONE)
        return dict(event_id=f'scan-event-{slot}',at_ms=int(at.timestamp()*1000),
                    slot=slot,student_id=student,mapping_version=2,confidence=155)
    def ingest(self,*rows):
        return device_api.accept_scans(self.db,self.device,list(rows))['events']
    def test_boundary_students_and_optional_finger(self):
        rows=self.ingest(self.scan(0,'s1'),self.scan(1498,'s750'),self.scan(1499,'s750'))
        self.assertEqual([r['status'] for r in rows],['PRESENT','PRESENT','ALREADY_MARKED'])
        self.assertTrue(self.ingest(self.scan(0,'s1'))[0]['duplicate'])
    def test_atomic_batch_on_invalid_layout(self):
        with self.assertRaises(ValueError):
            self.ingest(self.scan(0,'s1'),dict(self.scan(1499,'s750'),mapping_version=3))
        self.assertEqual(self.db.execute('SELECT COUNT(*) FROM attendance').fetchone()[0],0)
    def test_slot_reassignment(self):
        row=self.ingest(self.scan(0,'former-student'))[0]
        self.assertEqual(row['status'],'MAPPING_CHANGED')
        self.assertIsNone(row['student_id'])
    def test_early_session_end(self):
        row=self.scan(0,'s1')
        row['at_ms']+=16*60000
        self.assertEqual(self.ingest(row)[0]['status'],'NO_OPEN_SESSION')
    def test_all_roster_pages(self):
        first=device_api.config_page(self.db,0)
        numbers=[]
        for offset in range(0,750,12):
            page=device_api.config_page(self.db,offset)
            self.assertEqual(page['revision'],first['revision'])
            numbers.extend(s['fingerprint_number'] for s in page['students'])
        self.assertEqual(numbers,list(range(1,751)))
        self.db.execute("UPDATE students SET group_name='B' WHERE id='s750'")
        self.assertNotEqual(first['revision'],device_api.config_page(self.db,0)['revision'])
    def test_encrypted_database_restore(self):
        key=Fernet.generate_key()
        self.ingest(self.scan(1499,'s750'))
        with patch.dict(os.environ,SPA_TOKEN_KEY=key.decode()):
            encrypted=google_drive.encrypted_snapshot(self.db)
        archive=Path(self.tmp.name)/'backup'
        archive.write_bytes(encrypted)
        output=Path(self.tmp.name)/'recovered'
        with self.assertRaises(InvalidToken):restore(archive,output,Fernet.generate_key())
        restored=restore(archive,output,key)
        with sqlite3.connect(restored) as copy:
            self.assertEqual(copy.execute('SELECT COUNT(*) FROM students').fetchone()[0],750)
            self.assertEqual(copy.execute('SELECT student_id FROM attendance').fetchone()[0],'s750')
        with self.assertRaises(FileExistsError):restore(archive,output,key)
    def test_reader_receipt_replay_and_heartbeat(self):
        d=self.device
        event=dict(slot=1499,mapping_version=2,event_id='test-slot-123',student_id='s750',present=True)
        device_api.accept_reader_updates(self.db,d,[event])
        self.assertIn('s750',server.summary(self.db)['verified_students'])
        device_api.accept_reader_updates(self.db,d,[dict(event,event_id='delete-001',present=False),event])
        self.assertNotIn('s750',server.summary(self.db)['verified_students'])
        device_api.heartbeat(self.db,d,dict(sd=True,rtc=False,sensor=True,pending_bytes=100))
        self.assertEqual(tuple(self.db.execute('SELECT sd,rtc,sensor,pending_bytes FROM reader_health').fetchone()),(1,0,1,100))

    def test_lost_upload_reply_uses_same_drive_file(self):
        import hashlib
        import urllib.error
        remote={}
        def upload(access,name,data,file_id):
            if file_id in remote:
                raise urllib.error.HTTPError('https://www.googleapis.com',409,'exists',{},None)
            remote[file_id]=hashlib.md5(data).hexdigest()
            raise TimeoutError('simulated lost reply')
        def lookup(access,path):
            return {'ids':['one']} if 'generateIds' in path else {'id':'one','md5Checksum':remote['one']}
        with patch.dict(os.environ,SPA_TOKEN_KEY=Fernet.generate_key().decode()),patch.object(google_drive,'token',return_value='test'),patch.object(google_drive,'drive_get',side_effect=lookup),patch.object(google_drive,'upload_file',side_effect=upload):
            with self.assertRaises(TimeoutError):google_drive.backup(self.db)
            self.assertEqual(google_drive.backup(self.db)['file_id'],'one')
            self.assertTrue(google_drive.backup(self.db)['already_backed_up'])
        self.assertEqual(self.db.execute('SELECT COUNT(*) FROM drive_pending').fetchone()[0],0)

    def test_drive_checksum_gate(self):
        with patch.dict(os.environ,SPA_TOKEN_KEY=Fernet.generate_key().decode()),patch.object(google_drive,'token',return_value='test'),patch.object(google_drive,'drive_get',return_value={'ids':['x']}),patch.object(google_drive,'upload_file',return_value={'id':'x','md5Checksum':'different'}):
            with self.assertRaises(ValueError):google_drive.backup(self.db)
        self.assertEqual(self.db.execute('SELECT COUNT(*) FROM drive_backups').fetchone()[0],0)

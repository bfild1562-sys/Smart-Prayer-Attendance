"""Device-side attendance API for ESP32/R503Pro scanners.

The device records every scan on microSD before posting. Server preserves a
separate immutable scan event, computes the prayer's attendance window from
its own saved schedule, and never downgrades a PRESENT mark to RED_MARK.
"""
import hashlib, hmac, secrets, sqlite3, json, time
from datetime import datetime
from zoneinfo import ZoneInfo

ZONE = ZoneInfo('Asia/Colombo')

def create_schema(db):
    cols = {x[1] for x in db.execute('PRAGMA table_info(students)')}
    if 'fingerprint_number' not in cols:
        db.execute('ALTER TABLE students ADD COLUMN fingerprint_number INTEGER')
    db.executescript('''
    CREATE UNIQUE INDEX IF NOT EXISTS idx_fp_num ON students(fingerprint_number) WHERE fingerprint_number IS NOT NULL;
    CREATE TABLE IF NOT EXISTS devices(id TEXT PRIMARY KEY, name TEXT NOT NULL,
       key_hash TEXT NOT NULL UNIQUE, enabled INTEGER NOT NULL DEFAULT 1, last_seen INTEGER NOT NULL DEFAULT 0);
    CREATE TABLE IF NOT EXISTS device_scans(event_id TEXT PRIMARY KEY,device_id TEXT NOT NULL,
       sensor_slot INTEGER NOT NULL,confidence INTEGER NOT NULL,at_ms INTEGER NOT NULL,
       student_id TEXT,status TEXT NOT NULL,session_key TEXT,
       session_date TEXT,received_at INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS reader_slots(device_id TEXT NOT NULL, slot INTEGER NOT NULL, student_id TEXT NOT NULL, finger INTEGER NOT NULL, present INTEGER NOT NULL, PRIMARY KEY(device_id,slot));
    CREATE TABLE IF NOT EXISTS reader_updates(device_id TEXT NOT NULL, event_id TEXT NOT NULL, PRIMARY KEY(device_id,event_id));
    CREATE TABLE IF NOT EXISTS reader_health(device_id TEXT PRIMARY KEY, sd INTEGER NOT NULL, rtc INTEGER NOT NULL, sensor INTEGER NOT NULL, pending_bytes INTEGER NOT NULL, measured_at INTEGER NOT NULL);
    CREATE INDEX IF NOT EXISTS idx_scans_time ON device_scans(at_ms);
    ''')

    existing={row[1] for row in db.execute('PRAGMA table_info(device_scans)')}
    if 'mapping_version' not in existing:
        db.execute('ALTER TABLE device_scans ADD COLUMN mapping_version INTEGER')
    if 'local_status' not in existing:
        db.execute('ALTER TABLE device_scans ADD COLUMN local_status TEXT')

def _sha(s): return hashlib.sha256(s.encode('utf8')).hexdigest()

def create_device(db, name):
    if not isinstance(name,str) or not 2 <= len(name.strip()) <= 100:
        raise ValueError('Device name must be 2-100 characters')
    token=secrets.token_urlsafe(38);ident=secrets.token_hex(12)
    with db:
        db.execute('INSERT INTO devices(id,name,key_hash) VALUES(?,?,?)',(ident,name.strip(),_sha(token)))
    return dict(device_id=ident,device_key=token,message='Save this secret once; it is not shown again.')

def device_auth(db, header):
    if not header or not header.startswith('Device '): raise PermissionError('Device token required')
    digest=_sha(header[7:]); device=db.execute('SELECT * FROM devices WHERE key_hash=? AND enabled=1',(digest,)).fetchone()
    if not device: raise PermissionError('Invalid device credentials')
    db.execute('UPDATE devices SET last_seen=? WHERE id=?',(int(time.time()),device['id']))
    return device

def current_config(db):
    return dict(
        timezone='Asia/Colombo',server_time_ms=int(time.time()*1000),
        schedules=[dict(x) for x in db.execute('SELECT prayer,opens,deadline,ends,late_minutes,updated_at FROM prayer_schedule')],
        events=[dict(x) for x in db.execute('SELECT id,title,event_date,opens,deadline,ends,late_minutes,group_name FROM special_events WHERE active=1')],
        students=[dict(x) for x in db.execute('SELECT id,admission,name,group_name,fingerprint_number FROM students WHERE active=1 AND fingerprint_number IS NOT NULL')])

def config_page(db,offset):
    # A stable digest lets the reader discard an incomplete or mixed snapshot.
    config=current_config(db)
    config.pop('server_time_ms')
    students=sorted(config.pop('students'),key=lambda row:row['fingerprint_number'])
    raw=json.dumps([config,students],sort_keys=True,separators=(',',':')).encode()
    return dict(revision=hashlib.sha256(raw).hexdigest(),count=len(students),
                config=config if offset==0 else None,students=students[offset:offset+12])

def _minute(v):return int(v[:2])*60+int(v[3:])

def pick_session(db, at_ms, student, chosen=None):
    t=datetime.fromtimestamp(at_ms/1000,ZONE);day=t.strftime('%Y-%m-%d')
    minutes=t.hour*60+t.minute+ t.second/60
    candidates=[]
    for s in db.execute('SELECT prayer,opens,deadline,ends,late_minutes FROM prayer_schedule WHERE opens!=""'):
        start=_minute(s['opens']);normal=_minute(s['deadline']);finish=min(_minute(s['ends']), normal+s['late_minutes'])
        if start<=minutes<=finish:
            candidates.append((f'prayer:{s["prayer"]}', 'PRESENT' if minutes<=normal else 'RED_MARK'))
    for e in db.execute('SELECT * FROM special_events WHERE active=1 AND event_date=?',(day,)):
        if e['group_name'] and e['group_name'] != student['group_name']: continue
        start=_minute(e['opens']);normal=_minute(e['deadline']);finish=min(_minute(e['ends']), normal+e['late_minutes'])
        if start<=minutes<=finish:
            candidates.append((f'event:{e["id"]}', 'PRESENT' if minutes<=normal else 'RED_MARK'))
    if chosen:
        candidates=[(k,v) for k,v in candidates if k==chosen]
    if not candidates:return (None,None,day,'NO_OPEN_SESSION')
    if len(candidates)>1:return (None,None,day,'AMBIGUOUS_SESSION')
    k,v=candidates[0]
    return k,v,day,None

def accept_scans(db,device,events):
    if not isinstance(events,list) or not 1<=len(events)<=80: raise ValueError('Send 1-80 scan events')
    replies=[]
    with db:
        if not db.in_transaction:db.execute("BEGIN IMMEDIATE")
        for x in events:
            if not isinstance(x,dict):raise ValueError('Invalid scan event')
            ident=x.get('event_id');slot=x.get('slot');stamp=x.get('at_ms');score=x.get('confidence',0)
            if not isinstance(ident,str) or not 8<=len(ident)<=96:raise ValueError('Missing event ID')
            version=x.get('mapping_version',1)
            if type(version) is not int or version not in (1,2):raise ValueError('Unknown fingerprint mapping')
            lower,upper=(1,600) if version==1 else (0,1499)
            if type(slot) is not int or not lower<=slot<=upper:raise ValueError('Invalid fingerprint slot')
            if type(stamp) is not int or stamp<1_600_000_000_000 or stamp>int(time.time()*1000)+300_000:
                raise ValueError('Invalid device timestamp; check RTC/timezone')
            if type(score) is not int or score<0 or score>65535:raise ValueError('Invalid confidence')
            old=db.execute('SELECT status,student_id,device_id,sensor_slot,at_ms,confidence FROM device_scans WHERE event_id=?',(ident,)).fetchone()
            if old:
                if (old['device_id'],old['sensor_slot'],old['at_ms'],old['confidence'])!=(device['id'],slot,stamp,score):
                    raise ValueError('Event ID conflict')
                replies.append({'event_id':ident,'status':old['status'],'student_id':old['student_id'],'duplicate':True});continue
            num=(slot+1)//2 if version==1 else slot//2+1
            student=db.execute('SELECT * FROM students WHERE fingerprint_number=? AND active=1',(num,)).fetchone()
            day=datetime.fromtimestamp(stamp/1000,ZONE).strftime('%Y-%m-%d')
            session,status,day,note=(None,None,day,'UNMAPPED_FINGERPRINT') if not student else pick_session(db,stamp,student,x.get('session_key'))
            if 'student_id' in x and (not student or student['id']!=x['student_id']):
                student=None
                note='MAPPING_CHANGED'
            if student and not note:
                existing=db.execute('SELECT * FROM attendance WHERE student_id=? AND session_key=? AND session_date=?',
                          (student['id'],session,day)).fetchone()
                if existing:
                    status='ALREADY_MARKED'
                else:
                    db.execute('INSERT INTO attendance(id,student_id,session_key,session_date,status,source,changed_by,recorded_at,note) VALUES(?,?,?,?,?,?,?,?,?)',
                          (ident,student['id'],session,day,status,'FINGERPRINT',device['name'],stamp,'fingerprint slot '+str(slot)))
            else:
                status=note or 'NO_OPEN_SESSION'
            db.execute('INSERT INTO device_scans(event_id,device_id,sensor_slot,confidence,at_ms,student_id,status,session_key,session_date,received_at) VALUES(?,?,?,?,?,?,?,?,?,?)',
                       (ident,device['id'],slot,score,stamp,student['id'] if student else None,status,session,day,int(time.time()*1000)))
            db.execute('UPDATE device_scans SET mapping_version=?,local_status=? WHERE event_id=?',(version,x.get('status') if x.get('status') in ('PRESENT','RED_MARK') else None,ident))
            replies.append({'event_id':ident,'status':status,'student_id':student['id'] if student else None,
                            'student_name':student['name'] if student else None,'session_key':session,'duplicate':False})
    return {'events':replies}

def accept_reader_updates(db,device,events):
    if not isinstance(events,list) or not 1<=len(events)<=80:raise ValueError('Invalid update count')
    result=[]
    with db:
        if not db.in_transaction:db.execute('BEGIN IMMEDIATE')
        for event in events:
            if not isinstance(event,dict):raise ValueError('Invalid reader event')
            key=event.get('event_id')
            if not isinstance(key,str) or not 8<=len(key)<=96:raise ValueError('Invalid event ID')
            slot=event.get('slot')
            version=event.get('mapping_version')
            if type(slot)!=int or type(version)!=int or version not in (1,2):raise ValueError('Invalid slot mapping')
            i=slot-(1 if version==1 else 0)
            if not 0<=i<(600 if version==1 else 1500):raise ValueError('Invalid slot')
            present=event.get('present')
            owner=event.get('student_id')
            if type(present)!=bool or not isinstance(owner,str) or not owner:raise ValueError('Invalid enrollment record')
            if db.execute('INSERT OR IGNORE INTO reader_updates VALUES(?,?)',(device['id'],key)).rowcount:
                db.execute('INSERT OR REPLACE INTO reader_slots VALUES(?,?,?,?,?)',(device['id'],slot,owner,i%2+1,int(present)))
            result.append(dict(event_id=key))
    return dict(events=result)

def heartbeat(db,device,data):
    if any(type(data.get(k))!=bool for k in ('sd','rtc','sensor')):raise ValueError('Invalid hardware status')
    pending=data.get('pending_bytes')
    if type(pending)!=int or pending<0:raise ValueError('Invalid queue size')
    db.execute('INSERT OR REPLACE INTO reader_health VALUES(?,?,?,?,?,?)',
               (device['id'],data['sd'],data['rtc'],data['sensor'],pending,int(time.time())))
    return dict(received=True)

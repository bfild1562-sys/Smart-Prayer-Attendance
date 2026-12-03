"""Export a reader cache from a consistent, read-only central database."""
import argparse
import hashlib
import json
import sqlite3
from pathlib import Path

def prepare(database,output):
    db=sqlite3.connect(Path(database).resolve().as_uri()+'?mode=ro',uri=True)
    db.row_factory=sqlite3.Row
    try:
        db.execute('BEGIN')
        rows=[dict(s) for s in db.execute('SELECT id,admission,name,group_name,fingerprint_number FROM students WHERE active=1 AND fingerprint_number IS NOT NULL ORDER BY fingerprint_number')]
        schedules=[dict(s) for s in db.execute('SELECT prayer,opens,deadline,ends,late_minutes FROM prayer_schedule')]
        events=[dict(e) for e in db.execute('SELECT id,event_date,group_name,opens,deadline,ends,late_minutes FROM special_events WHERE active=1')]
    finally:
        db.close()
    def encode(v):return json.dumps(v,ensure_ascii=False,separators=(',',':'))
    if any(not 1<=s['fingerprint_number']<=750 for s in rows):raise ValueError('Unsupported fingerprint number')
    text=''.join(encode(s)+'\n' for s in rows)
    manifest=dict(count=len(rows),schedules=schedules,events=events,timezone='Asia/Colombo',roster='/offline-roster.jsonl')
    manifest['revision']=hashlib.sha256((text+encode(manifest)).encode()).hexdigest()
    if len(encode(manifest).encode())>8000:raise ValueError('Reduce the number of cached special events')
    directory=Path(output)
    directory.mkdir(mode=0o700,exist_ok=False)
    (directory/'offline-roster.jsonl').write_text(text,encoding='utf-8')
    (directory/'device.json').write_text(encode(manifest),encoding='utf-8')
    return len(rows)

if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('database')
    parser.add_argument('new_directory')
    args=parser.parse_args()
    print(f'Exported {prepare(args.database,args.new_directory)} active students.')

"""Restore an authenticated institution archive into a new, private directory."""
import argparse
import io
import os
import tempfile
import sqlite3
import zipfile
from pathlib import Path
from cryptography.fernet import Fernet

def restore(archive, directory, key):
    contents = Fernet(key).decrypt(Path(archive).read_bytes())
    with zipfile.ZipFile(io.BytesIO(contents)) as bundle:
        database = bundle.read('attendance.sqlite')
        with tempfile.TemporaryDirectory() as tmp:
            test_file = Path(tmp) / 'check.sqlite'
            test_file.write_bytes(database)
            db = sqlite3.connect(test_file)
            if db.execute('PRAGMA integrity_check').fetchall() != [('ok',)]:
                raise ValueError('Database integrity check failed')
            if db.execute('PRAGMA foreign_key_check').fetchone():
                raise ValueError('Database contains invalid references')
            db.close()
        directory = Path(directory)
        directory.mkdir(mode=0o700, exist_ok=False)
        for name in ('attendance.sqlite', 'attendance.csv', 'students.csv', 'prayer_schedule.csv'):
            with (directory / name).open('xb') as out:
                out.write(bundle.read(name))
    return directory / 'attendance.sqlite'

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('archive')
    parser.add_argument('new_directory')
    args = parser.parse_args()
    print(restore(args.archive,args.new_directory,os.environ['SPA_TOKEN_KEY'].encode()))

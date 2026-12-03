"""Run only on a disposable Android emulator. Exercise the packaged APK and SQLiteOpenHelper."""
import sqlite3
import subprocess
import tempfile
import time
from pathlib import Path

PACKAGE='lk.skilltech.prayer'
ACTIVITY=PACKAGE+'/.MainActivity'

def adb(*args,**options):
    return subprocess.run(['adb',*args],check=True,stdout=subprocess.PIPE,**options).stdout

def launch():
    adb('logcat','-c')
    adb('shell','am','force-stop',PACKAGE)
    adb('shell','am','start','-W','-n',ACTIVITY)
    for _ in range(40):
        logs=adb('logcat','-d','-s','SmartPrayerStartup','chromium','AndroidRuntime')
        if b'Rendered screen "login"' in logs:return
        time.sleep(1)
    print(logs.decode(errors='replace')[-8000:],flush=True)
    raise AssertionError('Login controls did not appear')

def main():
    assert adb('shell','getprop','ro.kernel.qemu').strip()==b'1'
    adb('shell','input','keyevent','KEYCODE_WAKEUP')
    adb('shell','wm','dismiss-keyguard')
    release=next(Path('android-client/build/outputs/apk/release').glob('*.apk'))
    adb('install','-r',str(release))
    launch()
    adb('shell','settings','put','system','accelerometer_rotation','0')
    adb('shell','settings','put','system','user_rotation','1')
    launch()
    adb('shell','am','force-stop',PACKAGE)
    launch()
    print('Signed release fresh startup, rotation and reopen passed',flush=True)
    # Run-as is enabled only for the companion debug build of the same sources.
    debug=next(Path('android-client/build/outputs/apk/debug').glob('*.apk'))
    previous=Path('build/previous-apk')
    if previous.is_dir():
        adb('uninstall',PACKAGE)
        adb('install',str(next(previous.glob('*.apk'))))
        adb('shell','am','start','-W','-n',ACTIVITY)
        for _ in range(20):
            result=subprocess.run(['adb','shell','run-as',PACKAGE,'test','-s','databases/students.sqlite'])
            if result.returncode==0:break
            time.sleep(1)
        else:raise AssertionError('Previous APK did not create its database')
        adb('shell','am','force-stop',PACKAGE)
        adb('install','-r',str(release))
        launch()
        print('Upgraded previous signed APK to release and rendered login',flush=True)
    adb('install','-r',str(debug))
    with tempfile.TemporaryDirectory() as tmp:
        for version in range(1,9):
            adb('shell','am','force-stop',PACKAGE)
            adb('shell','pm','clear',PACKAGE)
            path=Path(tmp)/f'v{version}.sqlite'
            with sqlite3.connect(path) as db:
                db.execute('CREATE TABLE students(id TEXT PRIMARY KEY, admission TEXT COLLATE NOCASE UNIQUE NOT NULL,name TEXT NOT NULL,group_name TEXT NOT NULL,enrolled TEXT NOT NULL,active INTEGER NOT NULL)')
                db.execute("INSERT INTO students VALUES('fixture','A-001','Example Student','G','2026-01-01',1)")
                if version>=4:
                    db.execute('ALTER TABLE students ADD COLUMN fingerprint_number INTEGER')
                    db.execute('UPDATE students SET fingerprint_number=73')
                db.execute('PRAGMA user_version='+str(version if version<8 else 7))
            adb('shell','run-as',PACKAGE,'mkdir','-p','databases')
            adb('exec-in','run-as',PACKAGE,'tee','databases/students.sqlite',input=path.read_bytes())
            launch()
            if version==8:
                adb('shell','am','force-stop',PACKAGE)
                launch() # reopen a database at actual v8
            adb('shell','am','force-stop',PACKAGE)
            result=Path(tmp)/f'result{version}.sqlite'
            result.write_bytes(adb('exec-out','run-as',PACKAGE,'cat','databases/students.sqlite'))
            if adb('shell','run-as',PACKAGE,'ls','databases').find(b'students.sqlite-wal')>=0:
                Path(str(result)+'-wal').write_bytes(adb('exec-out','run-as',PACKAGE,'cat','databases/students.sqlite-wal'))
            with sqlite3.connect(result) as db:
                assert db.execute('PRAGMA user_version').fetchone()==(8,)
                assert db.execute('SELECT id,admission,fingerprint_number FROM students').fetchone()==('fixture','A-001',73 if version>=4 else None)
            print('Emulator roster preservation fixture',version,'passed',flush=True)
if __name__=='__main__':main()

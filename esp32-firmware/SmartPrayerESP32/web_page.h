#pragma once
#include <Arduino.h>

// Web console HTML is isolated in a header so the Arduino .ino prototype
// preprocessor does not mistake JavaScript functions for C++ declarations.
const char PAGE[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>R503Pro — Live Fingerprint Console</title>
<style>
:root{font-family:system-ui,-apple-system,Segoe UI,Arial,sans-serif;color:#16283b;background:#eef3f9}
*{box-sizing:border-box}body{margin:0;padding:15px 11px}main{max-width:900px;margin:0 auto}
header{background:linear-gradient(110deg,#102d58,#145c99);color:#fff;border-radius:18px;padding:22px;margin-bottom:14px}
h1{font-size:24px;margin:0 0 6px}header p{margin:0;opacity:.83;font-size:13px}
.card{background:#fff;border:1px solid #dce6f0;border-radius:16px;margin:13px 0;padding:17px;box-shadow:0 5px 15px #233e5908}
h2{font-size:17px;margin:0 0 10px}.muted{font-size:12px;color:#536b80;line-height:1.6}
.stats{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:8px}.stat{background:#f0f5fa;border-radius:10px;padding:11px}
.stat span{font-size:11px;color:#526b84;display:block;margin-bottom:4px}.stat strong{font-size:19px}
button,.linkbtn{display:inline-flex;justify-content:center;align-items:center;min-height:44px;border:0;border-radius:10px;padding:10px 13px;background:#176eae;color:#fff;font:inherit;font-size:13px;font-weight:700;cursor:pointer;text-decoration:none}
button:disabled{opacity:.45;cursor:not-allowed}.green{background:#147751}.red{background:#b84250}.gray{background:#526c86}
.buttons{display:flex;flex-wrap:wrap;gap:9px;margin:11px 0}.buttons>*{flex:1 1 155px}
.live{background:#0e2237;color:#f1f7ff;border-radius:13px;padding:16px;display:flex;flex-wrap:wrap;align-items:center;gap:14px}
.scanicon{height:66px;width:66px;display:grid;place-items:center;font-size:42px;background:#193e5c;border-radius:13px}
.big{font-size:30px;font-weight:800;line-height:1.15}.hint{font-size:12px;color:#b9cde2;margin-top:3px}
.tag{display:inline-block;border-radius:999px;background:#22476e;padding:5px 10px;font-size:11px;font-weight:650}
.good{color:#56e7ab}.bad{color:#ff9e9e}.notice{padding:10px;border-radius:9px;background:#fff5dd;color:#795417;font-size:12px}
label{display:block;font-size:13px;font-weight:700;margin-bottom:6px}input{width:100%;max-width:230px;padding:11px;border:1px solid #bacbdc;border-radius:9px;font:inherit}
#status{white-space:pre-wrap;padding:13px;border-radius:10px;background:#e8f3ff;font-weight:650;color:#1b567a;line-height:1.6;min-height:61px}
#status.ok{background:#def7e9;color:#116447}#status.error{background:#ffe9e9;color:#952739}
.progress{height:9px;background:#e5eef6;border-radius:99px;overflow:hidden;margin:12px 0 7px}#bar{height:100%;width:0;background:#208bbe;transition:width .25s}
.smallrow{display:flex;gap:12px;justify-content:space-between;flex-wrap:wrap;font-size:12px;color:#5a7087}
.scroll{overflow:auto;max-height:365px;border:1px solid #dbe7f0;border-radius:11px}
table{border-collapse:collapse;width:100%;min-width:570px;font-size:12px}th,td{padding:10px 9px;text-align:left;border-bottom:1px solid #edf2f7}th{position:sticky;top:0;background:#f3f7fb;color:#47627d}
tr:first-child td{background:#f8fbff}.pill{border-radius:6px;padding:3px 7px;font-weight:700;font-size:11px}
.pill.match{background:#daf9e9;color:#146441}.pill.unknown,.pill.error{background:#ffe5e5;color:#9b2836}.pill.enrolled{background:#e4eafd;color:#284c9b}
footer{text-align:center;color:#61758a;font-size:11px;margin:19px}
@media(max-width:520px){body{padding:9px}header{padding:18px}h1{font-size:21px}.card{padding:13px}.stats .stat strong{font-size:16px}.big{font-size:26px}}
</style>
</head>
<body><main>
<header><h1>Fingerprint Attendance Console</h1><p>R503Pro · ESP32 · 750 Students · AutoEnroll 6+6 · AutoIdentify</p></header>
<section class="card"><div class="stats">
<div class="stat"><span>Sensor</span><strong id="connection">Checking</strong></div>
<div class="stat"><span>Stored templates</span><strong id="stored">–</strong></div>
<div class="stat"><span>Capacity</span><strong id="capacity">–</strong></div>
</div></section>
<section class="card" id="rapid-card">
<h2>⚡ Rapid recognition test</h2>
<p class="muted">Tap Start once. Each student touches the reader, lifts their finger, and the sensor automatically becomes ready for the next student. No webpage button needed between students.</p>
<div class="buttons"><button class="green" id="rapidStart" onclick="rapid('start')">▶ Start continuous scanning</button><button class="red" id="rapidStop" onclick="rapid('stop')" disabled>■ Stop</button></div>
<div class="live">
<div class="scanicon">◎</div>
<div style="flex:1;min-width:160px"><span id="rapidTag" class="tag">INACTIVE</span><div class="big" id="lastResult">Ready</div><div class="hint" id="lastDetail">Start continuous scanning to test multiple students.</div></div>
</div>
<div class="stats" style="margin-top:11px">
<div class="stat"><span>Matches this session</span><strong id="rMatch">0</strong></div>
<div class="stat"><span>Unrecognized</span><strong id="rFail">0</strong></div>
<div class="stat"><span>Total scans</span><strong id="rTotal">0</strong></div>
</div>
</section>
<section class="card">
<h2>Fingerprint enrollment</h2>
<label for="studentIndex">Student fingerprint number (1–750)</label>
<input id="studentIndex" type="text" inputmode="numeric" placeholder="Enter student's index number" autocomplete="off">
<input id="student" type="hidden">
<div id="studentInfo" class="notice">Enter the student fingerprint number assigned in the Android app.</div>
<label style="display:flex;align-items:center;gap:9px;margin-top:14px">
<input id="secondaryToggle" type="checkbox" style="width:20px;height:20px">
Enable secondary fingerprint (a different finger)
</label>
<p class="muted">Disabled: register primary only (6 samples). Enabled: register primary, then ask for the student's other finger (6 more samples). This setting is saved on this ESP32.</p>
<div class="buttons"><button id="enroll" onclick="action('enroll')">Start enrollment</button><button id="scan" class="gray" onclick="action('scan')">One-shot scan</button><button id="del" class="red" onclick="action('delete')">Delete both fingerprints</button><button id="cancel" class="gray" onclick="action('cancel')" disabled>Cancel</button></div>
<div class="notice">Primary logical slots: 1–750. Secondary logical slots: 751–1500. Duplicate-finger checking prevents registering the same finger twice.</div>
</section>
<section class="card">
<h2>Live sensor status</h2><div id="status">Connecting…</div>
<div class="progress"><div id="bar"></div></div>
<div class="smallrow"><span id="templateProgress">Template –</span><span id="scanProgress">0 / 12 scans</span></div>
</section>
<section class="card">
<h2>Live recognition log</h2><p class="muted">Most recent entries at the top. Time column is since ESP32 startup (not clock time). Process ms begins after the capture-progress packet. Up to 350 entries are held in RAM; export before restarting or power loss.</p>
<div class="buttons"><button onclick="downloadCsv()" class="gray">⬇ Export test CSV</button><button onclick="downloadAttendance()" class="green">⬇ Download saved attendance</button><button class="gray" onclick="clearLog()">Clear test log</button></div>
<div class="scroll"><table><thead><tr><th>Uptime</th><th>Result</th><th>Student ID</th><th>Slot</th><th>Score</th><th>Process (ms)</th></tr></thead><tbody id="logBody"><tr id="empty"><td colspan="6">No scans recorded yet.</td></tr></tbody></table></div>
</section>
<section class="card"><h2>Test buzzer sounds</h2><div class="buttons"><button class="gray" onclick="testSound('capture')">Scan chirp</button><button class="gray" onclick="testSound('success')">Success</button><button class="gray" onclick="testSound('fail')">Failure</button><button class="gray" onclick="testSound('register')">Registration melody</button></div></section>
<footer>Connect your phone to Wi-Fi <b>SmartPrayer-Device</b> (password: <b>PrayerDevice26</b>). Open <b>http://192.168.4.1</b>. Attendance records are saved on the SD card and can be downloaded as JSONL.</footer>
<script>
let busy=false,lastSeq=0,fetchingLog=false,settingsLoaded=false;
let deviceUser='',devicePassword='';
function getDeviceLogin(){
 if(!deviceUser)deviceUser=prompt('Device username (default: admin):')||'';
 if(!devicePassword)devicePassword=prompt('Device password (shown in Serial Monitor):')||'';
 return deviceUser!=='' && devicePassword!=='';
}
function adminHeaders(){getDeviceLogin();return {'X-Device-User':deviceUser,'X-Device-Password':devicePassword};}

const $=id=>document.getElementById(id);
// Android app may open this console with ?student=<internal fingerprint number>.
const requestedStudent=new URLSearchParams(location.search).get('student');
async function lookupStudent(byInternal=false){
 const value=byInternal?$('student').value:$('studentIndex').value.trim();
 if(!value)return;
 const url='/student-lookup?'+(byInternal?'student_id=':'index=')+encodeURIComponent(value);
 try{
  const r=await fetch(url,{headers:adminHeaders(),cache:'no-store'}),data=await r.json();
  if(!r.ok||!data.ok){$('student').value='';$('studentInfo').textContent=data.error||'Student not found in roster.';return;}
  const st=data.student;$('student').value=st.fingerprint_number;
  $('studentIndex').value=st.admission;
  $('studentInfo').textContent=st.name+' · '+st.group_name+' · Internal ID '+st.fingerprint_number;
 }catch(e){$('studentInfo').textContent='Could not look up student. Check device connection.'}
}
$('studentIndex').addEventListener('change',()=>lookupStudent(false));
$('studentIndex').addEventListener('keydown',e=>{if(e.key==='Enter'){e.preventDefault();lookupStudent(false)}});
if(requestedStudent && /^(?:[1-9]|[1-9][0-9]{0,2}|750)$/.test(requestedStudent)){
 $('student').value=requestedStudent;lookupStudent(true);
}
function fmtTime(ms){let s=Math.floor(ms/1000);const h=Math.floor(s/3600);s%=3600;return h.toString().padStart(2,'0')+':'+Math.floor(s/60).toString().padStart(2,'0')+':'+(s%60).toString().padStart(2,'0')}
async function refresh(){
 try{
  const r=await fetch('/status',{cache:'no-store'}),s=await r.json();
  $('connection').textContent=s.connected?'Connected'+(s.finger_touch?' · TOUCH':' · NO TOUCH'):'Offline';$('stored').textContent=s.stored;$('capacity').textContent=s.capacity||'–';
  if(!settingsLoaded){$('secondaryToggle').checked=!!s.secondary_enabled;settingsLoaded=true;}
  const st=$('status');st.textContent=s.message;st.className=s.style;
  $('templateProgress').textContent='Template '+s.template+' / '+(s.total_scans/6);$('scanProgress').textContent=s.completed+' / '+s.total_scans+' captures';$('bar').style.width=(s.completed/s.total_scans*100)+'%';
  $('rMatch').textContent=s.rapid_matches;$('rFail').textContent=s.rapid_failures;$('rTotal').textContent=s.rapid_matches+s.rapid_failures;
  $('rapidTag').textContent=s.rapid?'SCANNING ACTIVE':'INACTIVE';
  $('rapidTag').style.background=s.rapid?'#116e53':'#22476e';
  if(s.last_kind===1){$('lastResult').textContent='Student '+s.matched_student;$('lastResult').className='big good';$('lastDetail').textContent='Matched slot '+s.matched_slot+' · confidence '+s.confidence+' · '+s.search_ms+' ms after capture'}
  else if(s.last_kind===2){$('lastResult').textContent='Unknown finger';$('lastResult').className='big bad';$('lastDetail').textContent='No matching student. Remove finger and retry.'}
  else if(s.last_kind===4){$('lastResult').textContent='Scan error';$('lastResult').className='big bad';$('lastDetail').textContent='Check the sensor and try again.'}
  else{$('lastResult').textContent=s.rapid?'Waiting for finger…':'Ready';$('lastResult').className='big';$('lastDetail').textContent='Last recognized student will appear here.'}
  busy=s.busy;
  for(const n of ['enroll','scan','del'])$(n).disabled=busy||!s.connected||s.rapid;
  $('cancel').disabled=!busy||s.rapid;
  $('rapidStart').disabled=busy||!s.connected||s.rapid;
  $('rapidStop').disabled=!s.rapid;
 }catch(e){$('status').textContent='Disconnected from ESP32. Check Wi-Fi connection.'}
}
async function action(name){
 const id=$('student').value;
 if((name==='enroll'||name==='delete')&&!id){alert('Enter a valid student index number and wait for the student name.');return;}
 const secondary=$('secondaryToggle').checked;
 if(name==='enroll'&&!confirm('Register '+$('studentInfo').textContent+' using '+(secondary?'up to 12 captures: primary + DIFFERENT secondary finger (only 6 if primary is already registered)':'6 captures: primary finger only')+'? Existing fingerprints will not be overwritten.'))return;
 if(name==='delete'&&!confirm('Delete BOTH fingerprint slots for '+$('studentInfo').textContent+'?'))return;
 try{const r=await fetch('/'+name,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded',...adminHeaders()},body:'student='+encodeURIComponent(id)});if(!r.ok)alert(await r.text())}catch(e){alert('Could not contact ESP32')}
 await refresh();
}
$('secondaryToggle').addEventListener('change',async()=>{
 try{
  const body='enabled='+($('secondaryToggle').checked?'1':'0');
  const r=await fetch('/settings/secondary',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded',...adminHeaders()},body});
  if(!r.ok){alert(await r.text());settingsLoaded=false;await refresh();}
 }catch(e){alert('Could not save secondary fingerprint setting.');settingsLoaded=false;}
});
async function rapid(which){
 try{const r=await fetch('/rapid/'+which,{method:'POST',headers:adminHeaders()});if(!r.ok)alert(await r.text())}catch(e){alert('Could not contact ESP32')}
 await refresh();
}
async function testSound(type){try{const r=await fetch('/beep?type='+type,{method:'POST',headers:adminHeaders()});if(!r.ok)alert(await r.text())}catch(e){alert('Buzzer test connection error')}}
async function downloadAttendance(){
 try{
  const r=await fetch('/attendance.jsonl',{headers:adminHeaders()});
  if(!r.ok)throw Error(await r.text());
  const b=await r.blob(),url=URL.createObjectURL(b),a=document.createElement('a');
  a.href=url;a.download='smart_prayer_attendance.jsonl';a.click();URL.revokeObjectURL(url);
 }catch(e){alert('Could not download saved attendance: '+e.message)}
}
async function downloadCsv(){try{const r=await fetch('/logs.csv',{headers:adminHeaders()});if(!r.ok)throw Error(await r.text());const b=await r.blob(),url=URL.createObjectURL(b),a=document.createElement('a');a.href=url;a.download='fingerprint_log.csv';a.click();URL.revokeObjectURL(url);}catch(e){alert(e.message)}}
async function clearLog(){if(!confirm('Clear all temporary test logs?'))return;const r=await fetch('/logs/clear',{method:'POST',headers:adminHeaders()});if(r.ok){$('logBody').innerHTML='<tr id="empty"><td colspan="6">No scans recorded yet.</td></tr>';lastSeq=0;}};
const kinds={1:['MATCH','match'],2:['UNKNOWN','unknown'],3:['ENROLLED','enrolled'],4:['ERROR','error']};
async function refreshLog(){
 if(fetchingLog)return;fetchingLog=true;
 try{
  const r=await fetch('/logs?after='+lastSeq,{cache:'no-store'});if(!r.ok)return;
  const data=await r.json();
  for(const a of data.items){
   const [seq,uptime,kind,sid,slot,score,duration]=a;
   if(seq<=lastSeq)continue;lastSeq=seq;
   const empty=$('empty');if(empty)empty.remove();
   const tr=document.createElement('tr');const type=kinds[kind]||['ERROR','error'];
   const cells=[fmtTime(uptime),type[0],sid||'–',slot||'–',score||'–',duration];
   cells.forEach((v,i)=>{const td=document.createElement('td');if(i===1){const span=document.createElement('span');span.className='pill '+type[1];span.textContent=v;td.appendChild(span)}else td.textContent=v;tr.appendChild(td)});
   $('logBody').prepend(tr);
  }
  while($('logBody').rows.length>85)$('logBody').deleteRow(85);
  if(data.more)setTimeout(refreshLog,100);
 }catch(e){}finally{fetchingLog=false;}
}
refresh();refreshLog();setInterval(refresh,450);setInterval(refreshLog,950);
</script>
</main></body></html>
)rawliteral";

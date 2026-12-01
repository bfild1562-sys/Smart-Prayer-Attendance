'use strict';
/* All data-changing actions use the Android SQLite bridge. No external workspace URL. */
const root=document.querySelector('#main');
const toast=document.querySelector('#msg');
let page='login',auth=null,people=[],schedules=[],events=[],timer=null,toastTimer=null;
let scheduleMonitorTimer=null,scheduleMonitorBusy=false,scannerAutoManaged=false,scannerAutoKey='';
let deviceAttendanceTimer=null,deviceAttendanceBusy=false;
let scannerLastCheck=0,scannerLastConnectRequest=0,scannerUiState='unknown',scannerUiDetail='Checking ESP32 connection…';
let editStudent=null,editEvent=null,lastInvite='',reportMonth='',reportFilter='',logFrom='',logTo='',markDay='';
let centralInvite='',centralFeedback='',newDeviceKey='';
const PRAYERS=['Fajr','Dhuhr','Asr','Maghrib','Isha'];
const icons={dashboard:'◫',students:'♙',mark:'✓',schedule:'◷',events:'✧',reports:'▤',staff:'♙',cloud:'☁',settings:'⚙'};
const esc=x=>String(x??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const api=(name,details={})=>{let result=JSON.parse(Phone.call(name,JSON.stringify(details)));if(result.error)throw Error(result.error);return result.data;};
const showToast=s=>{toast.textContent=s;clearTimeout(toastTimer);toastTimer=setTimeout(()=>toast.textContent='',4100);};
const today=()=>new Intl.DateTimeFormat('en-CA',{timeZone:'Asia/Colombo',year:'numeric',month:'2-digit',day:'2-digit'}).format(new Date());
const monthNow=()=>today().slice(0,7);
const formatDate=d=>{if(!d)return '—';const [y,m,da]=d.split('-');return `${da}/${m}/${y}`;};
const pad=n=>String(n).padStart(2,'0');
const toMin=t=>{if(!t)return NaN;let p=t.split(':').map(Number);return p[0]*60+p[1];};
const toHHMM=n=>{let v=(n%1440+1440)%1440;return `${pad(Math.floor(v/60))}:${pad(v%60)}`;};
const human=t=>{if(!t)return 'Not set';let v=toMin(t);return `${Math.floor(v/60)%12||12}:${pad(v%60)} ${v<720?'AM':'PM'}`;};
const clockNow=()=>{let p=new Intl.DateTimeFormat('en-GB',{timeZone:'Asia/Colombo',hour:'2-digit',minute:'2-digit',second:'2-digit',hour12:false}).format(new Date()).split(':').map(Number);return p[0]*3600+p[1]*60+p[2];};
const dateText=m=>new Date(m).toLocaleString('en-GB',{timeZone:'Asia/Colombo',day:'2-digit',month:'short',hour:'2-digit',minute:'2-digit'});
const number=(n)=>Number(n||0).toLocaleString('en-US');
const badge=(s)=>`<span class="pill ${s==='PRESENT'?'ok':s==='RED_MARK'?'red':s==='ABSENT'?'red':s==='EXCUSED'?'warn':s==='NOT_RECORDED'?'gray':'gray'}">${esc(String(s).replaceAll('_',' '))}</span>`;
const button=(title,act,opts={})=>`<button type="button" class="btn ${opts.style||''} ${opts.small?'smallbtn':''}" data-act="${esc(act)}" ${opts.id?`data-id="${esc(opts.id)}"`:''}>${esc(title)}</button>`;
const field=(label,name,value='',type='text',opts='')=>`<label class="field">${esc(label)}<input name="${esc(name)}" type="${type}" value="${esc(value)}" ${opts}></label>`;
const selectField=(label,name,items,value='',extra='')=>`<label class="field">${esc(label)}<select name="${name}" ${extra}>${items.map(i=>{let v=typeof i==='string'?i:i.value,txt=typeof i==='string'?i:i.label;return `<option value="${esc(v)}" ${String(v)===String(value)?'selected':''}>${esc(txt)}</option>`;}).join('')}</select></label>`;
const empty=(s)=>`<div class="empty">${esc(s)}</div>`;
function clearTicker(){if(timer){clearInterval(timer);timer=null;}}
function refreshData(){auth=api('state');if(auth.unlocked){people=api('list');schedules=api('schedules');events=api('events');}}
function layout(name,subtitle,content){
 clearTicker();page=name;
 const tabs=[['dashboard','Home'],['students','Students'],['mark','Mark'],['schedule','Prayers'],['events','Events'],['reports','Reports']];if(auth.admin)tabs.push(['staff','Staff']);tabs.push(['cloud','Cloud']);tabs.push(['settings','Settings']);
 root.innerHTML=`<div class="topbar"><div><div class="brand"><img class="brand-icon" src="mosque.png" alt=""> Smart Prayer</div><small>Attendance management</small></div><span class="pill">${esc(auth.username)}${auth.admin?' · Admin':''}</span></div>`+
 `<nav class="nav" aria-label="Main sections">${tabs.map(([k,v])=>`<button type="button" class="${k===name?'active':''}" data-act="${k}">${v}</button>`).join('')}</nav>`+
 `<div class="shell"><div class="page-intro"><div class="eyebrow">Smart Prayer / ${esc(name)}</div><h1>${esc(name==='schedule'?'Prayer schedules':name==='mark'?'Manual attendance':name==='settings'?'Device & settings':name==='dashboard'?'Dashboard':name==='students'?'Student register':name==='events'?'Special events':name==='reports'?'Reports & logs':name==='cloud'?'Central staff & sync':'Staff management')}</h1><p>${esc(subtitle)}</p></div>${content}</div>`;
}
function access(mode='login'){
 clearTicker();page='login';auth=api('state');if(auth.unlocked){refreshData();dashboard();return;}
 const bootstrap=!!auth.first;
 const heading=bootstrap?'First staff setup':'Staff login';
 const instruction='Enter a staff username to open Smart Prayer. This TEST build does not ask for a password. A new username is added automatically on this phone.';
 root.innerHTML=`<div class="auth-bg"><div class="auth-top"><div class="eyebrow" style="color:#bbd5f7">STAFF ONLY · TEST ACCESS</div><h1><img class="brand-icon" src="mosque.png" alt=""> Smart Prayer Attendance</h1><p>Local attendance and student records.</p></div><div class="auth-card"><h2>${heading}</h2><p>${instruction}</p><form id="login">`+
 field('Staff username','username','','text','required maxlength="60" autocomplete="username" autocapitalize="none"')+
 '<label class="remember"><input type="checkbox" name="remember" checked> Keep me signed in on this device</label>'+
 '<button class="btn wide" type="submit">Enter app</button></form></div></div>';
}
function phase(s,now=clockNow()){
 if(!s.opens||!s.deadline||!s.ends)return {kind:'unset',label:'SCHEDULE NOT SET',left:0};
 const start=toMin(s.opens)*60,normal=toMin(s.deadline)*60,final=(toMin(s.deadline)+Number(s.late_minutes))*60;
 if(now<start)return {kind:'upcoming',label:'OPENS IN',left:start-now};
 if(now<=normal)return {kind:'open',label:'NORMAL ATTENDANCE CLOSES IN',left:normal-now};
 if(now<=final&&Number(s.late_minutes)>0)return {kind:'late',label:'RED MARK CLOSES IN',left:final-now};
 return {kind:'closed',label:'FINGERPRINT WINDOW CLOSED',left:0};
}
function hhmmss(t){t=Math.max(0,Math.ceil(t));return `${pad(Math.floor(t/3600))}:${pad(Math.floor(t%3600/60))}:${pad(t%60)}`;}

function activeFingerprintSession(now=clockNow()){
 const day=today(),candidates=[];
 schedules.forEach(s=>{
  const ph=phase(s,now);
  if(['open','late'].includes(ph.kind))
   candidates.push({key:'prayer:'+s.prayer+':'+day,label:s.prayer,opens:s.opens,phase:ph});
 });
 events.forEach(ev=>{
  if(Number(ev.active)!==1||ev.event_date!==day)return;
  const ph=phase(ev,now);
  if(['open','late'].includes(ph.kind))
   candidates.push({key:'event:'+ev.id+':'+day,label:ev.title,opens:ev.opens,phase:ph});
 });
 candidates.sort((a,b)=>toMin(a.opens)-toMin(b.opens));
 return candidates.length?candidates[0]:null;
}
function setScannerPanel(state,detail){
 scannerUiState=state;scannerUiDetail=detail;
 if(page!=='dashboard')return;
 const badgeNode=document.querySelector('#fingerprint-scanner-badge');
 const detailNode=document.querySelector('#fingerprint-scanner-detail');
 const systemNode=document.querySelector('#device-system-status');
 if(badgeNode){
  badgeNode.textContent=state==='ready'?'SCANNER READY':state==='starting'?'STARTING':state==='waiting'?'WAITING':state==='error'?'NOT READY':'CHECKING';
  badgeNode.className='pill '+(state==='ready'?'ok':state==='error'?'red':'warn');
 }
 if(detailNode)detailNode.textContent=detail;
 if(systemNode){
  systemNode.textContent=state==='ready'?'Connected · scanning ready':state==='error'?'Not ready · '+detail:state==='starting'?'Starting scanner…':'Waiting · '+detail;
  systemNode.className='pill '+(state==='ready'?'ok':state==='error'?'red':'warn');
 }
}
function requestScheduleDeviceConnection(){
 const now=Date.now();
 if(now-scannerLastConnectRequest<120000)return;
 scannerLastConnectRequest=now;
 try{
  api('deviceConnectAuto');
  setScannerPanel('waiting','Requesting SmartPrayer-Device Wi-Fi. Approve the Android connection prompt when it appears.');
 }catch(err){setScannerPanel('error','Could not request ESP32 Wi-Fi: '+err.message);}
}
function syncAttendanceScanner(force=false){
 if(scheduleMonitorBusy||!auth||!auth.unlocked)return;
 const now=Date.now();
 const session=activeFingerprintSession();
 // Keep network/status checks infrequent; the prayer transition itself is
 // checked on every monitor pass so a saved start time is not missed.
 if(!session){
  if(scannerAutoManaged){
   scheduleMonitorBusy=true;
   try{
    const status=api('deviceStatus');
    if(status.rapid){
     api('deviceScanStop');
     setScannerPanel('waiting','Prayer fingerprint window closed. Scanner stop requested.');
    }else{
     setScannerPanel(status.connected?'waiting':'error',status.connected?'Waiting for the next prayer time.':'ESP32 disconnected after the prayer window.');
    }
    scannerAutoManaged=false;scannerAutoKey='';
   }catch(err){
    setScannerPanel('error','Could not stop/check the ESP32 scanner: '+err.message);
    // Do not loop a stop request on every 5-second pass after a network loss.
    scannerAutoManaged=false;scannerAutoKey='';
   }finally{scannerMonitorRelease();}
   return;
  }
  if(!force&&now-scannerLastCheck<20000)return;
  scannerLastCheck=now;scheduleMonitorBusy=true;
  try{
   const status=api('deviceStatus');
   if(status.rapid)setScannerPanel('ready','Continuous fingerprint scanning is already running.');
   else if(status.connected)setScannerPanel('waiting','ESP32 connected. Waiting for the next saved prayer or event opening time.');
   else setScannerPanel('error','ESP32 is connected over Wi-Fi, but the R503Pro sensor is not responding.');
  }catch(err){
   setScannerPanel('waiting','Connecting to the ESP32 is required before the next prayer.');
   requestScheduleDeviceConnection();
  }finally{scannerMonitorRelease();}
  return;
 }

 if(!force&&now-scannerLastCheck<1000)return;
 scannerLastCheck=now;scheduleMonitorBusy=true;
 try{
  const status=api('deviceStatus');
  if(!status.connected){
   scannerAutoManaged=false;scannerAutoKey='';
   setScannerPanel('error',session.label+' has started, but the R503Pro is not responding. Check sensor power and ESP32 status.');
   return;
  }
  if(status.rapid){
   scannerAutoManaged=true;scannerAutoKey=session.key;
   setScannerPanel('ready',session.label+' is active. Place each student’s finger on the R503Pro. The scanner will stop when the final RED MARK window closes.');
   return;
  }
  if(status.busy){
   setScannerPanel('waiting','R503Pro is finishing another operation. The app will start attendance scanning automatically when it becomes idle.');
   return;
  }
  setScannerPanel('starting',session.label+' has started. Activating the fingerprint reader…');
  api('deviceScanStart');
  const confirmed=api('deviceStatus');
  if(!confirmed.connected||!confirmed.rapid)
   throw Error(confirmed.message||'The ESP32 did not confirm that fingerprint scanning started.');
  scannerAutoManaged=true;scannerAutoKey=session.key;
  setScannerPanel('ready',session.label+' is active. Place each student’s finger on the R503Pro. The scanner will stop when the final RED MARK window closes.');
 }catch(err){
  const message=String(err.message||err);
  if(/wifi|connect|network|192\.168\.4\.1/i.test(message)){
   setScannerPanel('waiting',session.label+' has started, but the ESP32 Wi-Fi is not connected. Approve the Android Wi-Fi prompt.');
   requestScheduleDeviceConnection();
  }else if(/no templates|enroll at least one|no templates stored/i.test(message)){
   setScannerPanel('error','ESP32 is connected, but no fingerprints are registered yet. Register student fingerprints first.');
  }else{
   setScannerPanel('error',session.label+' scanner could not start: '+message);
  }
 }finally{scannerMonitorRelease();}
}
function scannerMonitorRelease(){scheduleMonitorBusy=false;}
function syncDeviceAttendance(force=false){
 if(deviceAttendanceBusy||!auth||!auth.unlocked||!auth.admin)return;
 deviceAttendanceBusy=true;
 try{
  const result=api('deviceImport');
  const marked=Number(result.attendance_marked||0);
  const newEvents=Number(result.new_events||0);
  if(marked>0){showToast(marked+' fingerprint attendance record'+(marked===1?'':'s')+' imported automatically.');}
  // Refresh even when a journal event was imported but could not yet be mapped
  // to a session. The dashboard then reflects the current local attendance DB.
  if(page==='dashboard'&&(marked>0||newEvents>0))dashboard();
 }catch(err){
  const message=String(err.message||err);
  // An empty SD journal is normal before the first fingerprint scan. Keep
  // polling quietly while disconnected or while the device is unavailable.
  if(!/HTTP 404|No attendance records yet|ESP32 Wi-Fi is not connected|network is unavailable/i.test(message)){
   scannerUiDetail='Attendance sync will retry automatically: '+message;
  }
 }finally{deviceAttendanceBusy=false;}
}
function ensureScheduleMonitor(){
 if(!scheduleMonitorTimer){
  syncAttendanceScanner(true);
  scheduleMonitorTimer=setInterval(()=>syncAttendanceScanner(false),1000);
 }
 if(!deviceAttendanceTimer){
  syncDeviceAttendance(true);
  deviceAttendanceTimer=setInterval(()=>syncDeviceAttendance(false),3000);
 }
}
function stopScheduleMonitor(){
 if(scheduleMonitorTimer){clearInterval(scheduleMonitorTimer);scheduleMonitorTimer=null;}
 if(deviceAttendanceTimer){clearInterval(deviceAttendanceTimer);deviceAttendanceTimer=null;}
 if(scannerAutoManaged){
  try{const status=api('deviceStatus');if(status.rapid)api('deviceScanStop');}catch(e){}
 }
 scannerAutoManaged=false;scannerAutoKey='';scheduleMonitorBusy=false;
}
function dashboard(){
 refreshData();const o=api('overview');let by={};for(const n of o.counts){let k=n.session_key;(by[k]??={})[n.status]=Number(n.amount);}
 const now=clockNow();const ready=[...schedules.filter(s=>s.opens).map(s=>({...s,label:s.prayer,sessionType:'prayer',ph:phase(s,now)})),...events.filter(ev=>Number(ev.active)===1&&ev.event_date===today()&&ev.opens).map(ev=>({...ev,label:ev.title,sessionType:'event',ph:phase(ev,now)}))].sort((a,b)=>toMin(a.opens)-toMin(b.opens));const active=ready.find(s=>['open','late'].includes(s.ph.kind));const next=active||ready.find(s=>s.ph.kind==='upcoming');
 const present=Object.values(by).reduce((n,r)=>n+(r.PRESENT||0),0),late=Object.values(by).reduce((n,r)=>n+(r.RED_MARK||0),0);
 const recent=api('attendanceList',{from:o.day,to:o.day,limit:2000});const selected=active||next;const selectedKey=selected?(selected.sessionType==='event'?'event:'+selected.id:'prayer:'+selected.prayer):'';const presentStudents=recent.filter(r=>(!selectedKey||r.session_key===selectedKey)&&['PRESENT','RED_MARK'].includes(r.status));
 layout('dashboard',`Today · ${formatDate(o.day)} · Asia/Colombo`,
 `<div class="card navy"><div class="row between"><span class="status-time">${active?(active.sessionType==='event'?'ACTIVE SPECIAL EVENT':'ACTIVE PRAYER'):next?(next.sessionType==='event'?'NEXT SPECIAL EVENT':'NEXT PRAYER'):'TODAY'}</span><span class="pill ${active?.ph.kind==='late'?'red':'ok'}">${esc(active?.ph.kind==='late'?'RED MARK':active?'OPEN':next?'UPCOMING':'OFFLINE READY')}</span></div>
 <h2 style="font-size:25px;margin-top:13px">${esc((next||{}).label||'Prayer attendance')}</h2><div id="big-count" class="countdown">${next?hhmmss(next.ph.left):'--:--:--'}</div><div id="count-label" class="status-time">${next?next.ph.label:'Set prayer times to enable countdowns'}</div><small>${next?`Start ${human(next.opens)} · Normal deadline ${human(next.deadline)} · Late ${next.late_minutes} min`:'No active or upcoming scheduled prayer'}</small></div>`+
 `<div class="card soft"><div class="row between"><h2>Fingerprint attendance</h2><span id="fingerprint-scanner-badge" class="pill warn">CHECKING</span></div><div id="fingerprint-scanner-detail">The app checks the ESP32 and automatically starts the R503Pro at the saved prayer opening time.</div><div class="footer-note">Keep the app open and approve the Android Wi-Fi connection to SmartPrayer-Device. Fingerprint scanning stops at the final RED MARK closing time.</div><div class="buttons"><span class="small">Automatic connection and scanner checks run while this app is open.</span></div></div>`+
 `<div class="metric-grid"><div class="metric"><div class="num">${number(o.active)}</div><small>Active students</small></div><div class="metric"><div class="num green">${number(present)}</div><small>Present marks today</small></div><div class="metric"><div class="num red">${number(late)}</div><small>Red marks today</small></div><div class="metric"><div class="num">${number(recent.length)}</div><small>Recent records shown</small></div></div>`+
 `<div class="cols"><div class="card"><div class="row between"><h2>Five daily prayers</h2>${button('Edit times','schedule',{style:'secondary',small:true})}</div>${schedules.map(s=>{let ph=phase(s);let counts=by['prayer:'+s.prayer]||{};let closed=ph.kind==='closed'&&!!s.opens;let marked=(counts.PRESENT||0)+(counts.RED_MARK||0)+(counts.EXCUSED||0);return `<div class="timeline-row"><div><strong>${s.prayer}</strong><br><small>${human(s.opens)}</small></div><div><div class="row between"><span class="pill ${ph.kind==='late'?'red':ph.kind==='open'?'ok':ph.kind==='closed'?'gray':'warn'}">${ph.kind==='unset'?'Not set':ph.kind==='open'?'Open':ph.kind==='late'?'Red mark':ph.kind==='closed'?'Closed':'Upcoming'}</span><span class="small">✓ ${counts.PRESENT||0} · <span class="red">Late ${counts.RED_MARK||0}</span>${closed?' · Absent '+Math.max(0,o.active-marked):''}</span></div><small>Deadline: ${human(s.deadline)}</small></div></div>`}).join('')}</div>`+
 `<div class="card"><h2>Special events today</h2>${events.filter(ev=>Number(ev.active)===1&&ev.event_date===today()).length?events.filter(ev=>Number(ev.active)===1&&ev.event_date===today()).map(ev=>{let ph=phase(ev,now);return `<div class="list-item"><div class="row between"><strong>${esc(ev.title)}</strong>${badge(ph.kind==='open'?'PRESENT':ph.kind==='late'?'RED_MARK':ph.kind==='closed'?'CLOSED':'NOT_RECORDED')}</div><small>${human(ev.opens)} open · ${human(ev.deadline)} deadline · ${ev.late_minutes} min late window${ev.group_name?' · '+esc(ev.group_name):' · All groups'}</small></div>`}).join(''):empty('No special events scheduled for today.')}<div style="margin-top:12px">${button('Manage special events','events',{style:'secondary'})}</div></div>`+`<div class="card"><div class="row between"><h2>Present students</h2><span class="pill ok">${presentStudents.length} present</span></div><small>${selected?esc(selected.label)+' · ':''}${formatDate(o.day)}</small>${presentStudents.length?presentStudents.map(r=>`<div class="list-item"><div class="row between"><strong>${esc(r.name)}</strong>${badge(r.status)}</div><small>${esc(r.admission)} · ${esc(r.group_name)} · ${dateText(r.recorded_at)}</small></div>`).join(''):empty(selected?'No present students recorded for this session yet.':'No present students recorded today.')}</div>`+`<div class="card"><h2>Recent attendance records</h2>${recent.length?recent.slice(0,8).map(r=>`<div class="list-item"><div class="row between"><strong>${esc(r.name)}</strong>${badge(r.status)}</div><small>${esc(r.session_key.replace(':',' · '))} · ${dateText(r.recorded_at)} · ${esc(r.source||'')}</small></div>`).join(''):empty('No attendance records yet.')}<div style="margin-top:12px">${button('Mark attendance','mark',{style:'secondary'})}</div></div></div>`+
 `<div class="card"><h2>System status</h2><div class="row between"><span>Local Android database</span><span class="pill ok">Available</span></div><hr><div class="row between"><span>ESP32 / R503Pro</span><span id="device-system-status" class="pill warn">Checking scanner…</span></div><hr><div class="row between"><span>Google Drive synchronization</span><span class="pill gray">Not configured</span></div><div class="footer-note">Fingerprint scans are saved on the ESP32 SD card. Use Import saved attendance in Settings to copy them into the Android attendance register.</div></div>`);
 if(next){timer=setInterval(()=>{if(page!=='dashboard')return;let ph=phase(next);let t=document.querySelector('#big-count'),l=document.querySelector('#count-label');if(t)t.textContent=hhmmss(ph.left);if(l)l.textContent=ph.label;},1000);}
 setScannerPanel(scannerUiState,scannerUiDetail);
 ensureScheduleMonitor();
}
let studentQuery='',studentGroup='';
function students(){
 refreshData();layout('students','Add, search and manage student records stored on this phone.',
 `<div class="buttons" style="margin-bottom:15px">${auth.admin?button('+ Add student','student-add'):''}${auth.admin?button('Rapid fingerprint registration','fingerprint-register',{style:'secondary'}):''}${auth.admin?button('DELETE ALL FINGERPRINTS','fingerprint-delete-all',{style:'danger'}):''}${button('Import CSV','import',{style:'secondary'})}${button('Export CSV','export',{style:'secondary'})}${auth.admin?button('Repair Arabic classes','repair-classes',{style:'secondary'}):''}</div>`+
 (auth.admin?`<div class="card soft"><strong>Fingerprint registration</strong><p>The app can request the ESP32 Wi-Fi connection for you. Enter a student's index number in Rapid fingerprint registration. Six captures create each template; the second finger is optional.</p></div>`:'')+
 `<div class="card"><div class="form-grid">${field('Search name or admission','student_search',studentQuery,'search','placeholder="Search 750 students"')}${selectField('Class / group','student_group',[{value:'',label:'All groups'},...[...new Set(people.map(p=>p.group_name))].sort().map(g=>({value:g,label:g}))],studentGroup)}</div><div id="student-list"></div></div>`);
 document.querySelector('[name=student_search]').oninput=e=>{studentQuery=e.target.value;drawStudents();};document.querySelector('[name=student_group]').onchange=e=>{studentGroup=e.target.value;drawStudents();};drawStudents();
}
function drawStudents(){let box=document.querySelector('#student-list');if(!box)return;let q=studentQuery.trim().toLowerCase(),rows=people.filter(p=>(!studentGroup||p.group_name===studentGroup)&&(!q||[p.name,p.admission,p.group_name].some(v=>v.toLowerCase().includes(q))));
 box.innerHTML=`<small>${rows.length} of ${people.length} students</small>`+(rows.length?rows.slice(0,750).map(p=>`<div class="list-item row between"><div><div class="item-title">${esc(p.name)}</div><small>${esc(p.admission)} · ${esc(p.group_name)} · ${p.active?'Active':'Inactive'}${p.fingerprint_number?' · Fingerprint #'+p.fingerprint_number:''}</small></div>${auth.admin?`<div class="buttons">${button('Register fingerprint','fingerprint-open',{id:p.id,style:'secondary',small:true})}${button('Remove fingerprints','fingerprint-remove',{id:p.id,style:'secondary',small:true})}${button('Edit','student-edit',{id:p.id,style:'secondary',small:true})}</div>`:''}</div>`).join(''):empty('No students match this search.'))+(rows.length>750?'<small>Showing first 750. Narrow the search to find others.</small>':'');
}
function fingerprintRegistration(admission=''){
 const content='<div class="card"><h2>Rapid fingerprint registration</h2><form id="fingerprint-registration-form">'+
 field('Student index / admission number','admission',admission,'text','required maxlength="60" autocomplete="off"')+
 '<label class="field row" style="gap:10px;align-items:center"><input type="checkbox" name="secondary" style="width:20px;height:20px"> Register a second finger (different finger)</label>'+
 '<p class="footer-note">Each finger uses six accepted captures. The second slot is optional. Existing fingerprints are never overwritten.</p>'+
 '<button class="btn wide" type="submit">Start fingerprint sampling</button></form>'+
 '<div class="footer-note">After starting, follow the PLACE FINGER / REMOVE FINGER prompts. For two fingers, the sensor waits for the first finger to be removed before asking for the other finger.</div></div>';
 layout('students','Rapid fingerprint registration. Enter the student index number, choose the second-finger option, then start.',content);
}
function studentEditor(p={}){
 editStudent=p;layout('students',p.id?'Edit student':'Create student',`<div class="card"><form id="student-save"><h2>${p.id?'Edit':'Add'} student</h2><div class="form-grid">${field('Full name','name',p.name||'','text','maxlength="120"')}${field('Admission number','admission',p.admission||'','text','maxlength="60"')}${field('Class / group','group_name',p.group_name||'','text','maxlength="80"')}${field('Internal fingerprint number (auto if blank)','fingerprint_number',p.fingerprint_number??'','number','min="1" max="750"')}${field('Enrollment date','enrolled',p.enrolled||today(),'date')}${selectField('Status','active',[{label:'Active',value:'1'},{label:'Inactive',value:'0'}],p.active===false?'0':'1')}</div><div class="buttons"><button class="btn" type="submit">Save student</button>${button('Cancel','students',{style:'secondary'})}</div></form></div>`);
}
function sessionOptions(day){let p=PRAYERS.map(s=>({value:'prayer:'+s,label:s+' prayer'}));return p.concat(events.filter(e=>e.event_date===day&&Number(e.active)===1).map(e=>({value:'event:'+e.id,label:e.title+' (special)'})));}
function markPage(day=markDay||today()){
 refreshData();markDay=day;let options=sessionOptions(day),active=people.filter(p=>p.active),logs=api('attendanceList',{from:day,to:day,limit:80});
 layout('mark','Manual attendance with staff identity and correction history.',
 `<div class="card"><h2>Mark / correct attendance</h2><form id="attendance-mark"><div class="form-grid">${field('Session date','session_date',day,'date')}${selectField('Prayer or program','session_key',options)}${selectField('Student','student_id',active.map(p=>({value:p.id,label:p.name+' · '+p.admission})))}${selectField('Attendance status','status',['PRESENT','RED_MARK','ABSENT','EXCUSED','NOT_RECORDED'].map(v=>({value:v,label:v.replace('_',' ')})))}</div><label class="field">Reason / note<textarea name="reason" required minlength="3" maxlength="240" placeholder="E.g. present, teacher verification, correction of entry"></textarea></label><button class="btn" type="submit">Save attendance</button><div class="footer-note">The original and new statuses, staff username, time and reason are recorded for every manual change. NOT RECORDED unmarks the effective attendance without deleting the audit trail.</div></form></div>`+
 `<div class="card"><div class="row between"><h2>Records for ${formatDate(day)}</h2><span class="pill">${logs.length} shown</span></div>${logs.length?`<div class="table-scroll"><table><thead><tr><th>Student</th><th>Session</th><th>Status</th><th>Updated by</th></tr></thead><tbody>${logs.map(r=>`<tr><td>${esc(r.name)}<br><small>${esc(r.admission)}</small></td><td>${esc(r.session_key.replace('prayer:','').replace('event:','Event '))}</td><td>${badge(r.status)}</td><td>${esc(r.staff)}</td></tr>`).join('')}</tbody></table></div>`:empty('No manual attendance records for this date.')}</div>`);
 document.querySelector('[name=session_date]').onchange=e=>markPage(e.target.value);
}
function schedulePage(){
 refreshData();layout('schedule','Saved prayer times remain in effect until an admin changes them. Adjust all times together with one control.',
 `<div class="card soft"><div class="item-title">How linked time shift works</div><p>Shift +3 minutes moves the start, normal deadline and end +3 minutes together. Your RED MARK allowance stays unchanged. Times are not reset every week.</p></div>`+
 schedules.map(s=>`<div class="card"><div class="row between"><div><h2>${esc(s.prayer)}</h2><small>Late fingerprint allowance: ${s.late_minutes} min · Final close ${s.deadline?human(toHHMM(toMin(s.deadline)+Number(s.late_minutes))):'Not set'}</small></div>${badge(s.opens?'SAVED':'NOT_RECORDED')}</div>`+
 `<form class="schedule-form" data-prayer="${s.prayer}"><div class="form-grid">${field('Opening time','opens',s.opens,'time')}${field('Normal fingerprint deadline','deadline',s.deadline,'time')}${field('Session ending time','ends',s.ends,'time')}${field('RED MARK allowance (minutes)','late_minutes',s.late_minutes,'number','min="0" max="180" step="1"')}</div>`+
 (auth.admin?`<div class="buttons" style="margin:8px 0"><small style="width:100%">Quick adjust (unsaved)</small>${[-5,-2,-1,1,2,5].map(m=>`<button type="button" class="btn secondary smallbtn" data-shift="${m}">${m>0?'+':''}${m} min</button>`).join('')}<div class="row"><input aria-label="Custom shift minutes" type="number" name="shift_minutes" min="-120" max="120" step="1" placeholder="Custom minutes" style="width:140px;min-height:39px;border:1px solid #cbd9e8;border-radius:9px;padding:8px"><button type="button" class="btn secondary smallbtn" data-shift-custom="1">Apply shift</button></div></div><button type="submit" class="btn">Save ${s.prayer} schedule</button>`:'<div class="small">Only administrators can change prayer schedules.</div>')+`</form></div>`).join('')+
 `<div class="warnbox">Schedule validation: Start &lt; normal deadline ≤ final RED MARK close ≤ end. Keep the app open and connected to SmartPrayer-Device; the app starts the R503Pro scanner at opening and stops it at the final RED MARK close.</div>`);
 if(!auth.admin)document.querySelectorAll('.schedule-form input,.schedule-form select').forEach(x=>x.disabled=true);
}
function eventPage(){
 refreshData();layout('events','Set fingerprint windows for additional programs. When an event is active today, the app automatically starts and stops the R503Pro scanner using the saved opening and final RED MARK closing times.',
 `${auth.admin?`<div class="card"><h2>${editEvent?'Edit special program':'Create special program'}</h2><form id="event-save"><div class="form-grid">${field('Program name','title',editEvent?.title||'','text','maxlength="120"')}${field('Date','event_date',editEvent?.event_date||today(),'date')}${field('Opening time','opens',editEvent?.opens||'','time')}${field('Normal deadline','deadline',editEvent?.deadline||'','time')}${field('Ending time','ends',editEvent?.ends||'','time')}${field('RED MARK allowance (minutes)','late_minutes',editEvent?.late_minutes||0,'number','min="0" max="180" step="1"')}${field('Target class / group (blank means all)','group_name',editEvent?.group_name||'','text','maxlength="80"')}</div><div class="buttons"><button class="btn" type="submit">${editEvent?'Save changes':'Create event'}</button>${editEvent?button('Cancel edit','event-reset',{style:'secondary'}):''}</div></form></div>`:''}`+
 `<div class="card"><h2>Special programs (${events.length})</h2>${events.length?events.map(e=>`<div class="list-item"><div class="row between"><div><strong>${esc(e.title)}</strong><br><small>${formatDate(e.event_date)} · ${human(e.opens)}–${human(e.ends)} · RED MARK ${e.late_minutes} min${e.group_name?' · '+esc(e.group_name):''}</small></div><span class="pill ${Number(e.active)===1?'ok':'gray'}">${Number(e.active)===1?'Active':'Cancelled'}</span></div>${auth.admin&&Number(e.active)===1?`<div class="buttons" style="margin-top:8px">${button('Edit','event-edit',{id:e.id,style:'secondary',small:true})}${button('Cancel program','event-cancel',{id:e.id,style:'danger',small:true})}</div>`:''}</div>`).join(''):empty('No special events yet.')}</div>`);
}
function reports(){
 refreshData();if(!reportMonth)reportMonth=monthNow();let from=reportMonth+'-01';let [y,m]=reportMonth.split('-').map(Number);let last=new Date(y,m,0).getDate();let to=reportMonth+'-'+pad(last);let rows=api('attendanceList',{from,to,limit:20000});
 const byStatus={PRESENT:0,RED_MARK:0,ABSENT:0,EXCUSED:0,NOT_RECORDED:0};rows.forEach(r=>{if(byStatus[r.status]!==undefined)byStatus[r.status]++;});
 const filtered=reportFilter?rows.filter(r=>r.session_key===reportFilter):rows;
 const shown=filtered.filter(r=>r.status!=='NOT_RECORDED');
 const groupStat={};for(const r of shown){let k=r.session_key;if(!groupStat[k])groupStat[k]={PRESENT:0,RED_MARK:0,ABSENT:0,EXCUSED:0};groupStat[k][r.status]=(groupStat[k][r.status]||0)+1;}
 const sessions=PRAYERS.map(v=>({value:'prayer:'+v,label:v})).concat(events.map(e=>({value:'event:'+e.id,label:e.title})));
 layout('reports','Real local attendance entries, correction history and CSV export. Cloud and ESP32 records are not connected yet.',
 `<div class="card"><div class="form-grid">${field('Report month','report_month',reportMonth,'month')}${selectField('Prayer / program','report_filter',[{value:'',label:'All sessions'},...sessions],reportFilter)}</div><div class="buttons">${button('Export attendance CSV','attendance-export')}${button('Show change history','logs',{style:'secondary'})}</div></div>`+
 `<div class="metric-grid"><div class="metric"><div class="num green">${number(shown.filter(r=>r.status==='PRESENT').length)}</div><small>Present records</small></div><div class="metric"><div class="num red">${number(shown.filter(r=>r.status==='RED_MARK').length)}</div><small>Red marks</small></div><div class="metric"><div class="num">${number(shown.filter(r=>r.status==='EXCUSED').length)}</div><small>Excused</small></div><div class="metric"><div class="num">${number(shown.filter(r=>r.status==='ABSENT').length)}</div><small>Manually absent</small></div></div>`+
 `<div class="card"><h2>By prayer / event</h2>${Object.entries(groupStat).length?Object.entries(groupStat).map(([key,v])=>{let total=(v.PRESENT||0)+(v.RED_MARK||0)+(v.ABSENT||0)+(v.EXCUSED||0);return `<div class="list-item"><div class="row between"><strong>${esc(key.replace('prayer:',''))}</strong><small>${total} records</small></div><div class="reportbar"><span class="present" style="width:${(v.PRESENT||0)/total*100}%"></span><span class="late" style="width:${(v.RED_MARK||0)/total*100}%"></span><span class="absent" style="width:${((v.ABSENT||0)+(v.EXCUSED||0))/total*100}%"></span></div><small>${v.PRESENT||0} Present · ${v.RED_MARK||0} Red mark · ${v.ABSENT||0} Absent · ${v.EXCUSED||0} Excused</small></div>`}).join(''):empty('No attendance records for this month.')}</div>`+
 `<div class="card"><div class="row between"><h2>Attendance records</h2><span class="pill">${shown.length}</span></div>${shown.length?`<div class="table-scroll"><table><thead><tr><th>Date</th><th>Student</th><th>Session</th><th>Status</th><th>Staff</th></tr></thead><tbody>${shown.slice(0,300).map(r=>`<tr><td>${formatDate(r.session_date)}</td><td>${esc(r.name)}<br><small>${esc(r.admission)}</small></td><td>${esc(r.session_key.replace('prayer:',''))}</td><td>${badge(r.status)}</td><td>${esc(r.staff)}</td></tr>`).join('')}</tbody></table></div>`:empty('Nothing recorded for this selection.')}</div>`+
 `<div class="warnbox">This report counts saved entries, not automatically inferred absences. Complete monthly attendance percentages and fingerprint events will be added with the central backend and device integration.</div>`);
 document.querySelector('[name=report_month]').onchange=e=>{reportMonth=e.target.value;reports();};document.querySelector('[name=report_filter]').onchange=e=>{reportFilter=e.target.value;reports();};
}
function logs(){
 refreshData();if(!logFrom)logFrom=monthNow()+'-01';if(!logTo)logTo=today();let rows=api('attendanceAudit',{from:logFrom,to:logTo});
 layout('reports','Audit trail of manual attendance changes, including original and replacement status.',
 `<div class="card"><div class="form-grid">${field('From','log_from',logFrom,'date')}${field('To','log_to',logTo,'date')}</div>${button('Back to reports','reports',{style:'secondary'})}</div><div class="card"><h2>Manual corrections (${rows.length})</h2>${rows.length?rows.map(r=>`<div class="list-item"><div class="row between"><strong>${esc(r.name||r.admission||'Student')}</strong><small>${dateText(r.recorded_at)}</small></div><small>${esc(r.session_key)} · ${formatDate(r.session_date)}</small><div style="margin:6px 0">${badge(r.old_status)} → ${badge(r.new_status)}</div><small>By ${esc(r.staff)} · Reason: ${esc(r.reason)}</small></div>`).join(''):empty('No changes for the selected dates.')}</div>`);
 document.querySelector('[name=log_from]').onchange=e=>{logFrom=e.target.value;logs();};document.querySelector('[name=log_to]').onchange=e=>{logTo=e.target.value;logs();};
}
function staffPage(){
 refreshData();const members=api('staffList'),activity=api('activity');
 layout('staff','All staff members have equal local access. Individual usernames remain in the audit history.',
 '<div class="card"><h2>Staff accounts</h2><p>TEST MODE: each staff member can enter a username without a password. New usernames are added automatically on this phone.</p>'+
 members.map(s=>'<div class="list-item row between"><div><strong>'+esc(s.username)+'</strong><br><small>Staff member · '+(s.approved?'Enabled':'Disabled')+'</small></div></div>').join('')+'</div>'+
 '<div class="card"><h2>Recent staff activity</h2>'+(activity.length?activity.slice(0,50).map(a=>'<div class="list-item"><div class="row between"><strong>'+esc(a.username)+'</strong><small>'+dateText(a.at)+'</small></div><small>'+esc(a.action)+' · '+esc(a.subject)+'</small></div>').join(''):empty('No staff activity yet.'))+'</div>');
}
function cloudPage(){
 refreshData();const c=api('centralStatus'),summary=c.summary||null;
 const overview=summary?`<div class="metric-grid"><div class="metric"><div class="num">${number(summary.students)}</div><small>Central students</small></div><div class="metric"><div class="num">${number(summary.attendance)}</div><small>Central attendance entries</small></div><div class="metric"><div class="num">${number(summary.staff)}</div><small>Central staff</small></div></div>
 <div class="card"><h2>Shared recent attendance</h2>${(summary.recent||[]).length?summary.recent.map(x=>`<div class="list-item"><div class="row between"><strong>${esc(x.name||x.student_id)}</strong>${badge(x.status)}</div><small>${esc(x.session_key)} · ${esc(x.session_date)} · ${esc(x.changed_by)}</small></div>`).join(''):empty('No central attendance uploaded yet.')}</div>`:'';
 layout('cloud','Institutional records synchronize while signed in. Offline attendance stays available.',
 `<div class="card"><div class="row between"><h2>Central server</h2><span class="pill ${c.connected?'ok':'warn'}">${c.connected?'Signed in':'Not connected'}</span></div>
 <p>This is NOT an external website launcher. Your offline dashboard, schedules and manual marking work without a central server. You need a real, deployed HTTPS server for sharing data across phones.</p>
 ${c.connected?`<div class="goodbox">Signed in as <strong>${esc(c.username)}</strong> (${esc(c.role)}) at ${esc(c.server)}</div><div class="buttons">${button('Refresh shared records','central-refresh',{style:'secondary'})}${button('Disconnect central session','central-disconnect',{style:'subtle'})}</div>`:
 `<form id="central-login-form">${field('Institution HTTPS server URL','server',c.server||'','url','readonly')}${field('Central staff username','username','','text','required autocomplete="username"')}${field('Central staff password','password','','password','required autocomplete="current-password"')}<button type="submit" class="btn wide">Connect and sign in</button></form>`}
 ${c.error?`<div class="warnbox" style="margin-top:10px">${esc(c.error)}</div>`:''}
 ${centralFeedback?`<div class="goodbox" style="margin-top:10px">${esc(centralFeedback)}</div>`:''}
 </div>`+
 (c.connected?`<div class="card"><h2>Institution sync</h2><p>Changes on this phone are uploaded automatically while the app is open and a central session is connected. You can also sync immediately.  Staff accounts upload attendance only. Each batch is checked for duplicates and conflicts before saving.</p>
 <div class="warnbox">Sync uploads local changes, then downloads the current shared roster, schedules, events and attendance. Conflicts are reported rather than silently discarded.</div>
 <div class="buttons">${button(c.busy?'Uploading…':'Sync now','central-upload',{style:'secondary'})}</div></div>${overview}`:
 `<div class="card"><h2>Register on the central server (staff invitation)</h2><p>A central administrator generates a one-time invitation. Staff register once and use their central username/password on any authorized device.</p>
 <form id="central-register-form">${field('Institution HTTPS URL','server',c.server||'','url','readonly')}${field('One-time central invitation code','code','','text','required autocomplete="off"')}${field('Choose central username','username','','text','required minlength="3"')}${field('Choose central password','password','','password','required minlength="10"')}<button type="submit" class="btn wide">Register central account</button></form></div>`)+
 (c.connected && c.role==='admin'?`<div class="card"><h2>Invite a central staff member</h2><p>Single-use invitation expires in 7 days. Share it privately.</p>${button('Generate central staff invitation','central-invite')}${centralInvite?`<div class="codebox" style="margin-top:12px">${esc(centralInvite)}</div><small>Copy this code now; it won't appear again.</small>`:''}</div>`:'')+
 (c.connected && c.role==='admin'?`<div class="card"><h2>Institution Google Drive backups</h2>
 <p>The institution administrator authorizes ONE Google account on the central server. Staff do not need Gmail accounts. Encrypted daily backups run on the server after deployment.</p>
 <div class="list-item"><strong>Backup connection:</strong> ${c.institution_drive?.connected?'Connected':'Not yet connected'}<br>
 <small>${c.institution_drive?.last_backup?.day?'Last backup: '+esc(c.institution_drive.last_backup.day):'No central backup yet'}</small></div>
 <div class="buttons">${button('Connect institution Google Drive','central-drive-connect')}${button('Back up now','central-drive-backup',{style:'secondary'})}</div>
 <div class="footer-note">Requires a deployed HTTPS server and a Google Cloud OAuth WEB client configured on that server.</div></div>`:'')+
 (c.connected && c.role==='admin'?`<div class="card"><h2>ESP32 attendance devices</h2><p>Create an authenticated device identity for the ESP32. Enter its one-time key in the firmware configuration (not in a public GitHub repository).</p>
 <form id="device-create-form">${field('Device name','name','Main prayer hall','text','required maxlength="100"')}<button class="btn" type="submit">Create ESP32 device key</button></form>
 ${newDeviceKey?`<div class="codebox">${esc(newDeviceKey)}</div><small>Copy now. This key will not be displayed again.</small>`:''}
 ${(c.devices||[]).map(d=>`<div class="list-item"><strong>${esc(d.name)}</strong><br><small>ID ${esc(d.id)} · ${d.enabled?'Enabled':'Disabled'} · Last seen ${d.last_seen?dateText(d.last_seen*1000):'Never'}</small></div>`).join('')}</div>`:'')+
 `<div class="card"><h2>Institution cloud</h2><p>Signed-in staff share central student and attendance records. The administrator manages the server and its Google Drive backup settings. Local records remain usable without internet.</p></div>`);
}
function settings(){
 refreshData();
 const driveState=api('driveStatus'),signing=api('appSigning');
 const testTime=driveState.lastTestAt?esc(dateText(driveState.lastTestAt)):'Not yet tested';
 const backupTime=driveState.lastBackupAt?esc(dateText(driveState.lastBackupAt)):'No encrypted backup uploaded yet';
 const backupName=driveState.lastBackupName?'<br><small>'+esc(driveState.lastBackupName)+'</small>':'';
 const driveError=driveState.lastError?'<div class="warnbox" style="margin-top:10px">Last Google Drive error: '+esc(driveState.lastError)+'</div>':'';
 const driveActions=auth.admin
   ?'<div class="buttons">'+button('Connect Google Drive & upload test','drive-connect')+button('Copy Android SHA-1','copy-signing',{style:'secondary'})+'</div>'+
    '<form id="drive-backup-form" style="margin-top:14px"><h3>Manual encrypted attendance backup</h3><p>Choose a recovery password of 12–128 characters. You will need this exact password to recover the backup.</p>'+
    field('Backup recovery password','password','','password','required minlength="12" maxlength="128" autocomplete="new-password"')+
    field('Confirm recovery password','confirm','','password','required minlength="12" maxlength="128" autocomplete="new-password"')+
    '<button class="btn wide" type="submit">Encrypt & upload backup</button></form>'+
    '<form id="drive-restore-form" style="margin-top:18px;border-top:1px solid var(--line);padding-top:14px"><h3>Restore from encrypted backup</h3><p>Choose a .spab backup from Google Drive or phone storage. Existing student and attendance records are preserved; only missing records are added.</p>'+
    field('Backup recovery password','password','','password','required minlength="12" maxlength="128" autocomplete="new-password"')+
    field('Confirm recovery password','confirm','','password','required minlength="12" maxlength="128" autocomplete="new-password"')+
    '<button class="btn wide secondary" type="submit">Choose backup file & restore</button></form>'
   :'<div class="warnbox">Only the administrator can connect Google Drive or create encrypted backups.</div>';
 layout('settings','Local storage, encrypted backup and device configuration.',
 '<div class="card"><h2>Application</h2><div class="list-item row between"><div><strong>Android attendance app v4.3.2</strong><br><small>Package: '+esc(signing.package||'lk.skilltech.prayer')+'</small></div><span class="pill ok">Local database</span></div><div class="list-item"><strong>Students</strong><br><small>'+people.length+' stored in this phone\'s SQLite database</small></div><div class="list-item"><strong>Android signing SHA-1</strong><br><small style="overflow-wrap:anywhere">'+esc(signing.sha1||'Unavailable')+'</small></div><div class="buttons" style="margin-top:12px">'+button('Export students','export',{style:'secondary'})+button('Sign out','logout',{style:'subtle'})+'</div></div>'+

 '<div class="card"><h2>ESP32 local fingerprint device</h2><p>The app has the device Wi-Fi and administrator login saved. It checks the ESP32 automatically and starts fingerprint scanning at each saved prayer or event opening time. Approve the Android Wi-Fi connection prompt when it appears. No password typing is needed.</p>'+
 ''+
 '<div class="footer-note">Device login is built in. Android may ask permission to join SmartPrayer-Device because Android controls Wi-Fi switching.</div>'+
 '<div class="buttons" style="margin-top:12px">'+button('Import saved attendance','device-import')+'</div>'+
 '<div class="footer-note">Imports are duplicate-safe. Existing manual attendance is never overwritten. Fingerprint templates stay inside the R503Pro sensor.</div></div>'+
 '<div class="card"><h2>Phone Google Drive backup</h2><p>This backs up the records stored on THIS phone to the Google account selected during authorization. It is separate from institution-server synchronization.</p>'+
 '<div class="list-item"><strong>Last test upload:</strong><br><small>'+testTime+'</small></div>'+
 '<div class="list-item"><strong>Last encrypted backup:</strong><br><small>'+backupTime+'</small>'+backupName+'</div>'+
 driveActions+driveError+
 '<div class="footer-note">Encrypted snapshots include students, schedules, events, attendance and audit history. Restore merges missing records and never overwrites existing entries. Old staff names are kept as non-login audit identities. Passwords, invitations and fingerprint templates are not restored. Backups are still manual; automatic backups are not yet implemented.</div></div>'+
 '<div class="card"><h2>Institution backup & synchronization</h2><p>When connected to the central server, shared records synchronize between authorized staff devices. The institution server has a separate Google Drive backup connection.</p><div class="buttons">'+button('Open institution cloud','cloud',{style:'secondary'})+'</div></div>'+
 '<div class="card"><h2>ESP32 hardware status</h2><div class="list-item row between"><div><strong>R503Pro fingerprint sensor</strong><br><small>Local fingerprint recognition and six-sample enrollment firmware included</small></div><span class="pill ok">Firmware ready</span></div><div class="list-item row between"><div><strong>MicroSD attendance journal</strong><br><small>Attendance events are stored on the ESP32 SD card for later import</small></div><span class="pill ok">Firmware ready</span></div><div class="list-item row between"><div><strong>TFT, buzzer and DS3231</strong><br><small>Display, sound and local clock support included</small></div><span class="pill ok">Firmware ready</span></div><div class="footer-note">The old “Device setup required” labels were roadmap placeholders. To activate the device in this app, connect to SmartPrayer-Device Wi-Fi and enter the ESP32 administrator password in the connection form above.</div></div>'+
 '<div class="warnbox">Keep your recovery password somewhere safe and separate from the phone. Without it, the encrypted backup cannot be decrypted.</div>');
}
function go(name){try{switch(name){case'dashboard':dashboard();break;case'students':students();break;case'mark':markPage();break;case'schedule':schedulePage();break;case'events':editEvent=null;eventPage();break;case'reports':reports();break;case'staff':if(auth.admin)staffPage();else dashboard();break;case'cloud':cloudPage();break;case'settings':settings();break;default:dashboard();}}catch(err){showToast(err.message);}}
document.addEventListener('click',e=>{let b=e.target.closest('[data-act]');if(b){let action=b.dataset.act,id=b.dataset.id;try{
 if(action==='device-connect-auto'){api('deviceConnectAuto');showToast('Requesting ESP32 Wi-Fi connection. Approve the Android prompt if it appears.');return;}
 if(action==='device-status'){let s=api('deviceStatus');showToast('ESP32 '+(s.connected?'sensor ready':'sensor unavailable')+' · '+s.stored+'/'+s.capacity+' templates · scanning '+(s.rapid?'ON':'OFF')+(s.message?' · '+s.message:''));return;}
 if(action==='device-scan-start'){api('deviceScanStart');showToast('Fingerprint attendance scanning started. Place a finger on the R503Pro.');return;}
 if(action==='device-scan-stop'){api('deviceScanStop');showToast('Fingerprint scanning stop requested.');return;}
 if(action==='device-import'){if(!confirm('Import the ESP32 SD attendance journal? Existing attendance records will not be overwritten.'))return;let r=api('deviceImport');showToast('Import complete: '+r.attendance_marked+' marked, '+r.duplicates+' duplicates, '+r.unmapped+' unmapped, '+r.no_session_or_outside_window+' outside/no session, '+r.clock_not_set+' without clock.');return;}
 if(['dashboard','students','mark','schedule','events','reports','staff','cloud','settings'].includes(action)){go(action);return;}
 switch(action){
 case 'login-page':access('login');break;
 case 'logout':stopScheduleMonitor();api('lock');access();break;
 case 'central-drive-connect':api('centralDriveConnect');showToast('Opening institution Google authorization…');break;
 case 'central-drive-backup':api('centralDriveBackup');showToast('Starting encrypted institution backup…');break;
 case 'central-refresh':api('centralRefresh');showToast('Loading central overview…');break;
 case 'central-upload':if(confirm('Upload local records to the central institution server? Conflicts will stop, not overwrite records.')){api('centralUpload');showToast('Uploading…');}break;
 case 'central-invite':api('centralInvite');showToast('Generating central invitation…');break;
 case 'central-disconnect':api('centralLogout');centralInvite='';cloudPage();break;
 case 'drive-connect':api('driveConnect');showToast('Opening Google Drive authorization…');break;
 case 'copy-signing':api('copySigning');showToast('SHA-1 copied to clipboard.');break;
 case 'student-add':if(auth.admin)studentEditor();break;
 case 'student-edit':if(auth.admin)studentEditor(people.find(p=>p.id===id));break;
 case 'import':case'export':api(action);showToast('Choose a file using the Android document picker.');break;
 case 'repair-classes':if(!auth.admin)throw Error('Administrator access required.');api('repairClasses');showToast('Choose the original student CSV. Only class names will be repaired.');break;
 case 'fingerprint-register':fingerprintRegistration();break;
 case 'fingerprint-open':{const student=people.find(p=>p.id===id);if(!student)throw Error('Student not found.');fingerprintRegistration(student.admission);break;}
 case 'fingerprint-remove':{const student=people.find(p=>p.id===id);if(!student)throw Error('Student not found.');if(!confirm('Remove BOTH fingerprint slots for '+student.name+' ('+student.admission+')? Student data and attendance will be kept.'))break;api('deviceDelete',{admission:student.admission});showToast('Fingerprint removal requested for '+student.name+'.');break;}
 case 'fingerprint-delete-all':if(!auth.admin)throw Error('Administrator access required.');if(!confirm('DELETE ALL fingerprints stored in the R503Pro sensor? This permanently clears every primary and secondary template from the device. Student records, attendance history and fingerprint slot assignments in this app will NOT be deleted. Continue?'))break;api('deviceDeleteAll');showToast('Bulk fingerprint erase requested.');break;
 case 'attendance-export':api('attendanceExport',{from:reportMonth+'-01',to:(()=>{let [y,m]=reportMonth.split('-').map(Number);return reportMonth+'-'+pad(new Date(y,m,0).getDate());})()});showToast('Choose a destination for the attendance CSV.');break;
 case 'logs':logs();break;
 case 'event-edit':editEvent=events.find(x=>x.id===id);eventPage();break;
 case 'event-reset':editEvent=null;eventPage();break;
 case 'event-cancel':if(confirm('Cancel this program? Historical attendance is retained.')){api('eventCancel',{id});editEvent=null;eventPage();showToast('Program cancelled.');}break;
 case 'invite-generate':lastInvite=api('inviteGenerate');staffPage();break;
 case 'invite-revoke':if(confirm('Revoke this invitation?')){api('inviteRevoke',{id});staffPage();}break;
 case 'staff-toggle':{let found=api('staffList').find(s=>s.id===id);if(found&&confirm(`${found.approved?'Disable':'Enable'} ${found.username}?`)){api('staffAccess',{id,active:!found.approved});staffPage();}break;}
 } }catch(err){showToast(err.message);}return;}

 const shift=e.target.closest('[data-shift],[data-shift-custom]');if(shift){let form=shift.closest('form');if(!form)return;let amt=shift.hasAttribute('data-shift-custom')?Number(form.elements.namedItem('shift_minutes').value):Number(shift.dataset.shift);if(!Number.isInteger(amt)||amt>120||amt< -120||amt===0){showToast('Enter a non-zero shift between -120 and 120 minutes.');return;}let inputNames=['opens','deadline','ends'];let fields=inputNames.map(n=>form.elements.namedItem(n));if(fields.some(x=>!x.value)){showToast('First enter all three times.');return;}fields.forEach(x=>x.value=toHHMM(toMin(x.value)+amt));showToast(`${amt>0?'+':''}${amt} minutes previewed. Press Save to keep it.`);}
});
document.addEventListener('submit',e=>{e.preventDefault();let form=e.target,d=Object.fromEntries(new FormData(form));try{switch(form.id){
 case 'login':api('login',{...d,remember:d.remember==='on'});lastInvite='';refreshData();dashboard();break;
 
 case 'fingerprint-registration-form':{let admission=d.admission.trim();if(!admission)throw Error('Enter the student index number.');api('deviceEnrollByAdmission',{admission,secondary:d.secondary==='on'});showToast('Fingerprint sampling started for index '+admission+'. Follow the sensor prompts.');}break;
 case 'central-login-form':centralFeedback='';api('centralLogin',d);form.elements.namedItem('password').value='';showToast('Contacting institution server…');break;
 case 'device-create-form':api('centralCreateDevice',d);showToast('Creating secure ESP32 device credential…');break;
 case 'central-register-form':centralFeedback='';api('centralRegister',d);form.elements.namedItem('password').value='';showToast('Registering with invitation…');break;
 case 'drive-backup-form':
   if(d.password!==d.confirm)throw Error('Backup passwords do not match.');
   if(d.password.length<12||d.password.length>128)throw Error('Use a recovery password of 12–128 characters.');
   if(!confirm('Upload an ENCRYPTED copy of student and attendance data to the authorized Google Drive account? Keep the recovery password safe.'))break;
   api('driveBackup',{password:d.password});
   form.reset();
   showToast('Preparing encrypted attendance backup…');
   break;
 case 'drive-restore-form':
   if(d.password!==d.confirm)throw Error('Backup passwords do not match.');
   if(d.password.length<12||d.password.length>128)throw Error('Use a recovery password of 12–128 characters.');
   if(!confirm('RESTORE by merging records from an encrypted backup? Existing records on this phone will NOT be overwritten or deleted. Continue?'))break;
   api('driveRestore',{password:d.password});
   form.reset();
   showToast('Choose the encrypted .spab backup file…');
   break;
 case 'student-save':if(!auth.admin)throw Error('Admin only.');api('save',{...d,id:editStudent?.id||'',active:d.active==='1'});students();showToast('Student saved.');break;
 case 'attendance-mark':api('attendanceMark',d);markPage(d.session_date);showToast('Attendance saved and correction logged.');break;
 case 'event-save':api('eventSave',{...d,id:editEvent?.id||'',late_minutes:Number(d.late_minutes)});editEvent=null;eventPage();showToast('Special event saved.');break;
 }}catch(err){showToast(err.message);}});
document.addEventListener('submit',e=>{if(!e.target.classList.contains('schedule-form'))return;e.preventDefault();try{let d=Object.fromEntries(new FormData(e.target));api('scheduleSave',{...d,prayer:e.target.dataset.prayer,late_minutes:Number(d.late_minutes)});schedulePage();showToast('Schedule saved permanently.');}catch(err){showToast(err.message);}});
window.onDeviceConnected=(data,success)=>{if(success){let status;try{status=JSON.parse(data);}catch(e){status={};}showToast('ESP32 connected. Sensor '+(status.connected?'ready':'not detected')+' · '+(status.stored||0)+'/'+(status.capacity||0)+' templates. '+(status.clock_message||''));syncAttendanceScanner(true);syncDeviceAttendance(true);}else{showToast('ESP32 connection failed: '+data);setScannerPanel('error','ESP32 connection failed: '+data);}};
window.onCentralUpdate=(event,data)=>{
 if(event==='invite'){centralInvite=data.code;centralFeedback='Invitation generated; share it securely.';}
 else if(event==='deviceCreated'){newDeviceKey='Device '+data.device_id+' · Key '+data.device_key;centralFeedback='Device credential generated. Copy it now.';}
 else if(event==='error'){centralFeedback=data.message||'Cloud error';}
 else if(event==='progress'||event==='uploaded'||event==='registered'){centralFeedback=data.message||'Cloud update';}
 else if(event==='success'){centralFeedback=data.message||'Success';}
 if(page==='cloud')cloudPage();
 if(data.message&&event!=='status')showToast(data.message);
};
window.onDriveUpdate=(message,success)=>{if(page==='settings'){settings();}showToast(message);};
window.onBackupRestoreComplete=(message,success)=>{
 if(success){try{refreshData();}catch(e){}}
 if(page==='settings')settings();
 else if(page==='dashboard')dashboard();
 showToast(message);
};
window.back=()=>{if(page==='signup'){access('login');return true;}if(page==='login')return false;if(page==='dashboard')return false;dashboard();return true;};
window.refreshRoster=()=>{if(page==='students')students();else if(page==='dashboard')dashboard();};
document.addEventListener('visibilitychange',()=>{if(!document.hidden&&auth&&auth.unlocked){syncAttendanceScanner(true);syncDeviceAttendance(true);}});
window.addEventListener('pageshow',()=>{if(auth&&auth.unlocked){syncAttendanceScanner(true);syncDeviceAttendance(true);}});
try{access();}catch(e){root.innerHTML=`<div class="card" style="margin:22px">Unable to load local app data: ${esc(e.message)}</div>`;}

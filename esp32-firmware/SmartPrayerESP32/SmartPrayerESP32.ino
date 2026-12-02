/*
 R503Pro / ESP32 WROOM32 — 750 students, primary + optional secondary finger,
 6 native AutoEnroll captures per finger; optional secondary uses another 6 captures.

 Uses manufacturer's native AutoEnroll 0x31 and AutoIdentify 0x32.
 6 scan events contribute to each stored template; the secondary template is optional
 and must be a different finger. Does not use the previous unverified 4-buffer RegModel path.
 Firmware support must be checked on the actual module before deployment.
 To avoid mistakes, auto-enrollment will not overwrite occupied slots.
 Delete the selected student's primary and optional secondary slots before re-registering.

 Wiring (ONLY for previously verified 6-wire harness):
 Sensor Red  -> ESP32 3V3
 Sensor Black-> ESP32 GND
 Sensor Yellow (TX) -> ESP32 GPIO16 (UART2 RX)
 Sensor Brown (RX)  -> ESP32 GPIO17 (UART2 TX)
 Sensor White -> 3V3 (touch power)
 Sensor Green -> not connected

 Requires ESP32 board package + Adafruit Fingerprint Sensor Library.
 Aura ring: blue=ready, purple=enrolling, green=success, red=error.
 Added: three different buzzer sounds:
   - matching success: two ascending notes
   - recognition failure/error: two descending notes
   - completed enrollment: four-note celebratory tune
   - each of the 12 enrollment captures: a short confirmation chirp
 Buzzer wiring: ESP32 GPIO14 -> small 3.3V piezo positive,
                piezo negative -> ESP32 GND.
 Use a transistor driver if your buzzer exceeds safe GPIO drive current.
 For active buzzer, set PASSIVE_BUZZER=false below to use distinct beep patterns.
 Connect phone to SSID SmartPrayer-Device and open http://192.168.4.1.
 Set SPA_AP_PASSWORD as a private GitHub Actions secret; no default password is embedded.
*/

#include <WiFi.h>
#include <WebServer.h>
#include <SPI.h>
#include <SD.h>
#include <Wire.h>
#include <RTClib.h>
#include <ArduinoJson.h>
#include <Adafruit_GFX.h>
#include <Adafruit_ST7735.h>

#ifndef ST77XX_NAVY
#define ST77XX_NAVY 0x000F
#endif
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include "config.h"
#include <Adafruit_Fingerprint.h>


// === ESP32 production hardware: UART2, shared SPI TFT+SD, UTC RTC ===
#define PIN_TFT_CS 27
#define PIN_TFT_DC 26
#define PIN_TFT_RST 25
#define PIN_SD_CS 13
#define PIN_TFT_BL 32
RTC_DS3231 rtc;
Adafruit_ST7735 tft(PIN_TFT_CS,PIN_TFT_DC,PIN_TFT_RST);
SemaphoreHandle_t sdMutex;
bool sdOK=false,rtcOK=false;
String lastMark="READY";
uint32_t lastDisplay=0;
unsigned long lastCloudSync=0;
DynamicJsonDocument configDoc(65536);
int nextSeq=0;
String recordAttendance(uint16_t slot,uint16_t confidence);
void initHardware();
void updateDeviceUI();
void beginUploadWorker();

static bool lockSD(){return sdMutex && xSemaphoreTake(sdMutex,pdMS_TO_TICKS(1500))==pdTRUE;}
static void unlockSD(){xSemaphoreGive(sdMutex);}

// Forward declarations for helpers defined before the sensor/web-server globals.
extern WebServer server;
extern Adafruit_Fingerprint finger;
extern bool sensorOK;
extern bool legacyTemplatesDetected;
extern uint16_t storedCount;
extern uint32_t nextLogSequence;
void recount();
uint16_t studentFromSlot(uint16_t slot);
static String localDay(uint32_t utc){
  DateTime local(utc+19800);char buf[11];snprintf(buf,sizeof(buf),"%04d-%02d-%02d",local.year(),local.month(),local.day());return String(buf);
}
static int localMinute(uint32_t utc){DateTime t(utc+19800);return t.hour()*60+t.minute();}
static int timeMinute(const String &s){if(s.length()!=5)return -1;return s.substring(0,2).toInt()*60+s.substring(3).toInt();}
static String findStudentGroup(int number){
 JsonArray students=configDoc["students"].as<JsonArray>();
 for(JsonObject s:students)if(s["fingerprint_number"].as<int>()==number)return s["group_name"].as<String>();
 return "";
}
static String findWindow(uint32_t utc,int number=0){
  if(configDoc.size()==0)return "NO_CONFIG";
  int nowm=localMinute(utc);String day=localDay(utc);String result="CLOSED";int active=0;
  JsonArray schedules=configDoc["schedules"].as<JsonArray>();
  for(JsonObject p:schedules){
    String from=p["opens"].as<String>(),until=p["deadline"].as<String>();
    if(from.isEmpty()||until.isEmpty())continue;
    int st=timeMinute(from),normal=timeMinute(until),closing=normal+p["late_minutes"].as<int>();
    if(st<=nowm&&nowm<=closing){active++;result=nowm<=normal?"PRESENT":"RED_MARK";}
  }
  JsonArray evs=configDoc["events"].as<JsonArray>();
  for(JsonObject e:evs){
    String d=e["event_date"].as<String>();if(d!=day)continue;
    String group=e["group_name"].as<String>();
    if(group.length() && (number==0 || group!=findStudentGroup(number)))continue;
    int st=timeMinute(e["opens"].as<String>()),normal=timeMinute(e["deadline"].as<String>()),closing=normal+e["late_minutes"].as<int>();
    if(st<=nowm&&nowm<=closing){active++;result=nowm<=normal?"PRESENT":"RED_MARK";}
  }
  return active>1?"MULTIPLE_OPEN_SESSIONS":active==0?"CLOSED":result;
}
static String matchStudentName(int number){
  JsonArray students=configDoc["students"].as<JsonArray>();
  for(JsonObject s:students)if(s["fingerprint_number"].as<int>()==number)return s["name"].as<String>();
  return "Student " + String(number);
}
static bool loadConfig(){
 if(!sdOK||!lockSD())return false;
 File f=SD.open("/config.json",FILE_READ);if(!f){unlockSD();return false;}
 DeserializationError err=deserializeJson(configDoc,f);f.close();unlockSD();return !err;
}
static String queueFile="/queue.jsonl";
String recordAttendance(uint16_t slot,uint16_t confidence){
  if(!rtcOK||rtc.lostPower())return "RTC NOT SET";
  uint32_t utc=rtc.now().unixtime();if(utc<1760000000UL)return "INVALID RTC";
  String phase=findWindow(utc,studentFromSlot(slot));if(phase!="PRESENT"&&phase!="RED_MARK")return phase;
  if(!sdOK)return "SD ERROR";
  StaticJsonDocument<300> doc;
  doc["event_id"]=String(SPA_DEVICE_ID)+"-"+String(utc)+"-"+String(slot+1)+"-"+String(++nextSeq);
  doc["slot"]=slot+1;doc["confidence"]=confidence;
  doc["at_ms"]=(uint64_t)utc*1000ULL;
  String line;serializeJson(doc,line);
  if(!lockSD())return "SD BUSY";
  File file=SD.open(queueFile,FILE_APPEND);
  if(!file){unlockSD();return "SD WRITE ERROR";}
  line += '\n';
  size_t n=file.print(line);file.flush();file.close();unlockSD();
  if(n!=line.length())return "SD WRITE INCOMPLETE";
  lastMark=matchStudentName(studentFromSlot(slot))+" "+phase;
  return phase;
}
static void drawHeader(){
 tft.fillScreen(ST77XX_NAVY);tft.setTextColor(ST77XX_WHITE,ST77XX_NAVY);
 tft.setTextSize(1);tft.setCursor(6,6);tft.print("SMART PRAYER");
 tft.drawFastHLine(6,22,148,ST77XX_CYAN);
}
void updateDeviceUI(){
 if(millis()-lastDisplay<1000)return;lastDisplay=millis();
 if(!lockSD())return;
 drawHeader();tft.setTextSize(2);
 if(!rtcOK){tft.setTextColor(ST77XX_RED);tft.setCursor(6,38);tft.print("RTC unavailable");unlockSD();return;}
 uint32_t unixTime=rtc.now().unixtime();DateTime local(unixTime+19800);
 char str[24];snprintf(str,sizeof(str),"%02d:%02d:%02d",local.hour(),local.minute(),local.second());
 tft.setCursor(8,34);tft.setTextSize(2);tft.print(str);
 String phase=findWindow(unixTime);
 tft.setTextSize(1);tft.setCursor(6,62);
 tft.setTextColor(phase=="PRESENT"?ST77XX_GREEN:phase=="RED_MARK"?ST77XX_RED:ST77XX_YELLOW,ST77XX_NAVY);
 tft.print(phase.substring(0,24));
 tft.setTextColor(ST77XX_WHITE,ST77XX_NAVY);tft.setTextSize(1);
 tft.setCursor(6,82);tft.print(lastMark.substring(0,24));
 tft.setCursor(6,108);tft.print(sdOK?"SD READY":"SD ERROR");
 tft.setCursor(92,108);tft.print(WiFi.status()==WL_CONNECTED?"ONLINE":"OFFLINE");
 unlockSD();
}
static void checkFingerprintLayout() {
  if (!sensorOK) { legacyTemplatesDetected = false; return; }
  if (sdOK && lockSD()) {
    bool marker = SD.exists("/slot-layout-v2");
    unlockSD();
    if (marker) { legacyTemplatesDetected = false; return; }
    if (storedCount == 0) {
      if (lockSD()) {
        File f = SD.open("/slot-layout-v2", FILE_WRITE);
        if (f) { f.print("2"); f.flush(); f.close(); }
        unlockSD();
      }
      legacyTemplatesDetected = false;
      return;
    }
  }
  legacyTemplatesDetected = storedCount > 0;
}

static void clearLegacyFingerprintDatabase() {
  if (!sensorOK) { server.send(503,"text/plain","R503Pro sensor is not connected."); return; }
  if (!sdOK) { server.send(503,"text/plain","SD card is required to record the new slot-layout version."); return; }
  uint8_t code = finger.emptyDatabase();
  if (code != FINGERPRINT_OK) { server.send(503,"text/plain","R503Pro database clear failed. Sensor code 0x" + String(code,HEX)); return; }
  recount();
  if (!lockSD()) { server.send(503,"text/plain","SD card busy after database clear."); return; }
  File marker = SD.open("/slot-layout-v2", FILE_WRITE);
  bool markerWritten = false;
  if (marker) { marker.print("2"); marker.flush(); markerWritten = true; marker.close(); }
  unlockSD();
  if (!markerWritten) { server.send(500,"text/plain","Fingerprints were cleared but slot-layout marker could not be saved."); return; }
  legacyTemplatesDetected = false;
  server.send(200,"text/plain","Old fingerprint database cleared. New 750-student layout is ready; re-enroll students.");
}

static void restoreLogSequence() {
  if (!sdOK || !lockSD()) return;
  File f = SD.open("/fingerprint.csv", FILE_READ);
  if (f) {
    size_t size = f.size();
    if (size > 128) { f.seek(size - 128); f.readStringUntil(10); }
    while (f.available()) {
      String row = f.readStringUntil(10); row.trim();
      int comma = row.indexOf(',');
      if (comma > 0 && !row.startsWith("sequence,")) nextLogSequence = (uint32_t)row.substring(0, comma).toInt();
    }
    f.close();
  }
  unlockSD();
}

void initHardware(){
  sdMutex=xSemaphoreCreateMutex();
  SPI.begin(18,19,23);
  // Both devices share SPI: keep the inactive chip-select HIGH before either init.
  pinMode(PIN_TFT_CS,OUTPUT);digitalWrite(PIN_TFT_CS,HIGH);
  pinMode(PIN_SD_CS,OUTPUT);digitalWrite(PIN_SD_CS,HIGH);
  pinMode(PIN_TFT_BL,OUTPUT);digitalWrite(PIN_TFT_BL,HIGH);
  tft.initR(INITR_BLACKTAB);tft.setRotation(1);digitalWrite(PIN_TFT_CS,HIGH);drawHeader();
  sdOK=SD.begin(PIN_SD_CS,SPI,4000000);
  Wire.begin(21,22);rtcOK=rtc.begin();
  if(sdOK){loadConfig();restoreLogSequence();}
  checkFingerprintLayout();
  if(rtcOK && rtc.lostPower())Serial.println("RTC battery/time lost. Connect Wi-Fi to sync NTP.");
}
static void syncRtcNTP(){
 if(!rtcOK||WiFi.status()!=WL_CONNECTED)return;
 configTime(0,0,"pool.ntp.org","time.google.com");
 time_t n=time(nullptr);if(n>1760000000)rtc.adjust(DateTime((uint32_t)n));
}
static bool cloudRequest(bool get,String endpoint,String body,String &response){
 if(WiFi.status()!=WL_CONNECTED || !strlen(SPA_API_URL) || !strlen(SPA_DEVICE_KEY) || !strlen(SPA_ROOT_CA))return false;
 WiFiClientSecure client;client.setCACert(SPA_ROOT_CA);
 HTTPClient http;String url=String(SPA_API_URL)+endpoint;
 if(!http.begin(client,url))return false;
 http.setTimeout(8000);http.addHeader("Authorization",String("Device ")+SPA_DEVICE_KEY);
 int status;
 if(get)status=http.GET();
 else {http.addHeader("Content-Type","application/json");status=http.POST(body);}
 if(status==200)response=http.getString();
 http.end();return status==200;
}
static void handleConfigUpload() {
  if (!sdOK) { server.send(503,"text/plain","SD card unavailable."); return; }
  String body = server.arg("plain");
  if (body.length() < 2 || body.length() > 60000) {
    server.send(413,"text/plain","Configuration payload must be between 2 and 60000 bytes."); return;
  }
  DynamicJsonDocument incoming(65536);
  DeserializationError error = deserializeJson(incoming, body);
  if (error || !incoming.is<JsonObject>()) {
    server.send(400,"text/plain","Invalid configuration JSON."); return;
  }
  JsonArray students = incoming["students"].as<JsonArray>();
  JsonArray schedules = incoming["schedules"].as<JsonArray>();
  JsonArray events = incoming["events"].as<JsonArray>();
  if (students.isNull() || schedules.isNull() || events.isNull() || students.size() > 750 || schedules.size() > 5 || events.size() > 600) {
    server.send(400,"text/plain","Configuration needs students (max 750), schedules (max 5) and events (max 600)."); return;
  }
  bool seen[751] = {false};
  for (JsonObject student : students) {
    int number = student["fingerprint_number"] | 0;
    if (number < 1 || number > 750 || seen[number] || !student["name"].is<const char*>()) {
      server.send(400,"text/plain","Invalid or duplicate student fingerprint number. Use unique numbers 1–750."); return;
    }
    seen[number] = true;
  }
  if (!lockSD()) { server.send(503,"text/plain","SD card busy; retry configuration sync."); return; }
  File out = SD.open("/config.tmp", FILE_WRITE);
  if (!out) { unlockSD(); server.send(500,"text/plain","Cannot create SD configuration file."); return; }
  size_t written = serializeJson(incoming, out);
  out.flush(); out.close();
  if (!written) { SD.remove("/config.tmp"); unlockSD(); server.send(500,"text/plain","SD configuration write failed."); return; }
  SD.remove("/config.json");
  bool renamed = SD.rename("/config.tmp", "/config.json");
  unlockSD();
  if (!renamed || !loadConfig()) { server.send(500,"text/plain","Configuration was written but could not be activated."); return; }
  server.send(200,"application/json","{\"ok\":true,\"students\":" + String(students.size()) + ",\"schedules\":" + String(schedules.size()) + ",\"events\":" + String(events.size()) + "}");
}

static void refreshConfig(){
 String body;if(!cloudRequest(true,"/api/v1/device/config","",body))return;
 DynamicJsonDocument fresh(65536);
 if(deserializeJson(fresh,body))return;
 if(!fresh["ok"].as<bool>())return;
 // Server wraps payload in {ok,data}; keep only the actual config.
 String compact;serializeJson(fresh["data"],compact);
 if(!sdOK||!lockSD())return;
 File out=SD.open("/config.tmp",FILE_WRITE);
 if(out){out.print(compact);out.flush();out.close();SD.remove("/config.json");SD.rename("/config.tmp","/config.json");}
 unlockSD();loadConfig();
}
static uint32_t readSyncPosition(){
 if(!lockSD())return 0;
 File f=SD.open("/sync.pos",FILE_READ);uint32_t val=f?(uint32_t)f.parseInt():0;if(f)f.close();unlockSD();return val;
}
static void storeSyncPosition(uint32_t pos){
 if(!lockSD())return;
 File f=SD.open("/sync.tmp",FILE_WRITE);
 if(f){f.print(pos);f.flush();f.close();SD.remove("/sync.pos");SD.rename("/sync.tmp","/sync.pos");}
 unlockSD();
}
static void uploadBatch(){
 if(!sdOK||WiFi.status()!=WL_CONNECTED)return;
 uint32_t start=readSyncPosition();
 if(!lockSD())return;
 File f=SD.open(queueFile,FILE_READ);
 if(!f){unlockSD();return;}
 if(start>(uint32_t)f.size())start=0;
 f.seek(start);
 DynamicJsonDocument batch(8192);JsonArray events=batch.createNestedArray("events");
 uint32_t next=start;
 while(f.available() && events.size()<20){
   String row=f.readStringUntil('\n');
   // Older journals used println(), which leaves a carriage return after readStringUntil().
   row.trim();
   if(!row.endsWith("}"))break;
   StaticJsonDocument<400> obj;if(deserializeJson(obj,row))break;
   events.add(obj.as<JsonObject>());next=f.position();
 }
 f.close();unlockSD();
 if(events.size()==0)return;
 String json,resp;serializeJson(batch,json);
 if(cloudRequest(false,"/api/v1/device/scans",json,resp)){
   DynamicJsonDocument ack(8192);
   if(deserializeJson(ack,resp)==DeserializationError::Ok && ack["ok"].as<bool>())storeSyncPosition(next);
 }
}
void uploadTask(void*){
 uint32_t lastPush=0,lastConfig=0,lastNTP=0;
 for(;;){
   if(WiFi.status()==WL_CONNECTED){
      uint32_t now=millis();
      if(now-lastNTP>60000UL || lastNTP==0){syncRtcNTP();lastNTP=now;}
      if(now-lastConfig>300000UL || lastConfig==0){refreshConfig();lastConfig=now;}
      if(now-lastPush>10000UL || lastPush==0){uploadBatch();lastPush=now;}
   }
   vTaskDelay(pdMS_TO_TICKS(500));
 }
}
void beginUploadWorker(){xTaskCreatePinnedToCore(uploadTask,"UploadWorker",10000,nullptr,1,nullptr,0);}
HardwareSerial fpSerial(2); // UART2: GPIO16 RX, GPIO17 TX
Adafruit_Fingerprint finger(&fpSerial);
WebServer server(80);

const char *AP_SSID = SPA_AP_SSID;
const char *AP_PASS = SPA_AP_PASSWORD;
const uint16_t MAX_STUDENTS = 750;
const uint8_t SCANS_PER_TEMPLATE = 6;
// R503Pro manual lists GREEN as Aura LED color index 0x04.
const uint8_t R503PRO_LED_GREEN = 0x04;

// -------- BUZZER CONFIGURATION --------
#define BUZZER_PIN 14  // GPIO5; does not conflict with fingerprint D5/D6.
const bool PASSIVE_BUZZER = true; // false for an ACTIVE buzzer (fixed pitch).

struct SoundNote { uint16_t hz; uint16_t onMs; uint16_t gapMs; };
const SoundNote SOUND_MATCH[] = {
  {1319, 95, 60}, {2093, 160, 0}   // Two cheerful ascending notes
};
const SoundNote SOUND_FAIL[] = {
  {523, 170, 70}, {330, 280, 0}    // Two low descending notes
};
const SoundNote SOUND_REGISTER[] = {
  {784, 85, 55}, {1047, 95, 55}, {1319, 105, 55}, {1760, 220, 0}
};
const SoundNote SOUND_CAPTURE[] = { {1850, 65, 0} };
const SoundNote SOUND_LATE[] = { {880,125,65},{740,180,0} }; // one chirp per completed capture
const SoundNote *soundNotes = nullptr;
uint8_t soundLength = 0;
uint8_t soundIndex = 0;
bool soundOnPhase = false;
unsigned long soundPhaseStart = 0;

void buzzerOff() {
  if (PASSIVE_BUZZER) noTone(BUZZER_PIN);
  else digitalWrite(BUZZER_PIN, LOW);
}

void beginSoundStep() {
  if (!soundNotes || soundIndex >= soundLength) {
    buzzerOff();
    soundNotes = nullptr;
    return;
  }
  soundOnPhase = true;
  soundPhaseStart = millis();
  if (PASSIVE_BUZZER) tone(BUZZER_PIN, soundNotes[soundIndex].hz);
  else digitalWrite(BUZZER_PIN, HIGH);
}

// Schedules a sound without blocking fingerprint scanning or the Wi-Fi server.
void playSound(uint8_t kind) {
  buzzerOff();
  soundNotes = nullptr;
  if (kind == 1) {
    soundNotes = SOUND_MATCH;
    soundLength = sizeof(SOUND_MATCH) / sizeof(SOUND_MATCH[0]);
  } else if (kind == 2) {
    soundNotes = SOUND_FAIL;
    soundLength = sizeof(SOUND_FAIL) / sizeof(SOUND_FAIL[0]);
  } else if (kind == 3) {
    soundNotes = SOUND_REGISTER;
    soundLength = sizeof(SOUND_REGISTER) / sizeof(SOUND_REGISTER[0]);
  } else if (kind == 5) {
    soundNotes = SOUND_LATE;
    soundLength = sizeof(SOUND_LATE) / sizeof(SOUND_LATE[0]);
  } else if (kind == 4) {
    soundNotes = SOUND_CAPTURE;
    soundLength = sizeof(SOUND_CAPTURE) / sizeof(SOUND_CAPTURE[0]);
  } else {
    return;
  }
  soundIndex = 0;
  beginSoundStep();
}

void updateSound() {
  if (!soundNotes) return;
  unsigned long elapsed = millis() - soundPhaseStart;
  if (soundOnPhase) {
    if (elapsed < soundNotes[soundIndex].onMs) return;
    buzzerOff();
    soundOnPhase = false;
    soundPhaseStart = millis();
  }
  if (!soundOnPhase && millis() - soundPhaseStart >= soundNotes[soundIndex].gapMs) {
    soundIndex++;
    beginSoundStep();
  }
}


bool sensorOK = false;
uint16_t sensorCapacity = 0;
uint16_t storedCount = 0;
uint16_t activeStudent = 1;
uint8_t activeTemplate = 1;   // 1 or 2
bool activeSecondaryEnabled = false;
bool legacyTemplatesDetected = false;
uint8_t completedInTemplate = 0; // 0..6, counted from sensor step replies
uint8_t templatesSaved = 0;
int matchedSlot = -1;
int matchedStudent = -1;
uint16_t matchConfidence = 0;
unsigned long searchMs = 0; // recognition processing time after capture progress
unsigned long firstCaptureAt = 0;
String statusText = "Starting...";
String statusStyle = "working";
enum State : uint8_t { ST_IDLE, ST_ENROLL_ACTIVE, ST_WAIT_LIFT, ST_IDENTIFY_ACTIVE, ST_WAIT_CLEAR, ST_CANCELING };
State state = ST_IDLE;
unsigned long stateStart = 0;
unsigned long lastPoll = 0;
// Packet parser for unsolicited multi-step 0x31/0x32 replies.
uint8_t rxPacket[40];
uint8_t rxPos = 0;
uint8_t rxExpected = 0;
unsigned long rxLastByte = 0;
const uint8_t MATCH_SECURITY_LEVEL = 3; // Accuracy baseline. Do not lower casually.

// Continuous recognition (rapid testing). The sensor is only re-armed after
// getImage() has reported NOFINGER twice, so a held finger is not counted twice.
bool rapidMode = false;
bool retryAfterCancel = false;
uint8_t noFingerSamples = 0;
uint16_t rapidMatches = 0;
uint16_t rapidFailures = 0;
uint8_t lastResultKind = 0; // 0=none,1=match,2=unknown,4=error

// RAM-only diagnostic log. Does not write flash on every scan.
// Export CSV before power-down; the oldest entry is overwritten when full.
const uint16_t MAX_LOGS = 350;
struct LogEntry {
  uint32_t sequence;
  uint32_t uptimeMs;
  uint16_t student;
  uint16_t slot;
  uint16_t score;
  uint16_t durationMs;
  uint8_t kind; // 1=match,2=unknown,3=enrolled,4=error
};
LogEntry logBook[MAX_LOGS];
uint16_t logHead = 0;
uint16_t logCount = 0;
uint32_t nextLogSequence = 0;

void appendLog(uint8_t kind, uint16_t student, uint16_t slot,
               uint16_t score, unsigned long durationMs) {
  uint16_t at;
  if (logCount < MAX_LOGS) {
    at = (logHead + logCount) % MAX_LOGS;
    logCount++;
  } else {
    at = logHead;
    logHead = (logHead + 1) % MAX_LOGS;
  }
  LogEntry &e = logBook[at];
  e.sequence = ++nextLogSequence;
  e.uptimeMs = millis();
  e.kind = kind;
  e.student = student;
  e.slot = (kind==1 || kind==3) ? slot+1 : slot;
  e.score = score;
  e.durationMs = durationMs > 65535UL ? 65535 : (uint16_t)durationMs;

  // Durable diagnostic history is separate from the attendance queue.
  if (sdOK && lockSD()) {
    File logFile = SD.open("/fingerprint.csv", FILE_APPEND);
    if (logFile) {
      if (logFile.size() == 0) logFile.println("sequence,utc_epoch,uptime_ms,result,student_id,template_slot,confidence,processing_ms");
      const char *label = kind==1 ? "MATCH" : kind==2 ? "UNKNOWN" : kind==3 ? "ENROLLED" : "ERROR";
      uint32_t utc = (rtcOK && !rtc.lostPower()) ? rtc.now().unixtime() : 0;
      logFile.printf("%lu,%lu,%lu,%s,%u,%u,%u,%u\n",
        (unsigned long)e.sequence,(unsigned long)utc,(unsigned long)e.uptimeMs,
        label,(unsigned)e.student,(unsigned)e.slot,(unsigned)e.score,(unsigned)e.durationMs);
      logFile.flush(); logFile.close();
    }
    unlockSD();
  }
}

// Only time since boot is available: no RTC is connected yet.
void handleLogs() {
  uint32_t after = server.hasArg("after") ? (uint32_t)server.arg("after").toInt() : 0;
  String result = "{\"items\":[";
  uint8_t sent = 0;
  bool first = true, more = false;

  // Read only the recent SD journal tail; the CSV archive survives reboots.
  if (sdOK && lockSD()) {
    File f = SD.open("/fingerprint.csv", FILE_READ);
    if (f) {
      size_t logSize = f.size();
      if (logSize > 50000) { f.seek(logSize - 50000); f.readStringUntil('\n'); }
      while (f.available()) {
        String row = f.readStringUntil('\n');
        row.trim();
        if (!row.length() || row.startsWith("sequence,")) continue;
        String fields[8];
        int from = 0;
        for (int k=0;k<7;k++) {
          int comma = row.indexOf(',', from);
          if (comma < 0) { from = -1; break; }
          fields[k] = row.substring(from, comma);
          from = comma + 1;
        }
        if (from < 0) continue;
        fields[7] = row.substring(from);
        uint32_t seq = (uint32_t)fields[0].toInt();
        if (seq <= after) continue;
        if (sent >= 40) { more = true; break; }
        uint8_t kind = fields[3] == "MATCH" ? 1 : fields[3] == "UNKNOWN" ? 2 :
                       fields[3] == "ENROLLED" ? 3 : 4;
        if (!first) result += ',';
        first = false;
        uint32_t utc = (uint32_t)fields[1].toInt();
        uint64_t displayTime = utc ? (uint64_t)utc * 1000ULL : (uint32_t)fields[2].toInt();
        char displayTimeText[24]; snprintf(displayTimeText, sizeof(displayTimeText), "%llu", (unsigned long long)displayTime);
        result += String("[") + String(seq) + ',' + String(displayTimeText) + ',' + String(kind) + ',' +
                  fields[4] + ',' + fields[5] + ',' + fields[6] + ',' + fields[7] + ']';
        sent++;
      }
      f.close();
    }
    unlockSD();
  } else {
    // Fallback diagnostics if the SD card is unavailable.
    for (uint16_t i = 0; i < logCount; i++) {
      const LogEntry &e = logBook[(logHead + i) % MAX_LOGS];
      if (e.sequence <= after) continue;
      if (sent >= 40) { more = true; break; }
      if (!first) result += ',';
      first = false;
      result += String("[") + String(e.sequence) + ',' + String(e.uptimeMs) + ',' +
                String(e.kind) + ',' + String(e.student) + ',' + String(e.slot) + ',' +
                String(e.score) + ',' + String(e.durationMs) + ']';
      sent++;
    }
  }
  result += "],\"more\":";
  result += more ? "true}" : "false}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200,"application/json",result);
}
void handleCsv() {
  server.sendHeader("Content-Disposition", "attachment; filename=R503Pro_fingerprint_log.csv");
  if (!sdOK || !lockSD()) { server.send(503,"text/plain","SD card unavailable; persistent log cannot be exported."); return; }
  File f = SD.open("/fingerprint.csv", FILE_READ);
  if (!f) { unlockSD(); server.send(404,"text/plain","No fingerprint log has been recorded yet."); return; }
  server.streamFile(f,"text/csv");
  f.close();
  unlockSD();
}
void clearLogs() {
  logHead = 0;
  logCount = 0;
  bool removed = false;
  if (sdOK && lockSD()) { removed = SD.remove("/fingerprint.csv"); unlockSD(); }
  server.send(200,"text/plain",
    removed ? "Fingerprint diagnostic log cleared from SD. Attendance queue was not changed." :
    sdOK ? "No diagnostic log file existed; attendance queue was not changed." : "SD unavailable; RAM log cleared only.");
}

const char PAGE[] PROGMEM = R"HTML(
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
<header><h1>Fingerprint Attendance Console</h1><p>R503Pro · ESP32 · 750 Students · Register fingerprint · AutoIdentify</p></header>
<section class="card"><div class="stats">
<div class="stat"><span>Sensor</span><strong id="connection">Checking</strong></div>
<div class="stat"><span>Stored templates</span><strong id="stored">–</strong></div>
<div class="stat"><span>Capacity</span><strong id="capacity">–</strong></div>\n<div class="stat"><span>SD card</span><strong id="sdstatus">–</strong></div>\n<div class="stat"><span>RTC clock</span><strong id="rtcstatus">–</strong></div>
<div id="legacyWarning" class="notice" hidden>Old fingerprint templates from the previous slot layout were detected. Scanning, registration and deletion are blocked to prevent incorrect student matches. Clearing is permanent and requires re-enrolling all students. <button type="button" onclick="clearLegacyDatabase()">Clear old fingerprint database</button></div>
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
<h2>Fingerprint registration · 6 captures per finger</h2>
<label for="student">Student number (1–750)</label><input id="student" type="number" min="1" max="750" value="1" inputmode="numeric">
<label class="muted" style="display:flex;gap:8px;align-items:center;margin-top:10px"><input id="secondary" type="checkbox" style="width:auto"> Enable optional secondary fingerprint (different finger)</label>
<p class="muted">Use one finger for the primary template (6 captures). Enable the optional secondary template to register a DIFFERENT finger with another 6 captures. A short chirp plays after each successful capture.</p>
<div class="buttons"><button id="enroll" onclick="action('enroll')">AutoEnroll 6+6</button><button id="scan" class="gray" onclick="action('scan')">One-shot scan</button><button id="del" class="red" onclick="action('delete')">Delete two templates</button><button id="cancel" class="gray" onclick="action('cancel')" disabled>Cancel</button></div>
<div class="notice">Enrollment never overwrites occupied slots. Template 1 uses one finger for 6 captures; Template 2 requires a different finger for 6 captures. The sensor rejects duplicate fingerprints.</div>
</section>
<section class="card">
<h2>Live sensor status</h2><div id="status">Connecting…</div>
<div class="progress"><div id="bar"></div></div>
<div class="smallrow"><span id="templateProgress">Template –</span><span id="scanProgress">0 / 12 scans</span></div>
</section>
<section class="card">
<h2>Live recognition log</h2><p class="muted">Most recent entries at the top. Live view holds the latest 350 entries in RAM; CSV export is saved on the SD card and survives ESP32 restart. Attendance queue data is stored separately.</p>
<div class="buttons"><button onclick="downloadCsv()" class="gray">⬇ Export CSV</button><button class="gray" onclick="clearLog()">Clear log</button></div>
<div class="scroll"><table><thead><tr><th>Uptime</th><th>Result</th><th>Student ID</th><th>Slot</th><th>Score</th><th>Process (ms)</th></tr></thead><tbody id="logBody"><tr id="empty"><td colspan="6">No scans recorded yet.</td></tr></tbody></table></div>
</section>
<section class="card"><h2>Test buzzer sounds</h2><div class="buttons"><button class="gray" onclick="testSound('capture')">Scan chirp</button><button class="gray" onclick="testSound('success')">Success</button><button class="gray" onclick="testSound('fail')">Failure</button><button class="gray" onclick="testSound('register')">Registration melody</button></div></section>
<footer>Local Wi-Fi: SmartPrayer-Device · http://192.168.4.1 · Student logs are temporary test data</footer>
<script>
let busy=false,lastSeq=0,fetchingLog=false;
let adminKey='';
function getAdminKey(){
 if(!adminKey)adminKey=prompt('Enter the device administration key (for enrollment/deletion):')||'';
 return adminKey;
}
function adminHeaders(){return {'X-Device-Admin':getAdminKey()};}

const $=id=>document.getElementById(id);
function fmtTime(ms){let s=Math.floor(ms/1000);const h=Math.floor(s/3600);s%=3600;return h.toString().padStart(2,'0')+':'+Math.floor(s/60).toString().padStart(2,'0')+':'+(s%60).toString().padStart(2,'0')}
function fmtLogTime(value){if(value>1000000000000)return new Intl.DateTimeFormat('en-GB',{timeZone:'Asia/Colombo',hour:'2-digit',minute:'2-digit',second:'2-digit'}).format(new Date(value));return fmtTime(value)}
async function refresh(){
 try{
  const r=await fetch('/status',{cache:'no-store'}),s=await r.json();
  $('connection').textContent=s.connected?'Connected':'Offline';$('stored').textContent=s.stored;$('capacity').textContent=s.capacity||'–';$('sdstatus').textContent=s.sd_ready?'Ready':'Error';$('rtcstatus').textContent=s.rtc_ready?'Ready':'Error';
  const st=$('status');st.textContent=s.message;st.className=s.style;
  $('legacyWarning').hidden=!s.legacy_layout;
  $('templateProgress').textContent=s.template===2?'Secondary finger':'Primary finger';const target=s.target||6;$('scanProgress').textContent=s.completed+' / '+target+' captures';$('bar').style.width=(s.completed/target*100)+'%';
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
async function clearLegacyDatabase(){if(!confirm('This permanently deletes every fingerprint stored in the R503Pro sensor. Continue only if you are ready to re-enroll all students.'))return;try{const r=await fetch('/legacy/clear',{method:'POST',headers:adminHeaders()});const message=await r.text();if(!r.ok)alert(message);else alert(message);}catch(e){alert('Could not contact ESP32')}await refresh();}
async function action(name){
 const id=$('student').value;
 if(name==='enroll'&&!confirm('Enroll student '+id+' using '+($('secondary').checked?'12 captures (two different fingers)':'6 captures (primary finger only)')+'? Selected slots must be empty.'))return;
 if(name==='delete'&&!confirm('Delete both fingerprint slots for student '+id+'?'))return;
 try{const r=await fetch('/'+name,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded',...adminHeaders()},body:'student='+encodeURIComponent(id)+(name==='enroll'&&$('secondary').checked?'&secondary=1':'')});if(!r.ok)alert(await r.text())}catch(e){alert('Could not contact ESP32')}
 await refresh();
}
async function rapid(which){
 try{const r=await fetch('/rapid/'+which,{method:'POST',headers:adminHeaders()});if(!r.ok)alert(await r.text())}catch(e){alert('Could not contact ESP32')}
 await refresh();
}
async function testSound(type){try{const r=await fetch('/beep?type='+type,{method:'POST',headers:adminHeaders()});if(!r.ok)alert(await r.text())}catch(e){alert('Buzzer test connection error')}}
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
   const cells=[fmtLogTime(uptime),type[0],sid||'–',slot||'–',score||'–',duration];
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
)HTML";


void say(const String &s) { statusText = s; Serial.println(s); }

// Never issue ordinary Adafruit commands while the sensor is running
// AutoEnroll or AutoIdentify. The sensor sends its own asynchronous replies.
void setRing(uint8_t color) {
  if (!sensorOK || state == ST_ENROLL_ACTIVE || state == ST_IDENTIFY_ACTIVE || state == ST_CANCELING) return;
  finger.LEDcontrol(FINGERPRINT_LED_ON, 0, color);
}

void finish(const String &message, const String &style) {
  state = ST_IDLE;
  statusStyle = style;
  say(message);
  if (style == "error") setRing(FINGERPRINT_LED_RED);
  else if (style == "ok") setRing(R503PRO_LED_GREEN);
  else setRing(FINGERPRINT_LED_BLUE);
}

void recount() {
  // Safe ONLY when native automatic commands are fully finished.
  if (sensorOK && state != ST_ENROLL_ACTIVE && state != ST_IDENTIFY_ACTIVE &&
      state != ST_CANCELING && finger.getTemplateCount() == FINGERPRINT_OK) {
    storedCount = finger.templateCount;
  }
}

// ----- Raw R503Pro UART protocol: EF 01, 4-byte address, PID, length,
// command, parameters, checksum (big-endian). Default address FFFFFFFF.
void discardOldPackets() {
  while (fpSerial.available()) fpSerial.read();
  rxPos = 0;
  rxExpected = 0;
}

void sendFP(uint8_t command, const uint8_t *params, uint8_t n) {
  uint16_t length = n + 3; // instruction + parameters + 2-byte checksum
  uint16_t sum = 0x01 + (length >> 8) + (length & 0xFF) + command;
  const uint8_t start[] = {0xEF,0x01,0xFF,0xFF,0xFF,0xFF,0x01};
  fpSerial.write(start, sizeof(start));
  fpSerial.write((uint8_t)(length >> 8));
  fpSerial.write((uint8_t)length);
  fpSerial.write(command);
  for (uint8_t i = 0; i < n; i++) {
    fpSerial.write(params[i]);
    sum += params[i];
  }
  fpSerial.write((uint8_t)(sum >> 8));
  fpSerial.write((uint8_t)sum);
}

// Sensor IDs are zero-based: primary 0..749, optional secondary 750..1499.
uint16_t slotForTemplate(uint16_t student, uint8_t templateNumber) {
  return templateNumber == 1 ? student - 1 : student + 749;
}
uint16_t studentFromSlot(uint16_t slot) {
  return slot < 750 ? slot + 1 : slot - 749;
}

bool validStudent(uint16_t &out) {
  if (!server.hasArg("student")) { server.send(400,"text/plain","Missing student ID."); return false; }
  String x = server.arg("student");
  if (x.length() < 1 || x.length() > 3) { server.send(400,"text/plain","Student must be 1..750."); return false; }
  for (size_t i = 0; i < x.length(); i++) {
    if (x[i] < '0' || x[i] > '9') { server.send(400,"text/plain","Invalid student ID."); return false; }
  }
  long n = x.toInt();
  if (n < 1 || n > MAX_STUDENTS) { server.send(400,"text/plain","Student must be 1..750."); return false; }
  out = (uint16_t)n;
  return true;
}

bool ready() {
  if (!sensorOK) { server.send(503,"text/plain","Sensor unavailable."); return false; }
  if (state != ST_IDLE || rapidMode) { server.send(409,"text/plain","Operation running. Stop continuous scanning or cancel first."); return false; }
  return true;
}

void sendStatus() {
  uint8_t done = (activeTemplate == 2 ? 6 : 0) + completedInTemplate;
  if (state == ST_WAIT_LIFT && activeTemplate == 1) done = 6;
  uint8_t target = activeSecondaryEnabled ? 12 : 6;
  if (done > target) done = target;
  String json;
  json.reserve(400);
  json += "{\"connected\":" + String(sensorOK ? "true" : "false");
  json += ",\"busy\":" + String(state != ST_IDLE ? "true" : "false");
  json += ",\"rapid\":" + String(rapidMode ? "true" : "false");
  json += ",\"rapid_matches\":" + String(rapidMatches);
  json += ",\"rapid_failures\":" + String(rapidFailures);
  json += ",\"last_kind\":" + String(lastResultKind);
  json += ",\"stored\":" + String(storedCount);
  json += ",\"capacity\":" + String(sensorCapacity);
  json += ",\"sd_ready\":" + String(sdOK ? "true" : "false");
  json += ",\"rtc_ready\":" + String(rtcOK ? "true" : "false");
  uint32_t logBytes = 0;
  if (sdOK && lockSD()) {
    File logFile = SD.open("/fingerprint.csv", FILE_READ);
    if (logFile) { logBytes = logFile.size(); logFile.close(); }
    unlockSD();
  }
  json += ",\"log_bytes\":" + String(logBytes);
  json += ",\"template\":" + String(activeTemplate);
  json += ",\"completed\":" + String(done);
  json += ",\"target\":" + String(target);
  json += ",\"secondary_enabled\":" + String(activeSecondaryEnabled ? "true" : "false");
  json += ",\"legacy_layout\":" + String(legacyTemplatesDetected ? "true" : "false");
  json += ",\"matched_slot\":" + String(matchedSlot);
  json += ",\"matched_student\":" + String(matchedStudent);
  json += ",\"confidence\":" + String(matchConfidence);
  json += ",\"search_ms\":" + String(searchMs);
  json += ",\"style\":\"" + statusStyle + "\"";
  // statusText has no unescaped quoted strings or backslashes in our messages.
  json += ",\"message\":\"" + statusText + "\"}";
  server.sendHeader("Cache-Control","no-store");
  server.send(200,"application/json",json);
}

void startNativeEnroll(uint8_t templateNumber) {
  activeTemplate = templateNumber;
  completedInTemplate = 0;
  const uint16_t slot = slotForTemplate(activeStudent, templateNumber);
  // Cover existing ID: NO. Reject duplicate fingerprints for BOTH templates.
  // Template 2 must be a different finger from template 1.
  // Return each step: YES. Require lifting between images: YES.
  const uint8_t params[] = {
    (uint8_t)(slot >> 8), (uint8_t)slot,
    0, 0, 1, 1
  };
  discardOldPackets();
  state = ST_ENROLL_ACTIVE;
  stateStart = millis();
  statusStyle = "working";
  say(templateNumber == 1 ? "Primary template: place the first finger. Scan 1/6; lift between captures." : "Secondary template: use a DIFFERENT finger. Scan 1/6; lift between captures.");
  sendFP(0x31, params, sizeof(params));
}

void doEnroll() {
  if (!sdOK) { server.send(503,"text/plain","SD card is required for safe fingerprint registration operations."); return; }
  if (legacyTemplatesDetected) { server.send(409,"text/plain","Old fingerprint templates detected. Use the explicit Clear old database action before using the 750-student slot layout."); return; }
  if (!ready()) return;
  uint16_t student;
  if (!validStudent(student)) return;
  activeSecondaryEnabled = server.arg("secondary") == "1";
  uint16_t primarySlot = slotForTemplate(student, 1);
  uint16_t secondarySlot = slotForTemplate(student, 2);
  if (sensorCapacity == 0 || primarySlot >= sensorCapacity ||
      (activeSecondaryEnabled && secondarySlot >= sensorCapacity)) {
    server.send(400,"text/plain","Sensor capacity unavailable or selected template slot is out of range."); return;
  }
  // No automatic overwriting. Check only the slots selected for this enrollment.
  uint8_t first = finger.loadModel(primarySlot);
  uint8_t second = activeSecondaryEnabled ? finger.loadModel(secondarySlot) : 0x22;
  if (first == FINGERPRINT_OK || (activeSecondaryEnabled && second == FINGERPRINT_OK)) {
    server.send(409,"text/plain","A selected fingerprint slot is occupied. Delete this student's templates before re-enrolling."); return;
  }
  if (first != 0x22 || (activeSecondaryEnabled && second != 0x22)) {
    server.send(503,"text/plain",
      "Cannot confirm selected slot(s) are empty. Primary sensor code 0x" + String(first, HEX) +
      ", secondary sensor code 0x" + String(second, HEX) +
      ". Empty R503Pro slots must return 0x22."); return;
  }
  activeStudent = student;
  templatesSaved = 0;
  lastResultKind = 0;
  matchedSlot = matchedStudent = -1;
  matchConfidence = 0;
  searchMs = 0;
  setRing(FINGERPRINT_LED_PURPLE);
  startNativeEnroll(1);
  server.send(200,"text/plain","AutoEnroll started: 6 + 6 scans.");
}

void startIdentifyCommand() {
  setRing(FINGERPRINT_LED_BLUE);
  // R503Pro AutoIdentify uses a zero-based start ID and a count (not an end ID).
  uint16_t slotsToSearch = sensorCapacity ? sensorCapacity : 1500;
  if (slotsToSearch > 1500) slotsToSearch = 1500;
  const uint8_t params[] = {
    MATCH_SECURITY_LEVEL,
    0, 0, (uint8_t)(slotsToSearch >> 8), (uint8_t)slotsToSearch,
    1, // return progress packets
    1  // one attempt per AutoIdentify command
  };
  discardOldPackets();
  state = ST_IDENTIFY_ACTIVE;
  stateStart = millis();
  firstCaptureAt = 0;
  statusStyle = "working";
  say(rapidMode ? "READY: Place a finger. Next student will scan automatically after removal."
                : "AutoIdentify: place finger on sensor.");
  sendFP(0x32, params, sizeof(params));
}

void waitForNextFinger(const String &message, const String &style) {
  if (!rapidMode) {
    finish(message, style);
    return;
  }
  state = ST_WAIT_CLEAR;
  stateStart = millis();
  lastPoll = 0;
  noFingerSamples = 0;
  statusStyle = style;
  say(message + " Remove finger for the next student.");
  if (style == "ok") setRing(R503PRO_LED_GREEN);
  else if (style == "error") setRing(FINGERPRINT_LED_RED);
}

void doScan() {
  if (!sdOK) { server.send(503,"text/plain","SD card is required for safe fingerprint attendance operations."); return; }
  if (legacyTemplatesDetected) { server.send(409,"text/plain","Old fingerprint templates detected. Use the explicit Clear old database action before using the 750-student slot layout."); return; }
  if (!ready()) return;
  if (storedCount == 0) { server.send(409,"text/plain","No templates stored yet."); return; }
  rapidMode = false;
  lastResultKind = 0;
  matchedSlot = matchedStudent = -1;
  matchConfidence = 0;
  searchMs = 0;
  startIdentifyCommand();
  server.send(200,"text/plain","One-shot AutoIdentify started.");
}

void doRapidStart() {
  if (!sdOK) { server.send(503,"text/plain","SD card is required for safe fingerprint attendance operations."); return; }
  if (legacyTemplatesDetected) { server.send(409,"text/plain","Old fingerprint templates detected. Use the explicit Clear old database action before using the 750-student slot layout."); return; }
  if (!ready()) return;
  if (storedCount == 0) { server.send(409,"text/plain","Enroll at least one fingerprint first."); return; }
  rapidMode = true;
  rapidMatches = rapidFailures = 0;
  lastResultKind = 0;
  matchedSlot = matchedStudent = -1;
  matchConfidence = 0;
  searchMs = 0;
  startIdentifyCommand();
  server.send(200,"text/plain","Continuous recognition started.");
}

void doRapidStop() {
  if (!rapidMode) { server.send(200,"text/plain","Continuous recognition already stopped."); return; }
  rapidMode = false;
  retryAfterCancel = false;
  if (state == ST_IDENTIFY_ACTIVE) {
    sendFP(0x30, nullptr, 0);
    state = ST_CANCELING;
    stateStart = millis();
    statusStyle = "working";
    say("Stopping continuous scanning; waiting for sensor cancellation acknowledgement...");
  } else {
    finish("Continuous scanning stopped. You can enroll or scan manually.","working");
  }
  server.send(200,"text/plain","Stop requested.");
}

void doDelete() {
  if (legacyTemplatesDetected) { server.send(409,"text/plain","Old fingerprint templates detected. Use the explicit Clear old database action before using the 750-student slot layout."); return; }
  if (!ready()) return;
  uint16_t student;
  if (!validStudent(student)) return;
  uint16_t primarySlot = slotForTemplate(student, 1);
  uint16_t secondarySlot = slotForTemplate(student, 2);
  uint8_t firstDelete = finger.deleteModel(primarySlot);
  uint8_t secondDelete = finger.deleteModel(secondarySlot);
  recount();
  const bool firstGone = firstDelete == FINGERPRINT_OK || firstDelete == 0x22;
  const bool secondGone = secondDelete == FINGERPRINT_OK || secondDelete == 0x22;
  if (firstGone && secondGone) {
    finish("Student " + String(student) + ": primary and secondary slots cleared.", "ok");
    server.send(200,"text/plain","Both templates deleted.");
  } else {
    finish("Delete incomplete: slot1 code " + String(firstDelete) + ", slot2 code " + String(secondDelete) + ".", "error");
    server.send(500,"text/plain",statusText);
  }
}

void doCancel() {
  if (state == ST_ENROLL_ACTIVE || state == ST_IDENTIFY_ACTIVE) {
    rapidMode = false;
    retryAfterCancel = false;
    // Send cancellation to the SENSOR, not just the webpage state.
    sendFP(0x30, nullptr, 0);
    state = ST_CANCELING;
    stateStart = millis();
    say("Cancel requested. Waiting for sensor acknowledgement...");
    server.send(200,"text/plain","Cancel requested.");
  } else if (state == ST_WAIT_CLEAR) {
    rapidMode = false;
    finish("Continuous scanning stopped.","working");
    server.send(200,"text/plain","Stopped.");
  } else if (state == ST_WAIT_LIFT) {
    finish("Enrollment cancelled. Template 1 remains saved; delete both slots to retry.", "error");
    server.send(200,"text/plain","Cancelled.");
  } else {
    server.send(200,"text/plain","No active operation.");
  }
}

void doBeep() {
  const String t = server.arg("type");
  if (t == "success") playSound(1);
  else if (t == "fail") playSound(2);
  else if (t == "register") playSound(3);
  else if (t == "capture") playSound(4);
  else { server.send(400,"text/plain","Unknown sound."); return; }
  server.send(200,"text/plain","Sound queued.");
}

void failOperation(uint8_t code, const String &operation) {
  String msg = operation + " failed. Sensor code 0x" + String(code, HEX) + ".";
  if (code == 0x27) msg += " This fingerprint is already enrolled. Use a genuinely different finger for the secondary template.";
  if (code == 0x26) msg += " Timeout: lift and replace the finger promptly.";
  if (code == 0x07) msg += " Finger image is too small or has too few feature points. Clean and dry the finger, place the centre flat, hold still, and avoid pressing too hard.";
  if (code == 0x06) msg += " Finger image is too disordered. Reposition the finger and keep it still.";
  if (code == 0x03) msg += " The sensor could not complete enrollment. Retry with a clean, dry finger.";
  if (code == 0x0A) msg += " The sensor could not merge the six captures into a template.";
  if (code == 0x0C) msg += " The sensor could not read a template or the stored template is invalid.";
  if (code == 0x18) msg += " Flash write failed; check sensor power stability.";
  if (code == 0x1F) msg += " Fingerprint library is full.";
  if (code == 0x22) msg += " The requested fingerprint template slot is empty.";
  if (code == 0xFC) msg += " Auto command unsupported by this firmware.";
  if (templatesSaved != 0 && operation == "AutoEnroll") msg += " Template 1 already stored. Delete both slots before retrying.";
  finish(msg,"error");
  playSound(2);
}

void onAutoAck(uint8_t code, uint8_t step, uint16_t id, uint16_t score) {
  if (state == ST_CANCELING) return;
  if (state == ST_ENROLL_ACTIVE) {
    if (code != 0) { failOperation(code,"AutoEnroll"); return; }
    if (step >= 1 && step <= 12) {
      if ((step & 1) == 0) {
        uint8_t count = step / 2;
        if (count > completedInTemplate) {
          completedInTemplate = count;
          // One short audible acknowledgement for EACH of all 12 scans.
          playSound(4);
        }
        say("Template " + String(activeTemplate) + "/2: " + String(completedInTemplate) + "/6 scans processed. Remove and reposition finger.");
      } else {
        uint8_t n = (step + 1) / 2;
        say("Template " + String(activeTemplate) + "/2: capturing scan " + String(n) + "/6...");
      }
    } else if (step == 13) say("Checking duplicate fingerprint...");
    else if (step == 14) say("Combining six captures into one template...");
    else if (step == 15) {
      uint16_t expected = slotForTemplate(activeStudent, activeTemplate);
      if (id != expected) { failOperation(0xFE,"AutoEnroll (wrong returned storage ID)"); return; }
      completedInTemplate = 6;
      templatesSaved++;
      state = ST_WAIT_LIFT;
      stateStart = millis();
      recount();
      if (activeTemplate == 1 && activeSecondaryEnabled) {
        say("Primary finger SAVED in slot " + String(id + 1) + ". REMOVE it; then use a DIFFERENT finger for the optional secondary template.");
      } else {
        appendLog(3, activeStudent, id, 0, 0);
        finish("SUCCESS: Student " + String(activeStudent) + " registered. Primary slot " + String(slotForTemplate(activeStudent,1) + 1) +
          (activeSecondaryEnabled ? " and secondary slot " + String(slotForTemplate(activeStudent,2) + 1) : " (secondary disabled)"), "ok");
        playSound(3);
      }
    }
    return;
  }
  if (state != ST_IDENTIFY_ACTIVE) return;
  if (code != 0) {
    searchMs = millis() - (firstCaptureAt ? firstCaptureAt : stateStart);
    matchedSlot = matchedStudent = -1;
    matchConfidence = 0;
    if (code == 0x26) { // native command timed out waiting for a finger: no failure beep
      waitForNextFinger("No finger detected during this attempt.","working");
      return;
    }
    if (code == 0x09) {
      lastResultKind = 2;
      if (rapidMode) rapidFailures++;
      appendLog(2, 0, 0, 0, searchMs);
      waitForNextFinger("UNKNOWN fingerprint. No student matched.", "error");
      playSound(2);
    } else {
      lastResultKind = 4;
      if (rapidMode) rapidFailures++;
      appendLog(4, 0, 0, 0, searchMs);
      if (code == 0xFC) rapidMode = false; // unsupported command, don't retry indefinitely
      waitForNextFinger("AutoIdentify error code 0x" + String(code,HEX) + ".", "error");
      playSound(2);
    }
    return;
  }
  if (step == 1) { firstCaptureAt = millis(); say("Fingerprint captured; processing..."); }
  else if (step == 2) say("Fingerprint processed; searching templates...");
  else if (step == 3) {
    searchMs = millis() - (firstCaptureAt ? firstCaptureAt : stateStart);
    matchedSlot = id + 1;
    matchConfidence = score;
    if (id < 1500) {
      matchedStudent = studentFromSlot(id);
      lastResultKind = 1;
      if (rapidMode) rapidMatches++;
      appendLog(1, matchedStudent, id, score, searchMs);
      String mark=recordAttendance(id,score);
      if(mark=="PRESENT"){
        waitForNextFinger("PRESENT: Student " + String(matchedStudent) + " (slot " + String(id + 1) + ").", "ok");
        playSound(1);
      }else if(mark=="RED_MARK"){
        waitForNextFinger("RED MARK: Student " + String(matchedStudent) + " (slot " + String(id + 1) + ").", "error");
        playSound(5);
      }else{
        waitForNextFinger("NO ATTENDANCE SAVED: " + mark, "error");
        playSound(2);
      }
    } else {
      matchedStudent = -1;
      lastResultKind = 4;
      if (rapidMode) rapidFailures++;
      appendLog(4, 0, id, score, searchMs);
      waitForNextFinger("Sensor returned an unassigned slot " + String(id) + ".", "error");
      playSound(2);
    }
  }
}

// Parses validated R503Pro ACK packets without blocking HTTP processing.
// AutoEnroll ACK payload: confirmation, stage, ID high, ID low.
// AutoIdentify ACK payload: confirmation, stage, ID high, ID low, score high, score low.
void processRx() {
  if (rxPos && millis() - rxLastByte > 350) { rxPos = 0; rxExpected = 0; }
  uint8_t budget = 96;
  while (fpSerial.available() && budget--) {
    uint8_t b = (uint8_t)fpSerial.read();
    rxLastByte = millis();
    if (rxPos == 0 && b != 0xEF) continue;
    if (rxPos == 1 && b != 0x01) { rxPos = 0; continue; }
    rxPacket[rxPos++] = b;
    if (rxPos == 9) {
      uint16_t plen = ((uint16_t)rxPacket[7] << 8) | rxPacket[8];
      if (plen < 3 || ((size_t)9 + plen) > sizeof(rxPacket)) {
        rxPos = 0; rxExpected = 0; continue;
      }
      rxExpected = 9 + plen;
    }
    if (rxExpected && rxPos == rxExpected) {
      uint16_t sum = 0;
      for (uint8_t i = 6; i < rxExpected - 2; i++) sum += rxPacket[i];
      uint16_t got = ((uint16_t)rxPacket[rxExpected - 2] << 8) | rxPacket[rxExpected - 1];
      bool good = rxPacket[6] == 0x07 && sum == got;
      uint8_t payloadSize = rxExpected - 11;
      uint8_t code = rxPacket[9];
      uint8_t step = payloadSize >= 2 ? rxPacket[10] : 0;
      uint16_t id = payloadSize >= 4 ? (((uint16_t)rxPacket[11] << 8) | rxPacket[12]) : 0;
      uint16_t score = payloadSize >= 6 ? (((uint16_t)rxPacket[13] << 8) | rxPacket[14]) : 0;
      rxPos = 0; rxExpected = 0;
      if (!good) { Serial.println("UART checksum/packet error; ignored."); continue; }
      if (state == ST_CANCELING) {
        if (payloadSize == 1) {
          if (code == 0) {
            if (retryAfterCancel && rapidMode) {
              retryAfterCancel = false;
              state = ST_WAIT_CLEAR;
              stateStart = millis();
              noFingerSamples = 0;
              say("Recognition attempt expired; re-arming sensor...");
            } else {
              retryAfterCancel = false;
              finish("Sensor operation stopped. Existing templates remain saved.","working");
            }
          } else {
            rapidMode = false;
            retryAfterCancel = false;
            sensorOK = false;
            finish("Cancel rejected; restart sensor before continuing.","error");
          }
        }
      } else if (state == ST_ENROLL_ACTIVE && (payloadSize == 4 || (payloadSize == 1 && code != 0))) {
        onAutoAck(code, step, id, 0);
      } else if (state == ST_IDENTIFY_ACTIVE && (payloadSize == 6 || (payloadSize == 1 && code != 0))) {
        onAutoAck(code, step, id, score);
      }
    }
  }
}

void processState() {
  if (state == ST_ENROLL_ACTIVE) {
    if (millis() - stateStart > 90000UL) {
      // Don't send more commands until cancel acknowledged.
      sendFP(0x30, nullptr, 0);
      state = ST_CANCELING;
      stateStart = millis();
      say("Enrollment watchdog expired; cancelling sensor command.");
    }
  } else if (state == ST_IDENTIFY_ACTIVE) {
    if (millis() - stateStart > 17000UL) {
      retryAfterCancel = rapidMode;
      sendFP(0x30, nullptr, 0);
      state = ST_CANCELING;
      stateStart = millis();
      say("Recognition timed out; cancelling sensor command.");
    }
  } else if (state == ST_WAIT_CLEAR) {
    if (!rapidMode) {
      finish("Continuous recognition stopped.","working");
      return;
    }
    if (millis() - lastPoll < 85) return;
    lastPoll = millis();
    uint8_t p = finger.getImage();
    if (p == FINGERPRINT_NOFINGER) {
      if (++noFingerSamples >= 2) startIdentifyCommand();
    } else {
      noFingerSamples = 0;
      if (millis() - stateStart > 6500UL && (millis() - stateStart < 6700UL))
        say("Please lift your finger before the next student scans.");
    }
  } else if (state == ST_WAIT_LIFT && activeTemplate == 1) {
    if (millis() - lastPoll < 160) return;
    lastPoll = millis();
    uint8_t p = finger.getImage();
    if (p == FINGERPRINT_NOFINGER) {
      startNativeEnroll(2);
    } else if (millis() - stateStart > 20000UL) {
      finish("Remove finger timeout. Template 1 saved; delete both slots before retrying.","error");
      playSound(2);
    }
  } else if (state == ST_CANCELING && millis() - stateStart > 3000UL) {
    sensorOK = false;
    rapidMode = false;
    retryAfterCancel = false;
    finish("Cancel not acknowledged. Restart ESP32 and sensor before other commands.","error");
  }
}

bool adminAllowed(){
  // If no separate admin key is configured, reuse the private AP password.
  const char *adminKey = strlen(SPA_ADMIN_KEY) >= 12 ? SPA_ADMIN_KEY : SPA_AP_PASSWORD;
  if(strlen(adminKey)<12){server.send(503,"text/plain","Device password is not configured. Add SPA_AP_PASSWORD as a private build secret.");return false;}
  const String received=server.header("X-Device-Admin");
  if(received.length()!=strlen(adminKey)){server.send(403,"text/plain","Device password required.");return false;}
  uint8_t mismatch=0;
  for(size_t i=0;i<received.length();i++)mismatch|=(received[i] ^ adminKey[i]);
  if(mismatch){server.send(403,"text/plain","Incorrect device password.");return false;}
  return true;
}
void setup() {
  pinMode(BUZZER_PIN, OUTPUT);
  buzzerOff();
  Serial.begin(115200);
  delay(300);
  fpSerial.begin(57600,SERIAL_8N1,16,17);
  finger.begin(57600);
  sensorOK = finger.verifyPassword();
  if (sensorOK) {
    if (finger.getParameters() == FINGERPRINT_OK) sensorCapacity = finger.capacity;
    recount();
    finish("Sensor ready. Native AutoEnroll / full-library AutoIdentify enabled.","working");
  } else {
    finish("Sensor not found. Check ESP32 GPIO16/17 and 3.3V wiring.","error");
  }
  initHardware();
  WiFi.mode(WIFI_AP_STA);
  if(strlen(AP_PASS)<12){Serial.println("ERROR: Set a unique AP password of at least 12 characters");}
  else WiFi.softAP(AP_SSID,AP_PASS);
  if (strlen(SPA_WIFI_SSID)) WiFi.begin(SPA_WIFI_SSID,SPA_WIFI_PASSWORD);
  const char* headers[]={"X-Device-Admin"};server.collectHeaders(headers,1);
  server.on("/",HTTP_GET,[](){server.send_P(200,"text/html",PAGE);});
  server.on("/status",HTTP_GET,sendStatus);
  server.on("/config",HTTP_POST,[](){if(adminAllowed())handleConfigUpload();});
  server.on("/legacy/clear",HTTP_POST,[](){if(adminAllowed())clearLegacyFingerprintDatabase();});
  server.on("/enroll",HTTP_POST,[](){if(adminAllowed())doEnroll();});
  server.on("/scan",HTTP_POST,[](){if(adminAllowed())doScan();});
  server.on("/rapid/start",HTTP_POST,[](){if(adminAllowed())doRapidStart();});
  server.on("/rapid/stop",HTTP_POST,[](){if(adminAllowed())doRapidStop();});
  server.on("/logs",HTTP_GET,handleLogs);
  server.on("/logs.csv",HTTP_GET,[](){if(adminAllowed())handleCsv();});
  server.on("/logs/clear",HTTP_POST,[](){if(adminAllowed())clearLogs();});
  server.on("/delete",HTTP_POST,[](){if(adminAllowed())doDelete();});
  server.on("/cancel",HTTP_POST,[](){if(adminAllowed())doCancel();});
  server.on("/beep",HTTP_POST,[](){if(adminAllowed())doBeep();});
  server.begin();
  beginUploadWorker();
  Serial.println("SSID: " + String(AP_SSID));
  Serial.println("Open: http://" + WiFi.softAPIP().toString());
}
void loop() {
  server.handleClient();
  if (state == ST_ENROLL_ACTIVE || state == ST_IDENTIFY_ACTIVE || state == ST_CANCELING) processRx();
  processState();
  updateSound();
  updateDeviceUI();
  yield();
}

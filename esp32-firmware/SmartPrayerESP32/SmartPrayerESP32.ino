#include <memory>
/* Smart Prayer Attendance v5.1.0.
 ESP32-WROOM-32 / R503Pro UART2 16/17, ST7735 CS27 DC26 RST33,
 shared SPI SCK18 MISO19 MOSI23, SD CS5, DS3231 SDA21 SCL22,
 passive buzzer GPIO25, R503Pro wake output GPIO32 (input only).
 Preserves main mapping 1..300, paired native IDs 2N-1 and 2N.
 No template erase on boot. Credentials generated per device and printed on USB.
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
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <time.h>
#include "config.h"
#include <Preferences.h>
#include <esp_system.h>
#include <Adafruit_Fingerprint.h>


static String cfg_ap_ssid = SPA_AP_SSID;
static String cfg_ap_password = SPA_AP_PASSWORD;
static String cfg_admin_key = SPA_ADMIN_KEY;
static String cfg_wifi_ssid = SPA_WIFI_SSID;
static String cfg_wifi_password = SPA_WIFI_PASSWORD;
static String cfg_api_url = SPA_API_URL;
static String cfg_device_id = SPA_DEVICE_ID;
static String cfg_device_key = SPA_DEVICE_KEY;
static String cfg_root_ca = SPA_ROOT_CA;
// 1 = confirmed legacy one-based pairs. 2 = zero-based pairs on an empty reader.
static uint8_t mappingVersion = 0;
bool confirmMapping(uint8_t version);
uint16_t studentFromSlot(uint16_t slot);
static String provisioningLine;
static String randomKey(unsigned n){
  String out;out.reserve(n*2);const char hex[]="0123456789abcdef";
  for(unsigned i=0;i<n;i++){uint8_t b=(uint8_t)esp_random();out+=hex[b>>4];out+=hex[b&15];}
  return out;
}
static void showSetup(){
  Serial.println("SMART PRAYER v5.1.0 - USB setup (keep private)");
  Serial.println("Wi-Fi SSID: "+cfg_ap_ssid);
  Serial.println("Wi-Fi password: "+cfg_ap_password);
  Serial.println("Device admin key: "+cfg_admin_key);
  Serial.println("Dashboard: http://192.168.4.1");
}
static void ensureSetupCredentials(){
  if(cfg_ap_ssid.length()&&cfg_ap_password.length()>=12&&cfg_admin_key.length()>=16)return;
  cfg_ap_ssid="SmartPrayer-Device";cfg_ap_password=randomKey(8);cfg_admin_key=randomKey(16);
  DynamicJsonDocument d(1024);
  d["ap_ssid"]=cfg_ap_ssid;d["ap_password"]=cfg_ap_password;d["admin_key"]=cfg_admin_key;
  d["wifi_ssid"]="";d["wifi_password"]="";d["api_url"]="";d["device_id"]="";d["device_key"]="";d["root_ca"]="";
  String raw;serializeJson(d,raw);
  Preferences p;
  if(p.begin("spa-private",false)){size_t n=p.putString("config",raw);p.end();if(n!=raw.length())Serial.println("WARNING: setup credential persistence failed");}
  else Serial.println("WARNING: setup credential persistence failed");
}
static bool provisioningOverflow=false;
static bool provisionValid(JsonObjectConst d){
  const char* keys[]={"ap_ssid","ap_password","admin_key","wifi_ssid","wifi_password","api_url","device_id","device_key","root_ca"};
  for(auto k:keys)if(!d[k].is<const char*>())return false;
  String ssid=d["ap_ssid"].as<String>(),pw=d["ap_password"].as<String>(),admin=d["admin_key"].as<String>();
  String wifi=d["wifi_ssid"].as<String>(),wp=d["wifi_password"].as<String>(),url=d["api_url"].as<String>(),id=d["device_id"].as<String>(),key=d["device_key"].as<String>(),ca=d["root_ca"].as<String>();
  if(!ssid.length()||ssid.length()>32||pw.length()<12||pw.length()>63||admin.length()<16||admin.length()>128||wifi.length()>32||wp.length()>63)return false;
  bool cloud=url.length()||id.length()||key.length()||ca.length();
  if(cloud&&(!wifi.length()||!url.startsWith("https://")||url.endsWith("/")||id.length()<8||id.length()>48||key.length()<16||!ca.startsWith("-----BEGIN CERTIFICATE-----")))return false;
  return url.length()<=256&&key.length()<=256&&ca.length()<=6000;
}
static void loadPrivateConfig(){
  Preferences p;
  if(!p.begin("spa-private",true))return;
  String raw=p.getString("config","");
  p.end();
  DynamicJsonDocument d(10000);
  if(!raw.length()||deserializeJson(d,raw)||!provisionValid(d.as<JsonObjectConst>()))return;
  cfg_ap_ssid=d["ap_ssid"].as<String>();
  cfg_ap_password=d["ap_password"].as<String>();
  cfg_admin_key=d["admin_key"].as<String>();
  cfg_wifi_ssid=d["wifi_ssid"].as<String>();
  cfg_wifi_password=d["wifi_password"].as<String>();
  cfg_api_url=d["api_url"].as<String>();
  cfg_device_id=d["device_id"].as<String>();
  cfg_device_key=d["device_key"].as<String>();
  cfg_root_ca=d["root_ca"].as<String>();
}
static void checkProvisioning(){
  // Only physical USB/UART access; no HTTP endpoint and never echo credentials.
  while(Serial.available()){
    char c=(char)Serial.read();
    if(c=='\r')continue;
    if(c=='\n'){
      if(!provisioningOverflow&&provisioningLine=="SHOW_SETUP"){showSetup();}
      else if(!provisioningOverflow && provisioningLine=="CONFIRM LEGACY PAIRED 300"){
        Serial.println(confirmMapping(1)?"Legacy layout confirmed":"Cannot set mapping");
      }else if(!provisioningOverflow&&provisioningLine.startsWith("PROVISION ")){
        DynamicJsonDocument d(10000);
        String raw=provisioningLine.substring(10);
        if(!deserializeJson(d,raw)&&provisionValid(d.as<JsonObjectConst>())){
          Preferences p;
          if(p.begin("spa-private",false)){
            size_t n=p.putString("config",raw);
            p.end();
            if(n==raw.length()){Serial.println("Configuration saved; restarting.");delay(200);ESP.restart();}
          }
          Serial.println("Configuration write failed.");
        }else Serial.println("Invalid configuration. Supply all required fields.");
      }else if(provisioningOverflow)Serial.println("Configuration line too long.");
      provisioningLine="";
      provisioningOverflow=false;
    }else if(!provisioningOverflow){
      if(provisioningLine.length()<10000)provisioningLine+=c;else{provisioningLine="";provisioningOverflow=true;}
    }
  }
}

// === ESP32 production hardware: UART2, shared SPI TFT+SD, UTC RTC ===
#define PIN_TFT_CS 27
#define PIN_TFT_DC 26
#define PIN_TFT_RST 33
#define PIN_SD_CS 5
#define PIN_FP_WAKEUP 32
RTC_DS3231 rtc;
Adafruit_ST7735 tft(PIN_TFT_CS,PIN_TFT_DC,PIN_TFT_RST);
SemaphoreHandle_t sdMutex;
bool sdOK=false,rtcOK=false;
extern bool sensorOK;
extern String statusText;
bool hardwareReady=false;
uint32_t lastSdRetry=0;
String sdError="Not initialized";
String scanFile="/scans-v5.jsonl";
String lastMark="READY";
uint32_t lastDisplay=0;
unsigned long lastCloudSync=0;
DynamicJsonDocument configDoc(12000);
uint32_t rosterOffset[751]={};
String rosterPath;
String duplicateSession;
uint8_t markedStudents[94]={};
uint32_t nextSeq=0;
String recordAttendance(uint16_t slot,uint16_t confidence);
void initHardware();
void updateDeviceUI();
void beginUploadWorker();

static bool lockSD(){return sdMutex && xSemaphoreTake(sdMutex,pdMS_TO_TICKS(1500))==pdTRUE;}
static void unlockSD(){xSemaphoreGive(sdMutex);}
static String localDay(uint32_t utc){
  DateTime local(utc+19800);char buf[11];snprintf(buf,sizeof(buf),"%04d-%02d-%02d",local.year(),local.month(),local.day());return String(buf);
}
static int localMinute(uint32_t utc){DateTime t(utc+19800);return t.hour()*60+t.minute();}
static int timeMinute(const String &s){if(s.length()!=5)return -1;return s.substring(0,2).toInt()*60+s.substring(3).toInt();}
static bool readStudent(int number,JsonDocument &result){
 if(number<1 || number>750 || !rosterOffset[number])return false;
 File f=SD.open(rosterPath,FILE_READ);
 return f && f.seek(rosterOffset[number]-1) && !deserializeJson(result,f) && result["fingerprint_number"]==number;
}
static String findStudentGroup(int number){
 StaticJsonDocument<1024> row;
 return readStudent(number,row)?row["group_name"].as<String>():String();
}
static String findWindow(uint32_t utc,int number=0,String *session=nullptr){
  if(configDoc.size()==0)return "NO_CONFIG";
  int nowm=localMinute(utc)*60+(utc%60);String day=localDay(utc);String result="CLOSED";int active=0;
  JsonArray schedules=configDoc["schedules"].as<JsonArray>();
  for(JsonObject p:schedules){
    String from=p["opens"].as<String>(),until=p["deadline"].as<String>();
    if(from.isEmpty()||until.isEmpty())continue;
    int st=timeMinute(from),normal=timeMinute(until),closing=normal+p["late_minutes"].as<int>();
    closing=min(closing,timeMinute(p["ends"].as<String>()));
    if(st>=0&&normal>=st&&st*60<=nowm&&nowm<=closing*60){active++;if(session)*session="prayer:"+p["prayer"].as<String>();result=nowm<=normal*60?"PRESENT":"RED_MARK";}
  }
  JsonArray evs=configDoc["events"].as<JsonArray>();
  for(JsonObject e:evs){
    String d=e["event_date"].as<String>();if(d!=day)continue;
    String group=e["group_name"].as<String>();
    if(group.length() && (number==0 || group!=findStudentGroup(number)))continue;
    int st=timeMinute(e["opens"].as<String>()),normal=timeMinute(e["deadline"].as<String>()),closing=normal+e["late_minutes"].as<int>();
    closing=min(closing,timeMinute(e["ends"].as<String>()));
    if(st>=0&&normal>=st&&st*60<=nowm&&nowm<=closing*60){active++;if(session)*session="event:"+e["id"].as<String>();result=nowm<=normal*60?"PRESENT":"RED_MARK";}
  }
  return active>1?"MULTIPLE_OPEN_SESSIONS":active==0?"CLOSED":result;
}
// Caller holds the SD mutex while replacing the active snapshot.
static bool activateConfig(const String &manifest){
 File f=SD.open(manifest,FILE_READ);
 DynamicJsonDocument candidate(12000);
 if(!f || deserializeJson(candidate,f))return false;
 String path=candidate["roster"].as<String>();
 File rows=SD.open(path,FILE_READ);
 if(!rows || !candidate["count"].is<int>())return false;
 std::unique_ptr<uint32_t[]> offsets(new(std::nothrow) uint32_t[751]());
 if(!offsets)return false;
 int count=0;
 while(rows.available()){
   uint32_t pos=rows.position();
   StaticJsonDocument<1024> row;
   String line=rows.readStringUntil('\n');
   if(deserializeJson(row,line))return false;
   int n=row["fingerprint_number"]|0;
   if(n<1||n>750||offsets[n]||!row["id"].is<const char*>())return false;
   offsets[n]=pos+1;count++;
 }
 if(count!=candidate["count"].as<int>())return false;
 memcpy(rosterOffset,offsets.get(),sizeof(rosterOffset));
 configDoc=std::move(candidate);rosterPath=path;return true;
}
static bool loadConfig(){
 if(!sdOK || !lockSD())return false;
 duplicateSession="";configDoc.clear();rosterPath="";memset(rosterOffset,0,sizeof(rosterOffset));
 bool ok=activateConfig("/device.json") || activateConfig("/device.bak");
 unlockSD();return ok;
}
static String queueFile="/queue.jsonl";
// Keep raw recognized scans independently of validated attendance marks.
static bool appendVerified(const String &path,const String &line){
  File tail=SD.open(path,FILE_READ);
  bool partial=tail && tail.size() && tail.seek(tail.size()-1) && tail.read()!='\n';
  tail.close();
  File f=SD.open(path,FILE_APPEND);if(!f)return false;
  if(partial && f.write((uint8_t)'\n')!=1)return false;
  size_t before=f.size();size_t n=f.write((const uint8_t*)line.c_str(),line.length());
  f.flush();size_t after=f.size();f.close();
  if(n!=line.length() || after!=before+line.length())return false;
  File verify=SD.open(path,FILE_READ);
  if(!verify || !verify.seek(before))return false;
  for(size_t i=0;i<n;i++)if(verify.read()!=(uint8_t)line[i])return false;
  return true;
}
String recordAttendance(uint16_t slot,uint16_t confidence){
  if(!sdOK)return "SD ERROR";
  if(!lockSD())return "SD BUSY";
  uint32_t utc=(rtcOK&&!rtc.lostPower())?rtc.now().unixtime():0;
  if(utc<1760000000UL)utc=0;
  StaticJsonDocument<1024> mappedStudent;
  int number=studentFromSlot(slot);
  bool mapped=readStudent(number,mappedStudent);
  if(mapped && mappingVersion==2){
    File owner=SD.open("/owner-"+String(number),FILE_READ);
    mapped=owner && owner.readStringUntil('\n')==mappedStudent["id"].as<String>();
  }
  String session;
  String phase=!utc?"RTC NOT SET":!mapped?"NO ROSTER MAPPING":findWindow(utc,studentFromSlot(slot),&session);
  String identity=cfg_device_id.length()?cfg_device_id:String((uint32_t)ESP.getEfuseMac(),HEX);
  String eventId=identity+"-"+String(utc)+"-"+String(slot)+"-"+String(++nextSeq)+"-"+String(esp_random(),HEX);
  StaticJsonDocument<1024> audit;
  audit["event_id"]=eventId;audit["slot"]=slot;audit["student_number"]=studentFromSlot(slot);
  audit["device_id"]=identity;audit["mapping_version"]=mappingVersion;
  audit["student_id"]=mappedStudent["id"];audit["admission"]=mappedStudent["admission"];audit["session_key"]=session;
  audit["confidence"]=confidence;audit["at_ms"]=(uint64_t)utc*1000ULL;
  audit["uptime_ms"]=millis();audit["phase"]=phase;
  String line;serializeJson(audit,line);line+='\n';
  if(!appendVerified(scanFile,line)){sdError="Scan journal write failed";sdOK=false;unlockSD();return "SD WRITE ERROR";}
  bool valid=phase=="PRESENT"||phase=="RED_MARK";
  if(valid){
    String sessionDay=localDay(utc)+" "+session;
    if(duplicateSession!=sessionDay){
      memset(markedStudents,0,sizeof(markedStudents));
      if(SD.exists(queueFile)){
        File old=SD.open(queueFile,FILE_READ);
        if(!old){unlockSD();return "SD QUEUE ERROR";}
        while(old.available()){
          StaticJsonDocument<1024> row;
          if(deserializeJson(row,old.readStringUntil('\n')))continue;
          int n=row["student_number"]|0;
          if(n>=1 && n<=750 && row["session_day"]==sessionDay)markedStudents[(n-1)/8]|=1<<((n-1)%8);
        }
      }
      duplicateSession=sessionDay;
    }
    if(markedStudents[(number-1)/8] & (1<<((number-1)%8))){unlockSD();return "DUPLICATE";}

    StaticJsonDocument<1024> doc;
    doc["session_day"]=sessionDay;doc["student_number"]=number;
    doc["admission"]=mappedStudent["admission"];doc["status"]=phase;doc["device_id"]=identity;
    doc["mapping_version"]=mappingVersion;doc["student_id"]=mappedStudent["id"];doc["session_key"]=session;
    doc["event_id"]=eventId;doc["slot"]=slot;doc["confidence"]=confidence;doc["at_ms"]=(uint64_t)utc*1000ULL;
    line="";serializeJson(doc,line);line+='\n';
    if(!appendVerified(queueFile,line)){sdError="Attendance queue write failed";sdOK=false;unlockSD();return "SD QUEUE ERROR";}
    markedStudents[(number-1)/8]|=1<<((number-1)%8);
  }
  String name=mappedStudent["name"]|"";
  sdError="";lastMark=name+" "+(valid?phase:"SCAN SAVED");
  unlockSD();
  return valid?phase:"SCAN SAVED: "+phase;
}
static void drawHeader(){
  tft.fillScreen(ST77XX_BLACK);tft.setTextWrap(false);
  tft.setTextColor(ST77XX_CYAN,ST77XX_BLACK);
  tft.setTextSize(1);tft.setCursor(4,4);tft.print("SMART PRAYER v5");
  tft.drawFastHLine(4,15,tft.width()-8,ST77XX_CYAN);
}
void updateDeviceUI(){
  if(!hardwareReady||millis()-lastDisplay<1000)return;lastDisplay=millis();
  if(!lockSD())return;
  uint32_t utc=(rtcOK&&!rtc.lostPower())?rtc.now().unixtime():0;
  String session;
  String phase=utc?findWindow(utc,0,&session):"Set RTC from phone";
  DateTime local(utc+19800);
  char clock[24];snprintf(clock,sizeof(clock),"%04d-%02d-%02d  %02d:%02d:%02d",local.year(),local.month(),local.day(),local.hour(),local.minute(),local.second());
  String rows[]={utc?String(clock):String("Clock unavailable"),session+" "+phase,lastMark,statusText.substring(0,25),statusText.substring(25,50),String(sdOK?"SD OK":"SD ERROR")+"   "+(sensorOK?"Sensor OK":"Sensor OFF"),WiFi.status()==WL_CONNECTED?"Wi-Fi online + local AP":"Local Wi-Fi AP"};
  static String last[7];
  for(int i=0;i<7;i++){
    String value=rows[i].substring(0,25);
    if(value==last[i])continue;
    last[i]=value;tft.fillRect(0,19+i*15,160,13,ST77XX_BLACK);tft.setCursor(4,20+i*15);
    tft.setTextSize(1);tft.setTextColor(i==2?ST77XX_YELLOW:ST77XX_WHITE,ST77XX_BLACK);tft.print(value);
  }
  unlockSD();
}
static void mountSD(){
  lastSdRetry=millis();
  if(!lockSD())return;
  digitalWrite(PIN_TFT_CS,HIGH);digitalWrite(PIN_SD_CS,HIGH);
  SD.end();
  sdOK=SD.begin(PIN_SD_CS,SPI,1000000)&&SD.cardType()!=CARD_NONE;
  sdError=sdOK?"":"SD mount failed (FAT32 / CS5 / SPI wiring)";
  if(sdOK){File probe=SD.open(scanFile,FILE_APPEND);if(!probe){sdOK=false;sdError="Scan journal cannot be opened";}else probe.close();}
  Serial.println(sdOK?"SD ready":sdError);
  unlockSD();
  if(sdOK)loadConfig();
}
void initHardware(){
  sdMutex=xSemaphoreCreateMutex();
  pinMode(PIN_TFT_CS,OUTPUT);digitalWrite(PIN_TFT_CS,HIGH);
  pinMode(PIN_SD_CS,OUTPUT);digitalWrite(PIN_SD_CS,HIGH);
  pinMode(PIN_FP_WAKEUP,INPUT_PULLUP);
  SPI.begin(18,19,23,PIN_SD_CS);
  tft.initR(INITR_BLACKTAB);tft.setRotation(1);drawHeader();
  Wire.begin(21,22);Wire.setTimeOut(100);
  rtcOK=rtc.begin();
  mountSD();hardwareReady=true;
  if(rtcOK&&rtc.lostPower())Serial.println("RTC not set; use dashboard Set RTC or NTP.");
}
static void syncRtcNTP(){
 if(!rtcOK||WiFi.status()!=WL_CONNECTED)return;
 configTime(0,0,"pool.ntp.org","time.google.com");
 time_t n=time(nullptr);if(n>1760000000&&lockSD()){rtc.adjust(DateTime((uint32_t)n));unlockSD();}
}
static bool cloudRequest(bool get,String endpoint,String body,String &response){
 if(WiFi.status()!=WL_CONNECTED || !strlen(cfg_api_url.c_str()) || !strlen(cfg_device_key.c_str()) || !strlen(cfg_root_ca.c_str()))return false;
 WiFiClientSecure client;client.setCACert(cfg_root_ca.c_str());
 HTTPClient http;String url=String(cfg_api_url.c_str())+endpoint;
 if(!http.begin(client,url))return false;
 http.setTimeout(8000);http.addHeader("Authorization",String("Device ")+cfg_device_key.c_str());
 int status;
 if(get)status=http.GET();
 else {http.addHeader("Content-Type","application/json");status=http.POST(body);}
 if(status==200)response=http.getString();
 http.end();return status==200;
}
static void refreshConfig(){
 String revision,path;int count=0,offset=0;
 DynamicJsonDocument manifest(12000);
 do{
   String body;
   if(!cloudRequest(true,"/api/v1/device/config-page/"+String(offset),"",body))return;
   DynamicJsonDocument response(20000);
   if(deserializeJson(response,body)||!response["ok"])return;
   JsonObject data=response["data"];
   if(!sdOK||!lockSD())return;
   if(offset==0){
     revision=data["revision"].as<String>();count=data["count"]|-1;
     if(revision.length()!=64||count<0||count>750||configDoc["revision"]==revision){unlockSD();return;}
     path=rosterPath=="/students-a.jsonl"?"/students-b.jsonl":"/students-a.jsonl";
     if(!manifest.set(data["config"]) || manifest.overflowed()){unlockSD();return;}
     manifest["roster"]=path;manifest["count"]=count;manifest["revision"]=revision;
   }
   JsonArray page=data["students"];
   File out=SD.open(path,offset?FILE_APPEND:FILE_WRITE);
   bool ok=out && data["revision"]==revision && page.size()==min(12,count-offset);
   if(ok)for(JsonObject row:page){
     if(serializeJson(row,out)!=measureJson(row)||out.write('\n')!=1){ok=false;break;}
   }
   out.close();unlockSD();if(!ok)return;
   offset+=page.size();
 }while(offset<count);
 if(!lockSD())return;
 File tmp=SD.open("/device.tmp",FILE_WRITE);
 bool ok=tmp && serializeJson(manifest,tmp)==measureJson(manifest);
 tmp.close();
 if(ok && activateConfig("/device.tmp")){
   if(SD.exists("/device.json")){SD.remove("/device.bak");ok=SD.rename("/device.json","/device.bak");}
   if(ok)SD.rename("/device.tmp","/device.json");
 }
 unlockSD();
}
static uint32_t readSyncPosition(const String &checkpoint){
 if(!lockSD())return 0;
 File f=SD.open(checkpoint,FILE_READ);uint32_t val=f?(uint32_t)f.parseInt():0;if(f)f.close();unlockSD();return val;
}
static void storeSyncPosition(uint32_t pos,const String &checkpoint){
 if(!lockSD())return;
 File f=SD.open("/sync.tmp",FILE_WRITE);
 if(f){f.print(pos);f.flush();f.close();SD.remove(checkpoint);SD.rename("/sync.tmp",checkpoint);}
 unlockSD();
}
static void uploadBatch(bool slots){
 String checkpoint=slots?"/slots.pos":"/sync.pos";
 if(!sdOK||WiFi.status()!=WL_CONNECTED)return;
 uint32_t start=readSyncPosition(checkpoint);
 if(!lockSD())return;
 File f=SD.open(slots?String("/slots.jsonl"):queueFile,FILE_READ);
 if(!f){unlockSD();return;}
 if(start>(uint32_t)f.size())start=0;
 f.seek(start);
 DynamicJsonDocument batch(12288);JsonArray events=batch.createNestedArray("events");
 uint32_t next=start;
 while(f.available() && events.size()<10){
   String row=f.readStringUntil('\n');
   // Older journals used println(), which leaves a carriage return after readStringUntil().
   row.trim();
   if(!row.endsWith("}")){
     if(!appendVerified("/queue-recovery.log",String(start)+" "+row+"\n"))break;
     next=f.position();continue;
   }
   StaticJsonDocument<1024> obj;if(deserializeJson(obj,row)){
     if(!appendVerified("/queue-recovery.log",String(f.position())+" "+row+"\n"))break;
     next=f.position();continue;
   }
   if(!events.add(obj.as<JsonObject>())||batch.overflowed()){f.close();unlockSD();return;}next=f.position();
 }
 f.close();unlockSD();
 if(events.size()==0){if(next>start)storeSyncPosition(next,checkpoint);return;}
 String json,resp;serializeJson(batch,json);
 if(cloudRequest(false,slots?"/api/v1/device/slots":"/api/v1/device/scans",json,resp)){
   DynamicJsonDocument ack(8192);
   if(deserializeJson(ack,resp)==DeserializationError::Ok && ack["ok"].as<bool>()){
     JsonArray replies=ack["data"]["events"].as<JsonArray>();
     bool complete=replies.size()==events.size();
     for(size_t i=0;complete&&i<events.size();i++)complete=replies[i]["event_id"].as<String>()==events[i]["event_id"].as<String>();
     if(complete)storeSyncPosition(next,checkpoint);
   }
 }
}
static void sendHealth(){
 StaticJsonDocument<256> doc; String body,response;
 uint32_t pos=readSyncPosition("/sync.pos");
 if(!lockSD())return;
 File f=sdOK?SD.open(queueFile,FILE_READ):File();
 uint32_t size=f?f.size():0;
 doc["pending_bytes"]=size>=pos?size-pos:size;
 doc["sd"]=sdOK;doc["rtc"]=rtcOK && !rtc.lostPower();doc["sensor"]=sensorOK;
 f.close();unlockSD();serializeJson(doc,body);cloudRequest(false,"/api/v1/device/heartbeat",body,response);
}
void uploadTask(void*){
 uint32_t lastPush=0,lastConfig=0,lastNTP=0;
 for(;;){
   if(WiFi.status()==WL_CONNECTED){
      uint32_t now=millis();
      if(now-lastNTP>60000UL || lastNTP==0){syncRtcNTP();lastNTP=now;}
      if(now-lastConfig>300000UL || lastConfig==0){refreshConfig();lastConfig=now;}
      if(now-lastPush>10000UL || lastPush==0){uploadBatch(false);uploadBatch(true);sendHealth();lastPush=now;}
   }
   vTaskDelay(pdMS_TO_TICKS(500));
 }
}
void beginUploadWorker(){xTaskCreatePinnedToCore(uploadTask,"UploadWorker",10000,nullptr,1,nullptr,0);}
HardwareSerial fpSerial(2); // UART2: GPIO16 RX, GPIO17 TX
Adafruit_Fingerprint finger(&fpSerial);
WebServer server(80);

// AP credentials are read after USB provisioning at boot.
const uint16_t MAX_STUDENTS = 750;
const uint8_t SCANS_PER_TEMPLATE = 6;
// R503Pro manual lists GREEN as Aura LED color index 0x04.
const uint8_t R503PRO_LED_GREEN = 0x04;

// -------- BUZZER CONFIGURATION --------
#define BUZZER_PIN 25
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
  e.slot = slot;
  e.score = score;
  e.durationMs = durationMs > 65535UL ? 65535 : (uint16_t)durationMs;
}

// Only time since boot is available: no RTC is connected yet.
void handleLogs() {
  uint32_t after = 0;
  if (server.hasArg("after")) after = (uint32_t)server.arg("after").toInt();
  String result;
  result.reserve(4500);
  result = "{\"items\":[";
  uint8_t sent = 0;
  bool first = true;
  bool more = false;
  for (uint16_t i = 0; i < logCount; i++) {
    const LogEntry &e = logBook[(logHead + i) % MAX_LOGS];
    if (e.sequence <= after) continue;
    if (sent >= 40) { more = true; break; } // incremental pagination
    if (!first) result += ',';
    first = false;
    result += '[';
    result += String(e.sequence) + ',' + String(e.uptimeMs) + ',';
    result += String(e.kind) + ',' + String(e.student) + ',';
    result += String(e.slot) + ',' + String(e.score) + ',';
    result += String(e.durationMs) + ']';
    sent++;
  }
  result += "],\"more\":";
  result += more ? "true}" : "false}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(200,"application/json",result);
}

void handleCsv() {
  server.sendHeader("Content-Disposition", "attachment; filename=R503Pro_rapid_test_log.csv");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200,"text/csv","");
  server.sendContent("sequence,uptime_ms,result,student_id,template_slot,confidence,processing_ms\r\n");
  String chunk;
  chunk.reserve(800);
  for (uint16_t i = 0; i < logCount; i++) {
    const LogEntry &e = logBook[(logHead + i) % MAX_LOGS];
    const char *kind = e.kind==1 ? "MATCH" : e.kind==2 ? "UNKNOWN" :
                       e.kind==3 ? "ENROLLED" : "ERROR";
    chunk += String(e.sequence) + ',' + String(e.uptimeMs) + ',' + String(kind) + ',';
    chunk += String(e.student) + ',' + String(e.slot) + ',';
    chunk += String(e.score) + ',' + String(e.durationMs) + "\r\n";
    if (chunk.length() > 600) { server.sendContent(chunk); chunk = ""; }
  }
  if (chunk.length()) server.sendContent(chunk);
  server.sendContent("");
}
void clearLogs() {
  logHead = 0;
  logCount = 0;
  server.send(200,"text/plain","Log cleared. This only affects RAM logs.");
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
<header><h1>Fingerprint Attendance Console</h1><p>R503Pro · ESP32 · Capacity-limited enrollment · Enroll fingerprint · AutoIdentify</p></header>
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
<h2>Enrollment · Register a fingerprint</h2>
<label for="student">Student fingerprint number</label><input id="student" type="number" min="1" max="750" value="" inputmode="numeric">
<p class="muted">Choose a finger, then lift and reposition it between six captures. Use a different finger for secondary enrollment.</p><label for="which">Finger</label><select id="which"><option value="primary">Primary</option><option value="secondary">Secondary (optional)</option></select><p></p>
<div class="buttons"><button onclick="action('verify')">Verify student slots</button><button id="enroll" onclick="action('enroll')">Enroll fingerprint</button><button class="gray" onclick="setRtc()">Set RTC from phone</button><button class="gray" onclick="downloadScans()">Export SD scans</button><button id="scan" class="gray" onclick="action('scan')">One-shot scan</button><button id="del" class="red" onclick="action('delete')">Delete two templates</button><button id="cancel" class="gray" onclick="action('cancel')" disabled>Cancel</button></div>
<div class="notice">Enrollment never overwrites occupied slots automatically. A completed finger can be verified independently.</div>
</section>
<section class="card">
<h2>Live sensor status</h2><button onclick="adminKey='';askedKey=false;refresh()">Enter device key</button><div id="status">Connecting…</div>
<div class="progress"><div id="bar"></div></div>
<div class="smallrow"><span id="templateProgress">Template –</span><span id="scanProgress">0 / 6 scans</span></div>
</section>
<section class="card">
<h2>Live recognition log</h2><p class="muted">Most recent entries at the top. Time column is since ESP32 startup (not clock time). Process ms begins after the capture-progress packet. Up to 350 entries are held in RAM; export before restarting or power loss.</p>
<div class="buttons"><button onclick="downloadCsv()" class="gray">⬇ Export CSV</button><button class="gray" onclick="clearLog()">Clear log</button></div>
<div class="scroll"><table><thead><tr><th>Uptime</th><th>Result</th><th>Student ID</th><th>Slot</th><th>Score</th><th>Process (ms)</th></tr></thead><tbody id="logBody"><tr id="empty"><td colspan="6">No scans recorded yet.</td></tr></tbody></table></div>
</section>
<section class="card"><h2>Test buzzer sounds</h2><div class="buttons"><button class="gray" onclick="testSound('capture')">Scan chirp</button><button class="gray" onclick="testSound('success')">Success</button><button class="gray" onclick="testSound('fail')">Failure</button><button class="gray" onclick="testSound('register')">Registration melody</button></div></section>
<footer>Offline Wi-Fi: SmartPrayer-Setup · http://192.168.4.1 · Student logs are temporary test data</footer>
<script>
let busy=false,lastSeq=0,fetchingLog=false;
let adminKey='',askedKey=false;
function getAdminKey(){
 if(!adminKey&&!askedKey){askedKey=true;adminKey=prompt('Enter the device administration key (for enrollment/deletion):')||'';}
 return adminKey;
}
function adminHeaders(){return {'X-Device-Admin':getAdminKey()};}

const $=id=>document.getElementById(id);
const preselected=new URLSearchParams(location.search).get('student');
if (/^[1-9][0-9]{0,2}$/.test(preselected||'')) $('student').value=preselected;
function fmtTime(ms){let s=Math.floor(ms/1000);const h=Math.floor(s/3600);s%=3600;return h.toString().padStart(2,'0')+':'+Math.floor(s/60).toString().padStart(2,'0')+':'+(s%60).toString().padStart(2,'0')}
async function refresh(){
 try{
  const r=await fetch('/status',{cache:'no-store',headers:adminHeaders()}),s=await r.json();
  $('connection').textContent=(s.connected?'Sensor ready':'Sensor offline')+' · '+(s.sd_ready?'SD ready':'SD error')+' · '+(s.rtc_ready?'RTC detected':'RTC missing')+' · v'+s.firmware;$('stored').textContent=s.stored;$('capacity').textContent=s.capacity||'–';
  const st=$('status');st.textContent=s.message;st.className=s.style;
  $('templateProgress').textContent='Template '+s.template+' / 2';$('scanProgress').textContent=s.completed+' / 6 captures';$('bar').style.width=(s.completed/6*100)+'%';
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
 if(name==='enroll'&&!confirm('Enroll student '+id+' using six captures of the selected finger?'))return;
 if(name==='delete'&&!confirm('Delete both fingerprint slots for student '+id+'?'))return;
 try{const r=await fetch('/'+name,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded',...adminHeaders()},body:new URLSearchParams({student:id,finger:$('which').value})});if(r.ok&&name==='verify')alert(await r.text());if(!r.ok){if(r.status===403){adminKey='';askedKey=false;}alert(await r.text());}}catch(e){alert('Could not contact ESP32')}
 await refresh();
}
async function setRtc(){try{const r=await fetch('/time',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded',...adminHeaders()},body:'unix='+Math.floor(Date.now()/1000)});alert(await r.text());}catch(e){alert(e.message)}await refresh();}
async function downloadScans(){try{const r=await fetch('/scans.jsonl',{headers:adminHeaders()});if(!r.ok)throw Error(await r.text());const a=document.createElement('a'),u=URL.createObjectURL(await r.blob());a.href=u;a.download='scans-v5.jsonl';a.click();setTimeout(()=>URL.revokeObjectURL(u),1000);}catch(e){alert(e.message)}}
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
  if(!adminKey)return;
  const r=await fetch('/logs?after='+lastSeq,{cache:'no-store',headers:{'X-Device-Admin':adminKey}});if(!r.ok)return;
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

uint16_t firstSlot(uint16_t student) { return (student - 1) * 2 + (mappingVersion == 1 ? 1 : 0); }
uint16_t studentFromSlot(uint16_t slot) { return mappingVersion == 1 ? (slot + 1) / 2 : slot / 2 + 1; }

bool confirmMapping(uint8_t version) {
  if (!sensorOK || mappingVersion || (version != 1 && version != 2)) return false;
  if (version == 2 && (finger.getTemplateCount() != FINGERPRINT_OK || finger.templateCount != 0)) return false;
  Preferences prefs;
  if (!prefs.begin("spa-private",false)) return false;
  bool saved = prefs.putUChar("fp-map",version) == 1;
  prefs.end();
  if (saved) mappingVersion = version;
  return saved;
}
void initMapping() {
  Preferences prefs;
  if(prefs.begin("spa-private",true)){mappingVersion=prefs.getUChar("fp-map",0);prefs.end();}
  if (!mappingVersion) confirmMapping(2);
}
bool validStudent(uint16_t &out) {
  if (!server.hasArg("student")) { server.send(400,"text/plain","Missing student ID."); return false; }
  String x = server.arg("student");
  if (x.length() < 1 || x.length() > 3) { server.send(400,"text/plain","Student must be outside supported mapping."); return false; }
  for (size_t i = 0; i < x.length(); i++) {
    if (x[i] < '0' || x[i] > '9') { server.send(400,"text/plain","Invalid student ID."); return false; }
  }
  long n = x.toInt();
  if (n < 1 || n > (mappingVersion == 1 ? 300 : MAX_STUDENTS)) { server.send(400,"text/plain","Student must be outside supported mapping."); return false; }
  out = (uint16_t)n;
  return true;
}

bool ready() {
  if (!mappingVersion) { server.send(409,"text/plain","Fingerprint layout unverified. Check sensor and migration guide."); return false; }
  if (!sensorOK) { server.send(503,"text/plain","Sensor unavailable."); return false; }
  if (state != ST_IDLE || rapidMode) { server.send(409,"text/plain","Operation running. Stop continuous scanning or cancel first."); return false; }
  return true;
}

void sendStatus() {
  uint8_t done = completedInTemplate;
  if (done > 12) done = 12;
  String json;
  json.reserve(400);
  json += "{\"connected\":" + String(sensorOK ? "true" : "false");
  json += ",\"busy\":" + String(state != ST_IDLE ? "true" : "false");
  json += ",\"rapid\":" + String(rapidMode ? "true" : "false");
  json += ",\"rapid_matches\":" + String(rapidMatches);
  json += ",\"rapid_failures\":" + String(rapidFailures);
  json += ",\"last_kind\":" + String(lastResultKind);
  json += ",\"stored\":" + String(storedCount);
  json += ",\"sd_ready\":" + String(sdOK?"true":"false");
  json += ",\"firmware\":\"5.1.0\"";
  json += ",\"rtc_ready\":" + String(rtcOK?"true":"false");
  json += ",\"finger_touch\":" + String(digitalRead(PIN_FP_WAKEUP)==LOW?"true":"false");
  json += ",\"wifi_online\":" + String(WiFi.status()==WL_CONNECTED?"true":"false");
  json += ",\"capacity\":" + String(sensorCapacity);
  json += ",\"template\":" + String(activeTemplate);
  json += ",\"completed\":" + String(done);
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
  const uint16_t slot = firstSlot(activeStudent) + templateNumber - 1;
  // Cover existing ID: NO. Duplicate finger: NO for template 1,
  // YES for template 2 (must be same student/finger).
  // Return each step: YES. Require lifting between images: YES.
  const uint8_t params[] = {
    (uint8_t)(slot >> 8), (uint8_t)slot,
    0, 0, 1, 1
  };
  discardOldPackets();
  state = ST_ENROLL_ACTIVE;
  stateStart = millis();
  statusStyle = "working";
  say("Template " + String(templateNumber) + "/2: place the SAME finger. Scan 1/6. Lift between captures.");
  sendFP(0x31, params, sizeof(params));
}

void doEnroll() {
  if (!ready()) return;
  uint16_t student;
  if (!validStudent(student)) return;
  if(!sdOK||!lockSD()){server.send(503,"text/plain","SD roster unavailable.");return;}
  StaticJsonDocument<1024> row;
  bool known=readStudent(student,row);
  if(known && mappingVersion==2){
    String path="/owner-"+String(student),id=row["id"].as<String>();
    if(SD.exists(path)){
      File owner=SD.open(path,FILE_READ);
      known=owner && owner.readStringUntil('\n')==id;
    }else known=appendVerified(path,id+"\n");
  }
  unlockSD();
  if(!known){server.send(409,"text/plain","Active roster or matching student binding required. Sync the device first.");return;}
  String which=server.arg("finger");
  if(which!="primary" && which!="secondary"){server.send(400,"text/plain","Choose primary or secondary finger.");return;}
  uint8_t number=which=="primary"?1:2;
  uint16_t slot=firstSlot(student)+number-1;
  if(slot>=sensorCapacity){server.send(400,"text/plain","Slot exceeds the reported sensor capacity.");return;}
  if(number==2 && finger.loadModel(firstSlot(student))!=FINGERPRINT_OK){server.send(409,"text/plain","Verify the primary finger first.");return;}
  uint8_t loaded=finger.loadModel(slot);
  if(loaded==FINGERPRINT_OK){server.send(409,"text/plain","This slot already contains a template.");return;}
  // LoadChar reports 0x0c for read errors. Only the index bitmap establishes vacancy.
  uint8_t page=slot/256;
  discardOldPackets();sendFP(0x1F,&page,1);
  uint8_t reply[44];
  if(fpSerial.readBytes(reply,sizeof(reply))!=sizeof(reply) || reply[0]!=0xef || reply[1]!=1 ||
     reply[6]!=7 || reply[7]!=0 || reply[8]!=35 || reply[9]!=0){server.send(503,"text/plain","Slot index unavailable.");return;}
  uint16_t sum=0;
  for(unsigned i=6;i<42;i++)sum+=reply[i];
  if(sum!=(uint16_t)((reply[42]<<8)|reply[43]) || (reply[10+(slot%256)/8] & (1<<(slot%8)))){
    server.send(409,"text/plain","Slot occupied or index verification failed.");return;
  }
  activeStudent = student;
  templatesSaved = 0;
  lastResultKind = 0;
  matchedSlot = matchedStudent = -1;
  matchConfidence = 0;
  searchMs = 0;
  setRing(FINGERPRINT_LED_PURPLE);
  startNativeEnroll(number);
  server.send(200,"text/plain","Enrollment started. Lift between six captures.");
}

void startIdentifyCommand() {
  if(sensorCapacity<=1){finish("Sensor capacity unavailable","error");return;}
  setRing(FINGERPRINT_LED_BLUE);
  uint16_t start = mappingVersion == 1 ? 1 : 0;
  uint16_t slotsToSearch = min((int)sensorCapacity-start, mappingVersion == 1 ? 600 : 1500);
  const uint8_t params[] = {
    MATCH_SECURITY_LEVEL,
    0, (uint8_t)start, (uint8_t)(slotsToSearch >> 8), (uint8_t)slotsToSearch,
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

bool recordSlot(uint16_t n,uint16_t slot,bool present){
 if(!sdOK || !lockSD())return false;
 StaticJsonDocument<1024> row;
 bool ok=readStudent(n,row);
 if(ok && mappingVersion==2){
   File owner=SD.open("/owner-"+String(n),FILE_READ);
   ok=owner && owner.readStringUntil('\n')==row["id"].as<String>();
 }
 if(ok){
   StaticJsonDocument<512> event;
   event["event_id"]=randomKey(16);event["student_id"]=row["id"];
   event["slot"]=slot;event["mapping_version"]=mappingVersion;event["present"]=present;
   String line;serializeJson(event,line);
   ok=appendVerified("/slots.jsonl",line+"\n");
 }
 unlockSD();return ok;
}
void doDelete() {
  if (!ready()) return;
  uint16_t student;
  if (!validStudent(student)) return;
  uint16_t slot = firstSlot(student);
  if(!sensorCapacity||slot+1>=sensorCapacity){server.send(400,"text/plain","Student slots out of sensor range.");return;}
  // Manufacturer's delete command supports deleting a block of two slots.
  uint8_t firstDelete = finger.deleteModel(slot);
  uint8_t secondDelete = finger.deleteModel(slot + 1);
  bool recorded=true;
  if(firstDelete==FINGERPRINT_OK)recorded=recordSlot(student,slot,false);
  if(secondDelete==FINGERPRINT_OK)recorded=recordSlot(student,slot+1,false)&&recorded;
  if(!recorded){server.send(503,"text/plain","Sensor deletion processed; SD receipt failed.");return;}
  recount();
  if (firstDelete == FINGERPRINT_OK && secondDelete == FINGERPRINT_OK) {
    finish("Student " + String(student) + ": both templates deleted.", "ok");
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
  if (code == 0x27) msg += " Duplicate finger: same fingerprint exists in database.";
  if (code == 0x26) msg += " Timeout: lift and replace finger promptly.";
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
      uint16_t expected = firstSlot(activeStudent) + activeTemplate - 1;
      if (id != expected) { failOperation(0xFE,"AutoEnroll (wrong returned storage ID)"); return; }
      state = ST_WAIT_LIFT;
      stateStart = millis();
      // Native success ACK alone is not proof of persistence. Read the slot back.
      const uint8_t check=finger.loadModel(expected);
      if(check!=FINGERPRINT_OK){recount();finish("Storage verification failed for slot "+String(expected)+" (code "+String(check,HEX)+").", "error");playSound(2);return;}
      if(activeTemplate==2 && finger.loadModel(firstSlot(activeStudent))!=FINGERPRINT_OK){recount();finish("Template 1 missing after second enrollment; verify sensor storage.", "error");playSound(2);return;}
      completedInTemplate = 6;
      templatesSaved++;
      recount();
      if(!recordSlot(activeStudent,id,true)){
        finish("Template stored. SD enrollment receipt failed; use Verify student slots to retry.","error");return;
      }
      appendLog(3, activeStudent, id, 0, 0);
      finish("Verified student " + String(activeStudent) + ", slot " + String(id) + ".", "ok");
      playSound(3);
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
    matchedSlot = id;
    matchConfidence = score;
    if (id < sensorCapacity && (mappingVersion == 1 ? id >= 1 && id <= 600 : mappingVersion == 2 && id < 1500)) {
      matchedStudent = studentFromSlot(id);
      String mark=recordAttendance(id,score);
      bool saved=mark=="PRESENT"||mark=="RED_MARK"||mark.startsWith("SCAN SAVED:");
      lastResultKind=saved?1:4;
      if(rapidMode){if(saved)rapidMatches++;else rapidFailures++;}
      appendLog(saved?1:4, matchedStudent, id, score, searchMs);
      if(!saved)lastMark="NOT SAVED: "+mark;
      if(mark=="PRESENT"){
        waitForNextFinger("PRESENT: Student " + String(matchedStudent) + " (slot " + String(id) + ").", "ok");
        playSound(1);
      }else if(mark=="RED_MARK"){
        waitForNextFinger("RED MARK: Student " + String(matchedStudent) + " (slot " + String(id) + ").", "error");
        playSound(5);
      }else if(mark=="DUPLICATE"){
        lastMark="Already marked";waitForNextFinger("Already marked for this session.","working");playSound(4);
      }else if(mark.startsWith("SCAN SAVED:")){
        waitForNextFinger(mark+" (not marked present)", "working");
        playSound(1);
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
  if(strlen(cfg_admin_key.c_str())<16){server.send(503,"text/plain","Configure a strong device admin key first.");return false;}
  const String received=server.header("X-Device-Admin");
  if(received.length()!=strlen(cfg_admin_key.c_str())){server.send(403,"text/plain","Staff device key required.");return false;}
  uint8_t mismatch=0;
  for(size_t i=0;i<received.length();i++)mismatch|=(received[i] ^ cfg_admin_key.c_str()[i]);
  if(mismatch){server.send(403,"text/plain","Incorrect device administration key.");return false;}
  return true;
}
static uint32_t lastSensorRetry=0;
void setup() {
  Serial.begin(115200);delay(250);
  Serial.println("BOOT SMART PRAYER 5.1.0");
  WiFi.mode(WIFI_AP_STA);
  loadPrivateConfig();ensureSetupCredentials();
  WiFi.softAPConfig(IPAddress(192,168,4,1),IPAddress(192,168,4,1),IPAddress(255,255,255,0));
  bool ap=WiFi.softAP(cfg_ap_ssid.c_str(),cfg_ap_password.c_str(),6,false,4);
  Serial.println(ap?"AP STARTED":"AP START FAILED");showSetup();
  if(cfg_wifi_ssid.length())WiFi.begin(cfg_wifi_ssid.c_str(),cfg_wifi_password.c_str());
  const char* headers[]={"X-Device-Admin"};server.collectHeaders(headers,1);
  server.on("/",HTTP_GET,[](){server.send_P(200,"text/html",PAGE);});
  server.on("/status",HTTP_GET,[](){if(adminAllowed())sendStatus();});
  server.on("/verify",HTTP_POST,[](){
    if(!adminAllowed()||!ready())return;
    uint16_t n;if(!validStudent(n))return;
    if(!lockSD()){server.send(503,"text/plain","SD busy");return;}
    StaticJsonDocument<1024> row;bool found=readStudent(n,row);unlockSD();
    if(!found){server.send(404,"text/plain","Student missing from device roster.");return;}
    String result=row["name"].as<String>()+" ("+row["admission"].as<String>()+")";
    for(int i=0;i<2;i++){
      uint16_t slot=firstSlot(n)+i;
      result+=i?" / Secondary: ":" / Primary: ";
      if(slot>=sensorCapacity){result+="outside capacity";continue;}
      uint8_t status=finger.loadModel(slot);
      if(status==FINGERPRINT_OK && !recordSlot(n,slot,true)){result+="stored, SD receipt failed";continue;}
      result+=status==FINGERPRINT_OK?"verified":status==0x22?"empty":"unverified";
    }
    server.send(200,"text/plain",result);
  });
  server.on("/enroll",HTTP_POST,[](){if(adminAllowed())doEnroll();});
  server.on("/scan",HTTP_POST,[](){if(adminAllowed())doScan();});
  server.on("/rapid/start",HTTP_POST,[](){if(adminAllowed())doRapidStart();});
  server.on("/rapid/stop",HTTP_POST,[](){if(adminAllowed())doRapidStop();});
  server.on("/logs",HTTP_GET,[](){if(adminAllowed())handleLogs();});
  server.on("/logs.csv",HTTP_GET,[](){if(adminAllowed())handleCsv();});
  server.on("/logs/clear",HTTP_POST,[](){if(adminAllowed())clearLogs();});
  server.on("/delete",HTTP_POST,[](){if(adminAllowed())doDelete();});
  server.on("/cancel",HTTP_POST,[](){if(adminAllowed())doCancel();});
  server.on("/beep",HTTP_POST,[](){if(adminAllowed())doBeep();});
  server.on("/time",HTTP_POST,[](){
    if(!adminAllowed())return;
    uint32_t utc=(uint32_t)server.arg("unix").toInt();
    if(!rtcOK||utc<1760000000UL||!lockSD()){server.send(400,"text/plain","RTC unavailable or invalid time");return;}
    rtc.adjust(DateTime(utc));unlockSD();server.send(200,"text/plain","RTC updated");
  });
  server.on("/scans.jsonl",HTTP_GET,[](){
    if(!adminAllowed())return;
    if(!sdOK||!lockSD()){server.send(503,"text/plain","SD unavailable");return;}
    File f=SD.open(scanFile,FILE_READ);
    if(!f){unlockSD();server.send(404,"text/plain","No scan journal");return;}
    server.streamFile(f,"application/x-ndjson");f.close();unlockSD();
  });
  server.begin();
  pinMode(BUZZER_PIN,OUTPUT);buzzerOff();
  initHardware();
  fpSerial.begin(57600,SERIAL_8N1,16,17);
  finger.begin(57600);
  sensorOK=finger.verifyPassword();
  if(sensorOK&&finger.getParameters()==FINGERPRINT_OK){sensorCapacity=finger.capacity;initMapping();recount();finish("Sensor ready","working");}
  else{sensorOK=false;finish("Sensor not ready; retrying automatically","error");}
  if(cfg_wifi_ssid.length())beginUploadWorker();
  Serial.println("BOOT COMPLETE");
}
void loop() {
  if(state==ST_IDLE&&!rapidMode)checkProvisioning();
  server.handleClient();
  if(state==ST_ENROLL_ACTIVE||state==ST_IDENTIFY_ACTIVE||state==ST_CANCELING)processRx();
  processState();updateSound();updateDeviceUI();
  if(state==ST_IDLE&&!rapidMode){
    static uint32_t lastRtcRetry=0;
    if(!rtcOK && millis()-lastRtcRetry>=5000 && lockSD()){lastRtcRetry=millis();rtcOK=rtc.begin();unlockSD();}
    if(!sdOK&&millis()-lastSdRetry>=5000UL)mountSD();
    if(!sensorOK&&millis()-lastSensorRetry>=5000UL){
      lastSensorRetry=millis();discardOldPackets();
      if(finger.verifyPassword()&&finger.getParameters()==FINGERPRINT_OK){
        sensorOK=true;sensorCapacity=finger.capacity;initMapping();recount();finish("Sensor recovered","working");
      }
    }
  }
  yield();
}

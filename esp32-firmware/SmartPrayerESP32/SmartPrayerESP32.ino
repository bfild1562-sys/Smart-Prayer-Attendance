/*
 Smart Prayer Attendance — ESP32 WROOM32 + GROW R503Pro.

 Fingerprint allocation:
   Logical primary slots:   1..750
   Logical secondary slots: 751..1500
   Native R503Pro PageIDs:  0..1499 (logical slot minus one)
 Each finger uses the R503Pro AutoEnroll command (0x31): six captures
 merged into one template. AutoIdentify (0x32) searches the sensor library.
 Duplicate-fingerprint checking is enabled for both slots, so the second
 slot must be a different finger. Secondary enrollment is optional and
 can be added later after the primary finger has been registered.

 Confirmed ESP32 pin map:
   R503Pro UART2 RX/TX: GPIO16 / GPIO17
   ST7735 TFT CS/DC/RST: GPIO27 / GPIO26 / GPIO33
   Shared TFT + SD SPI: SCK18, MISO19, MOSI23
   SD CS: GPIO5
   DS3231 SDA/SCL: GPIO21 / GPIO22
   Passive buzzer: GPIO25
   R503Pro WAKEUP output: GPIO32 (sensor pin 5; active LOW)
   R503Pro touch-sense supply: sensor pin 6 -> ESP32 3V3 (always powered)

 The TFT and SD card share SPI but have independent chip-select pins.
 This branch must pass CI and supervised hardware tests before flashing.
 Never erase or overwrite existing fingerprint templates automatically.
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
#include <Preferences.h>
#include <Adafruit_Fingerprint.h>
#include <string.h>


// === Confirmed working ESP32 hardware: ST7735 + shared SPI SD ===
#define PIN_TFT_CS 27
#define PIN_TFT_DC 26
#define PIN_TFT_RST 33
#define PIN_SD_CS 5
#define BUZZER_PIN 25
#define PIN_FP_WAKEUP 32 // R503Pro pin 5: LOW while a finger is touching
RTC_DS3231 rtc;
Adafruit_ST7735 tft(PIN_TFT_CS,PIN_TFT_DC,PIN_TFT_RST);
SemaphoreHandle_t sdMutex;
bool sdOK=false,rtcOK=false;
String sdLastError="Not initialized";
uint32_t lastSDRetryAt=0;
uint32_t sdSuccessfulRecords=0;
size_t sdLastFileSize=0;
String lastMark="READY";
String lastAdmission="";
String lastStudentName="";
bool tftEnrollment = false;
bool tftResultScreen = false;
bool tftResultSuccess = false;
uint8_t tftResultKind = 0; // 1=attendance match, 2=unknown finger, 3=enrollment success, 4=scan/operation error
uint16_t tftResultStudent = 0;
uint32_t tftResultUntil = 0;
uint32_t tftResultSequence = 0;
String tftResultMessage = "";
uint16_t tftEnrollStudent = 0;
uint8_t tftEnrollTemplate = 1;
uint8_t tftEnrollProgress = 0;
uint8_t tftEnrollStage = 1;
String lastTftFrame = "";
// Declared before the TFT UI so its renderer can inspect scanner state.
enum State : uint8_t { ST_IDLE, ST_ENROLL_ACTIVE, ST_WAIT_LIFT, ST_IDENTIFY_ACTIVE, ST_WAIT_CLEAR, ST_CANCELING };
State state = ST_IDLE;
bool rapidMode = false;
// An identify request received while a result is being displayed is queued.
// It may start only after the result hold has ended AND the sensor is clear.
bool identifyPending = false;
uint32_t nextSeq=0;
static String attendanceFile="/attendance.jsonl";
String adminUsername;
String adminPassword;
uint16_t studentFromSlot(uint16_t logicalSlot);
String recordAttendance(uint16_t slot,uint16_t confidence);
void initHardware();
void updateDeviceUI();

static bool lockSD(){return sdMutex && xSemaphoreTake(sdMutex,pdMS_TO_TICKS(1500))==pdTRUE;}
static void unlockSD(){xSemaphoreGive(sdMutex);}

// Mount/recover the SD card without disturbing the fingerprint UART.
// Retried periodically from loop() if the card is removed or unavailable.
bool ensureSD(){
  if(sdOK) return true;
  lastSDRetryAt=millis();
  if(!sdMutex) return false;
  digitalWrite(PIN_TFT_CS,HIGH);
  digitalWrite(PIN_SD_CS,HIGH);
  if(!SD.begin(PIN_SD_CS,SPI,1000000)){
    sdOK=false;
    sdLastError="SD.begin failed (check FAT32 card, power, CS GPIO5, SCK18, MISO19, MOSI23)";
    Serial.println(sdLastError);
    return false;
  }
  uint8_t type=SD.cardType();
  if(type==CARD_NONE){
    SD.end(); sdOK=false; sdLastError="No SD card detected";
    Serial.println(sdLastError); return false;
  }
  if(!SD.exists(attendanceFile)){
    File created=SD.open(attendanceFile,FILE_WRITE);
    if(!created){SD.end();sdOK=false;sdLastError="Mounted, but could not create /attendance.jsonl";Serial.println(sdLastError);return false;}
    created.flush();created.close();
  }
  File check=SD.open(attendanceFile,FILE_READ);
  if(!check){SD.end();sdOK=false;sdLastError="Mounted, but /attendance.jsonl cannot be opened";Serial.println(sdLastError);return false;}
  sdLastFileSize=check.size();check.close();
  sdOK=true;sdLastError="";
  Serial.printf("SD READY: type=%u, attendance.jsonl=%u bytes\\n",type,(unsigned)sdLastFileSize);
  return true;
}
static String matchStudentAdmission(int number){ return String(number); }
static String matchStudentName(int number){ return "Student " + String(number); }

String recordAttendance(uint16_t slot,uint16_t confidence){
  if(!ensureSD())return "SD ERROR";
  const uint16_t studentNumber=studentFromSlot(slot);
  const uint32_t unixTime=(rtcOK && !rtc.lostPower()) ? rtc.now().unixtime() : 0;
  StaticJsonDocument<384> doc;
  doc["sequence"]=++nextSeq;
  doc["student_id"]=studentNumber;
  doc["slot"]=slot;
  doc["confidence"]=confidence;
  doc["timestamp_ms"]=unixTime ? (uint64_t)unixTime*1000ULL : 0;
  doc["uptime_ms"]=millis();
  doc["device_id"]=String((uint32_t)(ESP.getEfuseMac() & 0xFFFFFFFFULL),HEX);
  String line; serializeJson(doc,line); line += '\n';
  if(!lockSD())return "SD BUSY";
  File file=SD.open(attendanceFile,FILE_APPEND);
  if(!file){unlockSD();sdLastError="Could not open /attendance.jsonl for append";sdOK=false;return "SD OPEN ERROR";}
  const size_t before=file.size();
  const size_t written=file.write((const uint8_t*)line.c_str(),line.length());
  file.flush();
  const size_t after=file.size();
  file.close();
  unlockSD();
  if(written!=line.length() || after!=before+line.length()){
    sdLastError="Attendance write verification failed";
    return "SD WRITE INCOMPLETE";
  }
  sdLastFileSize=after;
  sdSuccessfulRecords++;
  sdLastError="";
  lastAdmission=String(studentNumber);
  lastStudentName=matchStudentName(studentNumber);
  lastMark="RECORDED";
  return "RECORDED";
}
static void drawHeader(){
  tft.fillScreen(ST77XX_BLACK);
  tft.setTextWrap(false);
  tft.setTextColor(ST77XX_CYAN,ST77XX_BLACK);
  tft.setTextSize(1);
  tft.setCursor(4,4);
  tft.print("SMART PRAYER ATTENDANCE");
  tft.drawFastHLine(3,17,tft.width()-6,ST77XX_WHITE);
}
static bool isAsciiName(const String &value){
  for(size_t i=0;i<value.length();i++) if((uint8_t)value[i]>=0x80) return false;
  return true;
}
// Static 1-bit artwork for the 160x128 ST7735. Drawn directly from flash (PROGMEM).

static const uint8_t BMP_FINGERPRINT[392] PROGMEM = {
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x1c, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0xff, 0xc0, 0x00, 0x00,
  0x00, 0x00, 0x07, 0xff, 0xf0, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x00, 0x7c, 0x00, 0x00,
  0x00, 0x00, 0x3c, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x70, 0x00, 0x07, 0x00, 0x00,
  0x00, 0x00, 0xe0, 0x00, 0x03, 0x80, 0x00, 0x00, 0x01, 0xc0, 0x1c, 0x01, 0xc0, 0x00,
  0x00, 0x03, 0x81, 0xff, 0xc0, 0xe0, 0x00, 0x00, 0x07, 0x07, 0xff, 0xf0, 0x70, 0x00,
  0x00, 0x0e, 0x0f, 0x00, 0x78, 0x38, 0x00, 0x00, 0x0c, 0x1c, 0x00, 0x1c, 0x18, 0x00,
  0x00, 0x1c, 0x38, 0x00, 0x0e, 0x1c, 0x00, 0x00, 0x38, 0x70, 0x00, 0x07, 0x0e, 0x00,
  0x00, 0x30, 0xe0, 0x08, 0x03, 0x86, 0x00, 0x00, 0x71, 0xc0, 0xff, 0x81, 0xc7, 0x00,
  0x00, 0x61, 0x83, 0xff, 0xe0, 0xc3, 0x00, 0x00, 0x63, 0x07, 0x80, 0xf0, 0x63, 0x00,
  0x00, 0xc7, 0x0e, 0x00, 0x38, 0x71, 0x80, 0x00, 0xc6, 0x1c, 0x00, 0x1c, 0x31, 0x80,
  0x01, 0xce, 0x38, 0x00, 0x0e, 0x39, 0xc0, 0x01, 0x8c, 0x70, 0x08, 0x07, 0x18, 0xc0,
  0x01, 0x9c, 0x60, 0xff, 0x83, 0x1c, 0xc0, 0x03, 0x18, 0xe1, 0xff, 0xc3, 0x8c, 0x60,
  0x03, 0x18, 0xc3, 0xff, 0xe1, 0x8c, 0x60, 0x03, 0x31, 0x87, 0xff, 0xf0, 0xc6, 0x60,
  0x07, 0x31, 0x8f, 0xff, 0xf8, 0xc6, 0x70, 0x06, 0x33, 0x9d, 0xff, 0xdc, 0xe6, 0x30,
  0x06, 0x73, 0x18, 0x2b, 0xcc, 0x67, 0x30, 0x06, 0x63, 0x38, 0x7f, 0xce, 0x63, 0x30,
  0x06, 0x66, 0x30, 0xff, 0xc6, 0x33, 0x30, 0x0e, 0x66, 0x31, 0xc3, 0xc6, 0x33, 0x38,
  0x0c, 0xe6, 0x63, 0x81, 0xe3, 0x33, 0x98, 0x0c, 0xc6, 0x63, 0x00, 0x63, 0x31, 0x98,
  0x0c, 0xcc, 0x67, 0x00, 0x73, 0x19, 0x98, 0x0c, 0xcc, 0xc6, 0x08, 0x31, 0x99, 0x98,
  0x0c, 0xcc, 0xce, 0x3e, 0x39, 0x99, 0x98, 0x0c, 0xcc, 0xcc, 0x7f, 0x19, 0x99, 0x98,
  0x0c, 0xcc, 0xcc, 0x63, 0x19, 0x99, 0x98, 0x0c, 0xcc, 0xcc, 0xc1, 0x99, 0x99, 0x98,
  0x0c, 0xcc, 0xcc, 0xc1, 0x99, 0x99, 0x98, 0x1d, 0xdc, 0xcc, 0xc1, 0x99, 0x9d, 0xdc,
  0x1d, 0xdd, 0xdd, 0xc1, 0xdd, 0xdd, 0xdc, 0x1d, 0xdd, 0xdd, 0xc1, 0xdd, 0xdd, 0xdc,
  0x08, 0x88, 0x88, 0x80, 0x88, 0x88, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
};

static const uint8_t BMP_SUCCESS[512] PROGMEM = {
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x1F,0x80,0x00,0x00,0x00,0x00,0x00,0x00,0x3F,0xC0,
  0x00,0x00,0x00,0x00,0x00,0x00,0x7F,0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x7F,0xC0,
  0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0xC0,0x00,0x00,0x00,0x00,0x00,0x01,0xFF,0xC0,
  0x00,0x00,0x00,0x00,0x00,0x03,0xFF,0xC0,0x00,0x00,0x00,0x00,0x00,0x07,0xFF,0x80,
  0x00,0x00,0x00,0x00,0x00,0x0F,0xFF,0x00,0x00,0x00,0x00,0x00,0x00,0x0F,0xFE,0x00,
  0x00,0x00,0x00,0x00,0x00,0x1F,0xFC,0x00,0x00,0x00,0x00,0x00,0x00,0x3F,0xF8,0x00,
  0x00,0x00,0x00,0x00,0x00,0x7F,0xF8,0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0xF0,0x00,
  0x00,0x00,0x00,0x00,0x01,0xFF,0xE0,0x00,0x00,0x00,0x00,0x00,0x03,0xFF,0xC0,0x00,
  0x00,0x00,0x00,0x00,0x03,0xFF,0x80,0x00,0x00,0x00,0x00,0x00,0x07,0xFF,0x00,0x00,
  0x00,0x00,0x00,0x00,0x0F,0xFE,0x00,0x00,0x00,0x00,0x00,0x00,0x1F,0xFE,0x00,0x00,
  0x00,0xFC,0x00,0x00,0x3F,0xFC,0x00,0x00,0x01,0xFE,0x00,0x00,0x7F,0xF8,0x00,0x00,
  0x01,0xFF,0x00,0x00,0xFF,0xF0,0x00,0x00,0x01,0xFF,0x80,0x00,0xFF,0xE0,0x00,0x00,
  0x01,0xFF,0xC0,0x01,0xFF,0xC0,0x00,0x00,0x01,0xFF,0xE0,0x03,0xFF,0x80,0x00,0x00,
  0x01,0xFF,0xF0,0x07,0xFF,0x80,0x00,0x00,0x00,0xFF,0xF8,0x0F,0xFF,0x00,0x00,0x00,
  0x00,0x7F,0xFC,0x1F,0xFE,0x00,0x00,0x00,0x00,0x3F,0xFE,0x3F,0xFC,0x00,0x00,0x00,
  0x00,0x1F,0xFF,0x3F,0xF8,0x00,0x00,0x00,0x00,0x0F,0xFF,0xFF,0xF0,0x00,0x00,0x00,
  0x00,0x07,0xFF,0xFF,0xE0,0x00,0x00,0x00,0x00,0x03,0xFF,0xFF,0xE0,0x00,0x00,0x00,
  0x00,0x01,0xFF,0xFF,0xC0,0x00,0x00,0x00,0x00,0x00,0xFF,0xFF,0x80,0x00,0x00,0x00,
  0x00,0x00,0x7F,0xFF,0x00,0x00,0x00,0x00,0x00,0x00,0x3F,0xFE,0x00,0x00,0x00,0x00,
  0x00,0x00,0x1F,0xFC,0x00,0x00,0x00,0x00,0x00,0x00,0x0F,0xFC,0x00,0x00,0x00,0x00,
  0x00,0x00,0x07,0xF8,0x00,0x00,0x00,0x00,0x00,0x00,0x03,0xF0,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
};

static const uint8_t BMP_FAILURE[512] PROGMEM = {
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x1F,0x80,0x00,0x00,0x01,0xF8,0x00,0x00,0x3F,0xC0,0x00,0x00,0x03,0xFC,0x00,
  0x00,0x3F,0xE0,0x00,0x00,0x07,0xFC,0x00,0x00,0x3F,0xF0,0x00,0x00,0x0F,0xFC,0x00,
  0x00,0x3F,0xF8,0x00,0x00,0x1F,0xFC,0x00,0x00,0x3F,0xFC,0x00,0x00,0x3F,0xFC,0x00,
  0x00,0x3F,0xFE,0x00,0x00,0x7F,0xFC,0x00,0x00,0x1F,0xFF,0x00,0x00,0xFF,0xF8,0x00,
  0x00,0x0F,0xFF,0x80,0x01,0xFF,0xF0,0x00,0x00,0x07,0xFF,0xC0,0x03,0xFF,0xE0,0x00,
  0x00,0x03,0xFF,0xE0,0x07,0xFF,0xC0,0x00,0x00,0x01,0xFF,0xF0,0x0F,0xFF,0x80,0x00,
  0x00,0x00,0xFF,0xF8,0x1F,0xFF,0x00,0x00,0x00,0x00,0x7F,0xFC,0x3F,0xFE,0x00,0x00,
  0x00,0x00,0x3F,0xFE,0x7F,0xFC,0x00,0x00,0x00,0x00,0x1F,0xFF,0xFF,0xF8,0x00,0x00,
  0x00,0x00,0x0F,0xFF,0xFF,0xF0,0x00,0x00,0x00,0x00,0x07,0xFF,0xFF,0xE0,0x00,0x00,
  0x00,0x00,0x03,0xFF,0xFF,0xC0,0x00,0x00,0x00,0x00,0x01,0xFF,0xFF,0x80,0x00,0x00,
  0x00,0x00,0x00,0xFF,0xFF,0x00,0x00,0x00,0x00,0x00,0x00,0x7F,0xFE,0x00,0x00,0x00,
  0x00,0x00,0x00,0x7F,0xFE,0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0xFF,0x00,0x00,0x00,
  0x00,0x00,0x01,0xFF,0xFF,0x80,0x00,0x00,0x00,0x00,0x03,0xFF,0xFF,0xC0,0x00,0x00,
  0x00,0x00,0x07,0xFF,0xFF,0xE0,0x00,0x00,0x00,0x00,0x0F,0xFF,0xFF,0xF0,0x00,0x00,
  0x00,0x00,0x1F,0xFF,0xFF,0xF8,0x00,0x00,0x00,0x00,0x3F,0xFE,0x7F,0xFC,0x00,0x00,
  0x00,0x00,0x7F,0xFC,0x3F,0xFE,0x00,0x00,0x00,0x00,0xFF,0xF8,0x1F,0xFF,0x00,0x00,
  0x00,0x01,0xFF,0xF0,0x0F,0xFF,0x80,0x00,0x00,0x03,0xFF,0xE0,0x07,0xFF,0xC0,0x00,
  0x00,0x07,0xFF,0xC0,0x03,0xFF,0xE0,0x00,0x00,0x0F,0xFF,0x80,0x01,0xFF,0xF0,0x00,
  0x00,0x1F,0xFF,0x00,0x00,0xFF,0xF8,0x00,0x00,0x3F,0xFE,0x00,0x00,0x7F,0xFC,0x00,
  0x00,0x3F,0xFC,0x00,0x00,0x3F,0xFC,0x00,0x00,0x3F,0xF8,0x00,0x00,0x1F,0xFC,0x00,
  0x00,0x3F,0xF0,0x00,0x00,0x0F,0xFC,0x00,0x00,0x3F,0xE0,0x00,0x00,0x07,0xFC,0x00,
  0x00,0x3F,0xC0,0x00,0x00,0x03,0xFC,0x00,0x00,0x1F,0x80,0x00,0x00,0x01,0xF8,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,
  0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00
};

static void setTftResult(bool success,uint16_t student,
                          const String &message,uint8_t kind) {
  tftResultScreen=true;
  tftResultSuccess=success;
  tftResultStudent=student;
  tftResultMessage=message;
  tftResultKind=kind;
  tftResultUntil=millis()+300UL;
  ++tftResultSequence;
  lastTftFrame="";
}

// Large high-contrast seven-segment numerals sized for the 160x128 TFT.
static void drawSevenSegmentDigit(int16_t x,int16_t y,uint8_t digit,uint16_t color) {
  static const uint8_t segments[10]={
    0b0111111,0b0000110,0b1011011,0b1001111,0b1100110,
    0b1101101,0b1111101,0b0000111,0b1111111,0b1101111
  };
  if(digit>9)return;
  uint8_t m=segments[digit];
  if(m&0b0000001)tft.fillRoundRect(x+5,y,15,5,2,color);
  if(m&0b0000010)tft.fillRoundRect(x+20,y+5,5,14,2,color);
  if(m&0b0000100)tft.fillRoundRect(x+20,y+23,5,14,2,color);
  if(m&0b0001000)tft.fillRoundRect(x+5,y+37,15,5,2,color);
  if(m&0b0010000)tft.fillRoundRect(x,y+23,5,14,2,color);
  if(m&0b0100000)tft.fillRoundRect(x,y+5,5,14,2,color);
  if(m&0b1000000)tft.fillRoundRect(x+5,y+18,15,5,2,color);
}

static void drawSevenSegmentNumber(uint16_t number,int16_t y,uint16_t color) {
  String digits=String(number);
  const int16_t width=25,gap=3;
  const int16_t total=digits.length()*width+(digits.length()-1)*gap;
  int16_t x=(tft.width()-total)/2;
  for(size_t i=0;i<digits.length();i++){
    drawSevenSegmentDigit(x,y,(uint8_t)(digits[i]-'0'),color);
    x+=width+gap;
  }
}

void updateDeviceUI(){
  // Hold each result image for 0.3 seconds, then restore the normal waiting screen.
  if(tftResultScreen&&(int32_t)(millis()-tftResultUntil)>=0){
    tftResultScreen=false;
    lastTftFrame="";
    drawHeader();
  }
  const bool fingerTouch=digitalRead(PIN_FP_WAKEUP)==LOW;
  String frameKey;
  if(tftResultScreen)frameKey="R:"+String(tftResultSequence);
  else if(tftEnrollment)frameKey="E:"+String(tftEnrollStudent)+":"+String(tftEnrollTemplate)+":"+String(tftEnrollProgress)+":"+String(tftEnrollStage);
  else frameKey="I:"+lastAdmission+":"+lastStudentName+":"+lastMark+":"+String(fingerTouch)+":"+String(rapidMode)+":"+String((uint8_t)state);
  if(frameKey==lastTftFrame)return;
  lastTftFrame=frameKey;
  if(!lockSD())return;

  if(tftResultScreen){
    // Dark, calm result colours keep the white bitmap and index digits crisp.
    const uint16_t bg=tftResultSuccess?tft.color565(0,82,46):tft.color565(132,5,18);
    tft.fillScreen(bg);
    tft.setTextColor(ST77XX_WHITE,bg);
    tft.setTextSize(1);
    if(tftResultSuccess){
      // The check is a clean standalone bitmap, not a thin symbol inside a ring.
      tft.drawBitmap(48,4,BMP_SUCCESS,64,64,ST77XX_WHITE);
      const char *label=tftResultKind==3?"REGISTERED OK":"ATTENDANCE OK";
      tft.setCursor((tft.width()-(int16_t)strlen(label)*6)/2,69);
      tft.print(label);
      if(tftResultStudent>0)drawSevenSegmentNumber(tftResultStudent,82,ST77XX_WHITE);
    }else{
      // The X is a separate bold bitmap and fills the available result area.
      tft.drawBitmap(48,7,BMP_FAILURE,64,64,ST77XX_WHITE);
      const char *label=tftResultKind==2?"UNKNOWN FINGER":
                        (tftResultStudent>0?"MATCH NOT SAVED":"SCAN ERROR");
      tft.setCursor((tft.width()-(int16_t)strlen(label)*6)/2,82);
      tft.print(label);
      const char *retry="TRY AGAIN";
      tft.setCursor((tft.width()-(int16_t)strlen(retry)*6)/2,101);
      tft.print(retry);
    }
    unlockSD();return;
  }

  tft.fillRect(0,18,tft.width(),tft.height()-18,ST77XX_BLACK);
  if(tftEnrollment){
    String nm=matchStudentName(tftEnrollStudent);
    String adm=matchStudentAdmission(tftEnrollStudent);
    tft.setTextColor(ST77XX_WHITE,ST77XX_BLACK);tft.setTextSize(1);tft.setCursor(8,23);
    if(isAsciiName(nm))tft.print(nm.substring(0,24));else tft.print("STUDENT "+String(tftEnrollStudent));
    tft.setTextColor(ST77XX_CYAN,ST77XX_BLACK);tft.setCursor(8,35);tft.print("INDEX: ");tft.print(adm.substring(0,16));
    tft.fillRoundRect(5,50,tft.width()-10,70,5,ST77XX_BLUE);
    tft.setTextColor(ST77XX_WHITE,ST77XX_BLUE);tft.setTextSize(1);tft.setCursor(12,56);
    tft.print(tftEnrollTemplate==1?"PRIMARY FINGER":"SECONDARY FINGER");
    tft.setTextSize(2);tft.setCursor(12,70);
    char progressText[16];snprintf(progressText,sizeof(progressText),"%02u / 06",tftEnrollProgress);tft.print(progressText);
    for(uint8_t i=0;i<6;i++){uint16_t c=i<tftEnrollProgress?ST77XX_GREEN:ST77XX_WHITE;tft.fillRoundRect(12+i*22,96,18,7,2,c);}
    tft.setTextSize(1);tft.setTextColor(ST77XX_WHITE,ST77XX_BLUE);tft.setCursor(12,108);
    if(tftEnrollStage==1)tft.print("PLACE FINGER");
    else if(tftEnrollStage==2)tft.print("REMOVE FINGER");
    else if(tftEnrollStage==13)tft.print("CHECKING FINGER");
    else if(tftEnrollStage==14)tft.print("BUILDING TEMPLATE");
    else if(tftEnrollStage==15)tft.print("SAVING TEMPLATE");
    unlockSD();return;
  }

  tft.drawBitmap(52,24,BMP_FINGERPRINT,56,56,ST77XX_WHITE);
  const bool scannerRunning=rapidMode||state==ST_IDENTIFY_ACTIVE||state==ST_WAIT_CLEAR;
  const char *prompt,*subline;
  if(scannerRunning&&state==ST_WAIT_CLEAR&&fingerTouch){prompt="LIFT FINGER";subline="NEXT STUDENT";}
  else if(scannerRunning&&fingerTouch){prompt="READING FINGER";subline="KEEP FINGER STILL";}
  else if(scannerRunning){prompt="PLACE FINGER";subline="READY TO SCAN";}
  else{prompt="SCANNER READY";subline="START SCAN IN APP";}
  tft.setTextColor(ST77XX_WHITE,ST77XX_BLACK);tft.setTextSize(1);
  tft.setCursor((tft.width()-(int16_t)strlen(prompt)*6)/2,87);tft.print(prompt);
  tft.setTextColor(ST77XX_CYAN,ST77XX_BLACK);
  tft.setCursor((tft.width()-(int16_t)strlen(subline)*6)/2,103);tft.print(subline);
  unlockSD();
}
void initHardware(){
  sdMutex=xSemaphoreCreateMutex();
  SPI.begin(18,19,23,PIN_SD_CS);
  pinMode(PIN_TFT_CS,OUTPUT);digitalWrite(PIN_TFT_CS,HIGH);
  pinMode(PIN_SD_CS,OUTPUT);digitalWrite(PIN_SD_CS,HIGH);
  tft.initR(INITR_BLACKTAB);
  tft.setRotation(1);
  drawHeader();
  sdOK=false;
  ensureSD();
  Wire.begin(21,22);rtcOK=rtc.begin();
  if(rtcOK && rtc.lostPower())Serial.println("RTC time is not set. Set the clock from the Android app.");
}
HardwareSerial fpSerial(2); // UART2: GPIO16 RX, GPIO17 TX
Adafruit_Fingerprint finger(&fpSerial);
WebServer server(80);

const char *AP_SSID = "SmartPrayer-Device";
const char *AP_PASS = "PrayerDevice26";
const uint16_t MAX_STUDENTS = 750;
const uint16_t LOGICAL_SLOT_COUNT = 1500;
const uint8_t SCANS_PER_TEMPLATE = 6;
Preferences devicePrefs;
bool secondaryFingerEnabled = false;
// R503Pro manual lists GREEN as Aura LED color index 0x04.
const uint8_t R503PRO_LED_GREEN = 0x04;

// -------- BUZZER CONFIGURATION --------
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
  if (kind == 6) {
    soundNotes = SOUND_REGISTER;
    soundLength = 2;
  } else if (kind == 7) {
    soundNotes = SOUND_LATE;
    soundLength = sizeof(SOUND_LATE) / sizeof(SOUND_LATE[0]);
  } else if (kind == 8) {
    soundNotes = SOUND_REGISTER;
    soundLength = sizeof(SOUND_REGISTER) / sizeof(SOUND_REGISTER[0]);
  } else if (kind == 1) {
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
uint8_t templatesWanted = 1; // Secondary template is optional.
bool enrollSecondaryOnly = false;
// Independent 1:N pre-check before enrollment: reject any finger already
// stored anywhere in the sensor, including another student's slot.
bool enrollDuplicateCheck = false;
bool enrollStartPending = false;
int matchedSlot = -1;
int matchedStudent = -1;
uint16_t matchConfidence = 0;
unsigned long searchMs = 0; // recognition processing time after capture progress
unsigned long firstCaptureAt = 0;
String statusText = "Starting...";
String statusStyle = "working";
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

#include "web_page.h"


void say(const String &s) { statusText = s; Serial.println(s); }

// Never issue ordinary Adafruit commands while the sensor is running
// AutoEnroll or AutoIdentify. The sensor sends its own asynchronous replies.
void setRing(uint8_t color) {
  if (!sensorOK || state == ST_ENROLL_ACTIVE || state == ST_IDENTIFY_ACTIVE || state == ST_CANCELING) return;
  finger.LEDcontrol(FINGERPRINT_LED_ON, 0, color);
}

void finish(const String &message, const String &style) {
  state = ST_IDLE;
  if(tftEnrollment)setTftResult(style=="ok",tftEnrollStudent,message,style=="ok"?3:4);
  tftEnrollment = false;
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

// UI uses logical slots 1..1500; the R503Pro uses native PageIDs 0..1499.
uint16_t firstSlot(uint16_t student) { return student; }
uint16_t secondSlot(uint16_t student) { return student + 750; }
uint16_t logicalToSensorId(uint16_t logicalSlot) { return logicalSlot - 1; }
uint16_t sensorIdToLogical(uint16_t sensorId) { return sensorId + 1; }
uint16_t studentFromSlot(uint16_t logicalSlot) {
  return logicalSlot <= 750 ? logicalSlot : logicalSlot - 750;
}
bool validLogicalSlot(uint16_t logicalSlot) {
  return logicalSlot >= 1 && logicalSlot <= LOGICAL_SLOT_COUNT;
}

// Read the sensor's native template index bitmap (command 0x1F).
// Unlike loadModel(), this tells us whether a page is occupied without trying
// to load a possibly empty/corrupt template into the character buffer.
// R503 bitmap: 256 IDs per page, 32 bytes; bit 7 represents the first ID.
bool readTemplateBitmapPage(uint8_t page, uint8_t bitmap[32], uint8_t &sensorCode) {
  const uint16_t firstId = (uint16_t)page * 256U;
  if (sensorCapacity == 0 || firstId >= sensorCapacity) {
    sensorCode = 0x0B;
    return false;
  }
  discardOldPackets();
  sendFP(0x1F, &page, 1);

  uint8_t packet[44];
  size_t pos = 0;
  const unsigned long started = millis();
  while (pos < sizeof(packet) && millis() - started < 1800UL) {
    if (!fpSerial.available()) { delay(1); continue; }
    const uint8_t b = (uint8_t)fpSerial.read();
    if (pos == 0 && b != 0xEF) continue;
    if (pos == 1 && b != 0x01) { pos = 0; continue; }
    packet[pos++] = b;
  }
  if (pos != sizeof(packet) || packet[6] != 0x07 ||
      packet[7] != 0x00 || packet[8] != 0x23) {
    sensorCode = 0xFE;
    return false;
  }
  uint16_t sum = 0;
  for (uint8_t i = 6; i < 42; i++) sum += packet[i];
  const uint16_t received = ((uint16_t)packet[42] << 8) | packet[43];
  if (sum != received) { sensorCode = 0xFD; return false; }
  sensorCode = packet[9];
  if (sensorCode != 0x00) return false;
  memcpy(bitmap, packet + 10, 32);
  return true;
}

bool readTemplateOccupied(uint16_t sensorId, bool &occupied, uint8_t &sensorCode) {
  if (sensorId >= sensorCapacity) { sensorCode = 0x0B; return false; }
  uint8_t bitmap[32];
  if (!readTemplateBitmapPage((uint8_t)(sensorId >> 8), bitmap, sensorCode)) return false;
  const uint16_t offset = sensorId & 0x00FF;
  const uint8_t mask = (uint8_t)(1U << (7 - (offset % 8)));
  occupied = (bitmap[offset / 8] & mask) != 0;
  return true;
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

// Automatic R503 recovery: restart UART and re-authenticate without requiring
// a person to press the ESP32 EN button. If the sensor stays unresponsive,
// perform one automatic ESP32 restart per fault episode; retry quietly after it.
unsigned long sensorHealthAt=0;
unsigned long sensorRetryAt=0;
uint8_t sensorFailStreak=0;
bool recoverFingerprintSensor(const char *reason){
  rapidMode=false;
  retryAfterCancel=false;
  state=ST_IDLE;
  sensorOK=false;
  rxPos=0; rxExpected=0;
  fpSerial.end();
  delay(100);
  while(fpSerial.available()) fpSerial.read();
  fpSerial.begin(57600,SERIAL_8N1,16,17);
  finger.begin(57600);
  delay(180);
  if(finger.verifyPassword()){
    sensorOK=true;
    if(finger.getParameters()==FINGERPRINT_OK) sensorCapacity=finger.capacity;
    sensorFailStreak=0;
    sensorRetryAt=0;
    devicePrefs.putBool("fp_auto_reset_done",false);
    recount();
    finish(String("Fingerprint sensor recovered automatically (")+reason+"). Ready.", "working");
    Serial.println("R503 recovery succeeded.");
    return true;
  }
  sensorFailStreak++;
  sensorRetryAt=millis()+5000UL;
  statusText="Fingerprint sensor not responding. Automatic recovery retry "+String(sensorFailStreak)+".";
  statusStyle="error";
  Serial.println(statusText);
  if(sensorFailStreak>=3 && !devicePrefs.getBool("fp_auto_reset_done",false)){
    devicePrefs.putBool("fp_auto_reset_done",true);
    Serial.println("R503 still not responding; restarting ESP32 automatically once.");
    delay(150);
    ESP.restart();
  }
  return false;
}
void sensorHealthTask(){
  if(state!=ST_IDLE || rapidMode) return;
  const unsigned long now=millis();
  if(!sensorOK){
    if((int32_t)(now-sensorRetryAt)>=0) recoverFingerprintSensor("retry");
    return;
  }
  if(now-sensorHealthAt<30000UL) return;
  sensorHealthAt=now;
  if(!finger.verifyPassword()){
    Serial.println("R503 health check failed; starting automatic recovery.");
    recoverFingerprintSensor("health check");
  }else{
    sensorFailStreak=0;
    devicePrefs.putBool("fp_auto_reset_done",false);
  }
}

bool ready() {
  if (!sensorOK) { server.send(503,"text/plain","Sensor unavailable."); return false; }
  if (state != ST_IDLE || rapidMode) { server.send(409,"text/plain","Operation running. Stop continuous scanning or cancel first."); return false; }
  return true;
}

void sendStatus() {
  uint8_t done = templatesSaved * 6 + completedInTemplate;
  uint8_t totalScans = templatesWanted * 6;
  if (done > totalScans) done = totalScans;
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
  json += ",\"finger_touch\":" + String(digitalRead(PIN_FP_WAKEUP)==LOW ? "true" : "false");
  json += ",\"secondary_enabled\":" + String(secondaryFingerEnabled ? "true" : "false");
  json += ",\"template\":" + String(activeTemplate);
  json += ",\"completed\":" + String(done);
  json += ",\"total_scans\":" + String(totalScans);
  json += ",\"matched_slot\":" + String(matchedSlot);
  json += ",\"matched_student\":" + String(matchedStudent);
  json += ",\"confidence\":" + String(matchConfidence);
  json += ",\"search_ms\":" + String(searchMs);
  json += ",\"style\":\"" + statusStyle + "\"";
  // statusText has no unescaped quoted strings or backslashes in our messages.
  json += ",\"sd_ready\":" + String(sdOK ? "true" : "false");
  json += ",\"sd_file_bytes\":" + String((unsigned long)sdLastFileSize);
  json += ",\"sd_records_written\":" + String((unsigned long)sdSuccessfulRecords);
  json += ",\"sd_error\":\"" + sdLastError + "\"";
  json += ",\"message\":\"" + statusText + "\"}";
  server.sendHeader("Cache-Control","no-store");
  server.send(200,"application/json",json);
}

void startNativeEnroll(uint8_t templateNumber) {
  activeTemplate = templateNumber;
  tftEnrollTemplate = templateNumber;
  tftEnrollProgress = 0;
  tftEnrollStage = 1;
  completedInTemplate = 0;
  const uint16_t logicalSlot = templateNumber == 1 ? firstSlot(activeStudent) : secondSlot(activeStudent);
  const uint16_t sensorId = logicalToSensorId(logicalSlot);
  // Never overwrite IDs; duplicate-fingerprint detection is enabled for both fingers.
  const uint8_t ENROLL_ALLOW_OVERWRITE_ID = 0;
  const uint8_t ENROLL_ALLOW_DUPLICATE_FINGER = 0;
  const uint8_t ENROLL_RETURN_STEP_STATUS = 1;
  const uint8_t ENROLL_REQUIRE_FINGER_LIFT = 1;
  const uint8_t params[] = {
    (uint8_t)(sensorId >> 8), (uint8_t)sensorId,
    ENROLL_ALLOW_OVERWRITE_ID, ENROLL_ALLOW_DUPLICATE_FINGER,
    ENROLL_RETURN_STEP_STATUS, ENROLL_REQUIRE_FINGER_LIFT
  };
  discardOldPackets();
  state = ST_ENROLL_ACTIVE;
  stateStart = millis();
  statusStyle = "working";
  say(String(templateNumber == 1 ? "PRIMARY" : "SECONDARY") +
      " fingerprint: PLACE THE " + (templateNumber == 1 ? "FIRST" : "OTHER") + " FINGER. Sample 1/6.");
  playSound(6);
  sendFP(0x31, params, sizeof(params));
}

void doEnroll() {
  if (!ready()) return;
  uint16_t student;
  if (!validStudent(student)) return;
  templatesWanted = secondaryFingerEnabled ? 2 : 1;
  enrollSecondaryOnly = false;
  const uint16_t primaryId = logicalToSensorId(firstSlot(student));
  const uint16_t secondaryId = logicalToSensorId(secondSlot(student));
  if (sensorCapacity == 0 || primaryId >= sensorCapacity ||
      (templatesWanted == 2 && secondaryId >= sensorCapacity)) {
    server.send(400,"text/plain","The sensor does not report enough storage capacity for the selected slot(s)."); return;
  }
  // Use the authoritative sensor index bitmap. R503 variants differ in
  // their loadModel() response for an empty slot (0x22 or 0x0C); 0x0C is
  // also documented as an invalid/unreadable template, so it is NOT safe
  // to interpret that response as proof of emptiness.
  bool primaryOccupied = false, secondaryOccupied = false;
  uint8_t primaryCheckCode = 0, secondaryCheckCode = 0;
  if (!readTemplateOccupied(primaryId, primaryOccupied, primaryCheckCode)) {
    server.send(503,"text/plain","Cannot read primary slot index table (sensor code 0x"+String(primaryCheckCode,HEX)+"). No registration started; existing templates are untouched."); return;
  }
  if (primaryOccupied) {
    if (templatesWanted != 2) {
      server.send(409,"text/plain","Primary fingerprint already exists. Enable secondary fingerprint to register the other finger, or delete both slots first."); return;
    }
    if (!readTemplateOccupied(secondaryId, secondaryOccupied, secondaryCheckCode)) {
      server.send(503,"text/plain","Cannot read secondary slot index table (sensor code 0x"+String(secondaryCheckCode,HEX)+"). No registration started; existing templates are untouched."); return;
    }
    if (secondaryOccupied) {
      server.send(409,"text/plain","Both fingerprint slots are already occupied."); return;
    }
    enrollSecondaryOnly = true;
  } else if (templatesWanted == 2) {
    if (!readTemplateOccupied(secondaryId, secondaryOccupied, secondaryCheckCode)) {
      server.send(503,"text/plain","Cannot read secondary slot index table (sensor code 0x"+String(secondaryCheckCode,HEX)+"). No registration started; existing templates are untouched."); return;
    }
    if (secondaryOccupied) {
      server.send(409,"text/plain","Secondary slot is occupied while primary is empty. Resolve this incomplete registration before continuing."); return;
    }
  }
  activeStudent = student;
  tftEnrollStudent = student;
  tftEnrollment = true;
  tftEnrollTemplate = 1;
  tftEnrollProgress = 0;
  tftEnrollStage = 1;
  templatesSaved = enrollSecondaryOnly ? 1 : 0;
  lastResultKind = 0;
  matchedSlot = matchedStudent = -1;
  matchConfidence = 0;
  searchMs = 0;
  setRing(FINGERPRINT_LED_PURPLE);
  // First ask the sensor to identify this finger against every existing
  // template. This independent check prevents duplicate enrollment even on
  // sensor firmware variants that do not reliably enforce AutoEnroll flags.
  if (storedCount > 0) {
    enrollDuplicateCheck = true;
    enrollStartPending = false;
    rapidMode = false;
    startIdentifyCommand();
    server.send(200,"text/plain","Duplicate check started. Touch the finger once; if it is new, lift it and six-sample enrollment will begin.");
    return;
  }
  enrollDuplicateCheck = false;
  enrollStartPending = false;
  startNativeEnroll(enrollSecondaryOnly ? 2 : 1);
  server.send(200,"text/plain",enrollSecondaryOnly ? "Primary already exists. Registering the different secondary finger: 6 scans." : (templatesWanted == 1 ? "AutoEnroll started: 6 scans, one template." : "AutoEnroll started: 6 + 6 scans."));
}

void startIdentifyCommand() {
  // Never interrupt a success/failure result before its full 0.3-second hold.
  // A request arriving during that time is queued. The wait state will not
  // query the sensor until the hold ends, then it waits for a clear sensor.
  if(tftResultScreen && (int32_t)(tftResultUntil-millis())>0){
    identifyPending=true;
    state=ST_WAIT_CLEAR;
    stateStart=millis();
    lastPoll=0;
    noFingerSamples=0;
    statusStyle="working";
    say("Showing the previous result for 0.3 seconds. Lift the finger; next scan will start after the screen clears.");
    return;
  }
  if(tftResultScreen){
    tftResultScreen=false;
    drawHeader();
    lastTftFrame="";
  }
  identifyPending=false;
  setRing(FINGERPRINT_LED_BLUE);
  uint16_t slotsToSearch = sensorCapacity;
  if (slotsToSearch == 0 || slotsToSearch > 1500) slotsToSearch = 1500;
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
  identifyPending=false;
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
  identifyPending = false;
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
  if (!ready()) return;
  uint16_t student;
  if (!validStudent(student)) return;
  const uint16_t primaryId = logicalToSensorId(firstSlot(student));
  const uint16_t secondaryId = logicalToSensorId(secondSlot(student));
  bool primaryOccupied=false, secondaryOccupied=false;
  uint8_t primaryCode=0, secondaryCode=0;
  // Inspect both slots before deleting either one.
  if(!readTemplateOccupied(primaryId,primaryOccupied,primaryCode) ||
     !readTemplateOccupied(secondaryId,secondaryOccupied,secondaryCode)){
    const uint8_t code = primaryCode ? primaryCode : secondaryCode;
    server.send(503,"text/plain","Cannot safely inspect both fingerprint slots (sensor code 0x"+String(code,HEX)+"). Nothing was deleted."); return;
  }
  uint8_t firstDelete=0x22, secondDelete=0x22;
  if(primaryOccupied) firstDelete=finger.deleteModel(primaryId);
  if(secondaryOccupied) secondDelete=finger.deleteModel(secondaryId);
  const bool firstOK=!primaryOccupied || firstDelete==FINGERPRINT_OK;
  const bool secondOK=!secondaryOccupied || secondDelete==FINGERPRINT_OK;
  if(!firstOK || !secondOK){
    recount();
    finish("Delete incomplete: primary code "+String(firstDelete,HEX)+", secondary code "+String(secondDelete,HEX)+".","error");
    server.send(500,"text/plain",statusText); return;
  }
  // The R503Pro may update its index bitmap a short time after DeleteChar ACK.
  // Retry and require TWO consecutive clean reads of both student slots.
  bool primaryRemains=true,secondaryRemains=true;
  uint8_t verifyPrimary=0,verifySecondary=0;
  bool verifiedEmpty=false;
  uint8_t cleanReads=0;
  for(uint8_t attempt=0;attempt<6 && cleanReads<2;attempt++){
    delay(120);
    bool p=false, s2=false;
    bool pRead=readTemplateOccupied(primaryId,p,verifyPrimary);
    bool sRead=readTemplateOccupied(secondaryId,s2,verifySecondary);
    if(pRead && sRead && !p && !s2){
      primaryRemains=false; secondaryRemains=false; cleanReads++;
    }else{
      primaryRemains=p; secondaryRemains=s2; cleanReads=0;
    }
  }
  verifiedEmpty = cleanReads>=2;
  if(!verifiedEmpty){
    recount();
    String why="Deletion not yet verified. Primary bitmap code 0x"+String(verifyPrimary,HEX)+
      (primaryRemains?", still occupied":"")+
      "; secondary bitmap code 0x"+String(verifySecondary,HEX)+
      (secondaryRemains?", still occupied":"")+
      ". Do not re-enroll yet; check sensor status and retry removal.";
    server.send(500,"text/plain",why); return;
  }
  recount();
  finish("Student "+String(student)+": fingerprint slots verified empty.","ok");
  server.send(200,"application/json",R"json({"ok":true,"deleted":true})json");
}

void doDeleteAll() {
  if (!ready()) return;
  if (sensorCapacity == 0 || sensorCapacity > LOGICAL_SLOT_COUNT) {
    server.send(503,"text/plain","Sensor capacity is unavailable or outside the supported 1–1500 template range.");
    return;
  }

  uint16_t before = storedCount;
  if (finger.getTemplateCount() == FINGERPRINT_OK) before = finger.templateCount;

  uint8_t eraseCode = finger.emptyDatabase();
  if (eraseCode != FINGERPRINT_OK) {
    recount();
    String message = "Sensor rejected bulk fingerprint erase. Sensor code 0x" + String(eraseCode, HEX) + ".";
    finish(message, "error");
    server.send(500,"text/plain",message);
    return;
  }

  const uint8_t pageCount = (uint8_t)((sensorCapacity + 255U) / 256U);
  uint16_t remaining = 0;
  uint8_t failedPage = 0xFF;
  uint8_t verifyCode = 0;

  // Verify every native sensor page. If the R503 acknowledges before its
  // index bitmap settles, repeat the erase once and verify again.
  for (uint8_t attempt = 0; attempt < 2; attempt++) {
    remaining = 0;
    failedPage = 0xFF;
    for (uint8_t page = 0; page < pageCount; page++) {
      uint8_t bitmap[32];
      if (!readTemplateBitmapPage(page, bitmap, verifyCode)) {
        failedPage = page;
        break;
      }
      const uint16_t pageStart = (uint16_t)page * 256U;
      for (uint16_t offset = 0; offset < 256U; offset++) {
        if (pageStart + offset >= sensorCapacity) break;
        if (bitmap[offset / 8] & (uint8_t)(1U << (7 - (offset % 8)))) remaining++;
      }
    }
    if (failedPage != 0xFF || remaining == 0) break;
    if (attempt == 0) {
      delay(180);
      eraseCode = finger.emptyDatabase();
      if (eraseCode != FINGERPRINT_OK) break;
    }
  }

  recount();
  if (failedPage != 0xFF) {
    String message = "Bulk erase was acknowledged, but verification failed on sensor bitmap page " +
                     String(failedPage) + " (code 0x" + String(verifyCode, HEX) +
                     "). Check the sensor before enrolling again.";
    finish(message, "error");
    server.send(503,"text/plain",message);
    return;
  }
  if (remaining != 0) {
    String message = "Bulk erase incomplete: " + String(remaining) +
                     " fingerprint templates remain. Student records and attendance were not changed.";
    finish(message, "error");
    server.send(500,"text/plain",message);
    return;
  }

  finish("All " + String(before) +
         " fingerprint templates erased. Student records and attendance are unchanged.", "ok");
  server.send(200,"application/json",
              "{\"ok\":true,\"cleared\":true,\"deleted_templates\":" + String(before) + "}");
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
    identifyPending = false;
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
      tftEnrollStage = (step & 1) ? 1 : 2;
      if ((step & 1) == 0) {
        uint8_t count = step / 2;
        if (count > completedInTemplate) {
          completedInTemplate = count;
          tftEnrollProgress = count;
          playSound(4); // accepted-sample chirp
        }
        say(String(activeTemplate == 1 ? "PRIMARY" : "SECONDARY") + " sample " +
            String(completedInTemplate) + "/6 ACCEPTED. REMOVE FINGER.");
      } else {
        uint8_t n = (step + 1) / 2;
        if (n > 1) playSound(7);
        say(String(activeTemplate == 1 ? "PRIMARY" : "SECONDARY") +
            " sample " + String(n) + "/6: PLACE FINGER.");
      }
    } else if (step == 13) { tftEnrollStage=13; say("Checking duplicate fingerprint..."); }
    else if (step == 14) { tftEnrollStage=14; say("Combining six captures into one template..."); }
    else if (step == 15) {
      tftEnrollStage=15;
      const uint16_t expectedLogical = activeTemplate == 1 ? firstSlot(activeStudent) : secondSlot(activeStudent);
      const uint16_t expectedSensorId = logicalToSensorId(expectedLogical);
      if (id != expectedSensorId) { failOperation(0xFE,"AutoEnroll (wrong returned storage ID)"); return; }
      const uint16_t logicalSlot = sensorIdToLogical(id);
      completedInTemplate = 6;
      templatesSaved++;
      completedInTemplate = 0; // Saved captures are counted by templatesSaved.
      state = ST_WAIT_LIFT;
      stateStart = millis();
      recount();
      if (activeTemplate == 1 && templatesWanted == 2) {
        tftEnrollStage = 2;
        say("PRIMARY SAVED in logical slot " + String(logicalSlot) + ". REMOVE finger, then use the OTHER finger.");
        playSound(8);
      } else {
        appendLog(3, activeStudent, logicalSlot, 0, 0);
        String detail = templatesWanted == 1
          ? "SUCCESS: Student " + String(activeStudent) + " registered. Primary logical slot " + String(logicalSlot) + "."
          : "SUCCESS: Student " + String(activeStudent) + " registered with two different fingers in logical slots " + String(firstSlot(activeStudent)) + " and " + String(logicalSlot) + ".";
        finish(detail, "ok");
        playSound(3);
      }
    }
    return;
  }
  if (state != ST_IDENTIFY_ACTIVE) return;
  if (enrollDuplicateCheck) {
    if (code == 0 && step < 3) {
      if (step == 1) say("Checking whether this finger is already registered...");
      else if (step == 2) say("Comparing against all saved fingerprints...");
      return;
    }
    if (code == 0 && step == 3) {
      enrollDuplicateCheck = false;
      enrollStartPending = false;
      const uint16_t logical = sensorIdToLogical(id);
      const uint16_t existingStudent = validLogicalSlot(logical) ? studentFromSlot(logical) : 0;
      state = ST_IDLE;
      tftEnrollment = false;
      setTftResult(false, existingStudent, "DUPLICATE FINGER", 4);
      finish("REJECTED: This finger is already enrolled in slot " + String(logical) +
             (existingStudent ? " (student " + String(existingStudent) + ")." : ".") +
             " No new fingerprint was saved.", "error");
      playSound(2);
      return;
    }
    if (code == 0x09) {
      // No existing template matched. Wait until the finger is lifted before
      // starting the six-capture AutoEnroll command.
      enrollDuplicateCheck = false;
      enrollStartPending = true;
      state = ST_WAIT_CLEAR;
      stateStart = millis();
      lastPoll = 0;
      noFingerSamples = 0;
      say("NEW FINGER CONFIRMED. Lift your finger; six-sample enrollment will start.");
      return;
    }
    enrollDuplicateCheck = false;
    enrollStartPending = false;
    tftEnrollment = false;
    failOperation(code, "Fingerprint duplicate pre-check");
    return;
  }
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
      setTftResult(false,0,"UNKNOWN FINGER",2);
      waitForNextFinger("UNKNOWN fingerprint. No student matched.", "error");
      playSound(2);
    } else {
      lastResultKind = 4;
      if (rapidMode) rapidFailures++;
      appendLog(4, 0, 0, 0, searchMs);
      if (code == 0xFC) rapidMode = false; // unsupported command, don't retry indefinitely
      setTftResult(false,0,"SCAN ERROR",4);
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
    const uint16_t logicalSlot = sensorIdToLogical(id);
    if (validLogicalSlot(logicalSlot) && id < sensorCapacity) {
      matchedSlot = logicalSlot;
      matchedStudent = studentFromSlot(logicalSlot);
      lastResultKind = 1;
      if (rapidMode) rapidMatches++;
      appendLog(1, matchedStudent, logicalSlot, score, searchMs);
      String mark=recordAttendance(logicalSlot,score);
      if(mark=="RECORDED"){
        setTftResult(true,(uint16_t)matchedStudent,"ATTENDANCE OK",1);
        waitForNextFinger("RECORDED: Student " + String(matchedStudent) + " (slot " + String(logicalSlot) + ").", "ok");
        playSound(1);
      }else{
        setTftResult(false,(uint16_t)matchedStudent,"ATTENDANCE NOT SAVED",4);
        waitForNextFinger("MATCHED, BUT NOT SAVED: " + mark, "error");
        playSound(2);
      }
    } else {
      matchedStudent = -1;
      lastResultKind = 4;
      if (rapidMode) rapidFailures++;
      appendLog(4, 0, logicalSlot, score, searchMs);
      setTftResult(false,0,"UNASSIGNED FINGER",4);
      waitForNextFinger("Sensor returned an unassigned native ID " + String(id) + ".", "error");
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
    if (enrollStartPending) {
      if (millis() - lastPoll < 85) return;
      lastPoll = millis();
      uint8_t p = finger.getImage();
      if (p == FINGERPRINT_NOFINGER) {
        if (++noFingerSamples >= 2) {
          enrollStartPending = false;
          noFingerSamples = 0;
          startNativeEnroll(enrollSecondaryOnly ? 2 : 1);
        }
      } else {
        noFingerSamples = 0;
        if (millis() - stateStart > 20000UL) {
          enrollStartPending = false;
          tftEnrollment = false;
          finish("Enrollment cancelled: lift the finger after the duplicate check. No template was saved.", "error");
          playSound(2);
        }
      }
      return;
    }
    if (!rapidMode && !identifyPending) {
      finish("Continuous recognition stopped.","working");
      return;
    }
    // The result screen owns the sensor for the complete 0.3-second display.
    // Do not call getImage() here: a finger placed during the hold is ignored.
    if (tftResultScreen && (int32_t)(tftResultUntil-millis())>0) return;
    if (millis() - lastPoll < 85) return;
    lastPoll = millis();
    uint8_t p = finger.getImage();
    if (p == FINGERPRINT_NOFINGER) {
      if (++noFingerSamples >= 2) startIdentifyCommand();
    } else {
      // A finger was placed during the result hold (or is still present).
      // Keep waiting until it is lifted; require a fresh placement to scan.
      noFingerSamples = 0;
      if (millis() - stateStart > 6500UL && (millis() - stateStart < 6700UL))
        say("Please lift your finger before the next student scans.");
    }
  } else if (state == ST_WAIT_LIFT && activeTemplate == 1 && templatesWanted == 2) {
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
    say("Sensor did not acknowledge cancel. Recovering fingerprint reader automatically...");
    recoverFingerprintSensor("cancel timeout");
  }
}

bool adminAllowed();
void handleStudentLookup() {
  if(!adminAllowed())return;
  String value=server.arg("student_id");
  if(value.isEmpty())value=server.arg("index");
  if(value.length()<1||value.length()>3){server.send(400,"application/json",R"json({"ok":false,"error":"Enter a student fingerprint number from 1 to 750."})json");return;}
  for(size_t i=0;i<value.length();i++)if(value[i]<'0'||value[i]>'9'){server.send(400,"application/json",R"json({"ok":false,"error":"Student number must be numeric."})json");return;}
  int id=value.toInt();
  if(id<1||id>750){server.send(404,"application/json",R"json({"ok":false,"error":"Student number must be 1 to 750."})json");return;}
  StaticJsonDocument<256> doc;
  doc["ok"]=true; JsonObject item=doc.createNestedObject("student");
  item["fingerprint_number"]=id; item["admission"]=String(id);
  item["name"]="Student "+String(id); item["group_name"]="Roster is managed in the Android app";
  String out;serializeJson(doc,out);server.send(200,"application/json",out);
}

bool adminAllowed(){
  const String user=server.header("X-Device-User");
  const String pass=server.header("X-Device-Password");
  if(user!=adminUsername || pass!=adminPassword){
    server.send(401,"application/json",R"json({"ok":false,"error":"Device username or password is incorrect."})json");
    return false;
  }
  return true;
}

void handleAttendanceFile(){
  if(!adminAllowed())return;
  if(!sdOK){server.send(503,"text/plain","SD card unavailable.");return;}
  if(!lockSD()){server.send(503,"text/plain","SD card busy.");return;}
  File f=SD.open(attendanceFile,FILE_READ);
  if(!f){unlockSD();server.send(404,"text/plain","No attendance records yet.");return;}
  server.sendHeader("Content-Disposition","attachment; filename=attendance.jsonl");
  server.streamFile(f,"application/x-ndjson");
  f.close();unlockSD();
}

void setup() {
  pinMode(BUZZER_PIN, OUTPUT);
  pinMode(PIN_FP_WAKEUP, INPUT_PULLUP);
  buzzerOff();
  devicePrefs.begin("spa-device", false);
  secondaryFingerEnabled = devicePrefs.getBool("secondary", false);
  Serial.begin(115200);
  delay(300);
  fpSerial.begin(57600,SERIAL_8N1,16,17);
  finger.begin(57600);
  sensorOK = finger.verifyPassword();
  if (sensorOK) {
    devicePrefs.putBool("fp_auto_reset_done",false);
    if (finger.getParameters() == FINGERPRINT_OK) sensorCapacity = finger.capacity;
    recount();
    finish("Sensor ready. Native AutoEnroll 6+6 / AutoIdentify enabled.","working");
  } else {
    sensorRetryAt=millis()+5000UL;
    finish("Sensor not found. Automatic reconnection will retry.","error");
  }
  initHardware();
  // Standalone local device network: no router, hotspot client mode or cloud connection.
  setCpuFrequencyMhz(160);
  WiFi.mode(WIFI_AP);
  WiFi.setSleep(true);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  WiFi.softAPConfig(IPAddress(192,168,4,1),IPAddress(192,168,4,1),IPAddress(255,255,255,0));
  WiFi.softAP(AP_SSID,AP_PASS,6,false,2);
  // Fixed local device credentials requested for the staff APK.
  adminUsername="admin";
  adminPassword="79159746";
  devicePrefs.putString("admin_user",adminUsername);
  devicePrefs.putString("admin_pass",adminPassword);
  Serial.println("LOCAL DEVICE WI-FI READY");
  Serial.print("Wi-Fi name: ");Serial.println(AP_SSID);
  Serial.print("Wi-Fi password: ");Serial.println(AP_PASS);
  Serial.println("Open http://192.168.4.1");
  Serial.print("Device username: ");Serial.println(adminUsername);
  Serial.print("Device password: ");Serial.println(adminPassword);
  const char* headers[]={"X-Device-User","X-Device-Password"};server.collectHeaders(headers,2);
  server.on("/",HTTP_GET,[](){server.send_P(200,"text/html",PAGE);});
  server.on("/status",HTTP_GET,sendStatus);
  server.on("/sd-info",HTTP_GET,[](){
    if(!adminAllowed())return;
    if(!sdOK)ensureSD();
    String j="{\"ready\":"+String(sdOK?"true":"false")+
      ",\"file\":\"/attendance.jsonl\",\"bytes\":"+String((unsigned long)sdLastFileSize)+
      ",\"records_written\":"+String((unsigned long)sdSuccessfulRecords)+
      ",\"error\":\""+sdLastError+"\"}";
    server.sendHeader("Cache-Control","no-store");
    server.send(sdOK?200:503,"application/json",j);
  });
  server.on("/student-lookup",HTTP_GET,handleStudentLookup);
  server.on("/settings/secondary",HTTP_POST,[](){
    if(!adminAllowed()) return;
    secondaryFingerEnabled = server.arg("enabled") == "1";
    devicePrefs.putBool("secondary", secondaryFingerEnabled);
    server.send(200,"application/json",String("{\"ok\":true,\"enabled\":")+(secondaryFingerEnabled?"true":"false")+"}");
  });
  server.on("/enroll",HTTP_POST,[](){if(adminAllowed())doEnroll();});
  server.on("/scan",HTTP_POST,[](){if(adminAllowed())doScan();});
  server.on("/rapid/start",HTTP_POST,[](){if(adminAllowed())doRapidStart();});
  server.on("/rapid/stop",HTTP_POST,[](){if(adminAllowed())doRapidStop();});
  server.on("/logs",HTTP_GET,handleLogs);
  server.on("/attendance.jsonl",HTTP_GET,handleAttendanceFile);
  server.on("/api/attendance",HTTP_GET,handleAttendanceFile);
  server.on("/time",HTTP_POST,[](){if(!adminAllowed())return;uint32_t t=(uint32_t)server.arg("unix").toInt();if(!rtcOK||t<1760000000UL){server.send(400,"text/plain","RTC unavailable or invalid Unix time.");return;}rtc.adjust(DateTime(t));server.send(200,"application/json",R"json({"ok":true})json");});
  server.on("/logs.csv",HTTP_GET,[](){if(adminAllowed())handleCsv();});
  server.on("/logs/clear",HTTP_POST,[](){if(adminAllowed())clearLogs();});
  server.on("/delete",HTTP_POST,[](){if(adminAllowed())doDelete();});
  server.on("/delete-all",HTTP_POST,[](){if(adminAllowed())doDeleteAll();});
  server.on("/cancel",HTTP_POST,[](){if(adminAllowed())doCancel();});
  server.on("/beep",HTTP_POST,[](){if(adminAllowed())doBeep();});
  server.begin();
  Serial.println("Web console ready at http://192.168.4.1");
}
void loop() {
  server.handleClient();
  if(!sdOK && millis()-lastSDRetryAt>=5000UL) ensureSD();
  if (state == ST_ENROLL_ACTIVE || state == ST_IDENTIFY_ACTIVE || state == ST_CANCELING) processRx();
  processState();
  sensorHealthTask();
  updateSound();
  updateDeviceUI();
  yield();
}

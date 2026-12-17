/*
  RFID Yoklama Sistemi

  Deneme Modu: ENABLE_TEST_MODE=1 yönetici girişini atlar. Gerçek kullanımda
  ENABLE_TEST_MODE=0 yapın.
*/

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <LittleFS.h>
#include <SPI.h>
#include <MFRC522.h>
#include <ThreeWire.h>
#include <RtcDS1302.h>
#include <ESP32Servo.h>
#include <ArduinoJson.h>
#include <mbedtls/sha256.h>
#include <vector>
#include <algorithm>
// Arduino IDE, üretilen fonksiyon bildirimlerini include bloğundan sonra ekler.
struct Student;
struct RosterState;
struct EntryRequest;
struct GuestVisit;
#include "WebAssets.h"

// ----------------------- KULLANICI AYARLARI ----------------
const char* AP_SSID = "Yoklama Sistemi";
// İlk kurulumda ve yönetici hesabı silindikten sonra kullanılan varsayılanlar.
const IPAddress AP_IP(192, 168, 4, 1);
const IPAddress AP_MASK(255, 255, 255, 0);
const IPAddress AP_DHCP_START(192, 168, 4, 2);
static const unsigned long NETWORK_APPLY_DELAY_MS=3000UL;
String networkSsid=AP_SSID, networkPassword;
bool networkApplyPending=false, networkApplyFactoryReset=false;
unsigned long networkApplyScheduledAt=0;
String networkRollbackSsid,networkRollbackPassword,networkApplyError;
bool networkChangeReady=false;
unsigned long networkChangeReadyAt=0;
String networkChangeId,networkChangeSsid,networkChangePassword,networkChangeSession;


#define RFID_SS_PIN 15
#define RFID_SCK_PIN 14
#define RFID_MISO_PIN 12
#define RFID_MOSI_PIN 13
#define RFID_SERVO_PIN 16   // SG90 servo sinyal pini, GPIO16'ya bağlıdır.
#define BUZZER_PIN 4        // Sesli uyarılar sırasında kart üzerindeki flaş LED'ini de kontrol eder.
#define RTC_IO_PIN 3        // DS1302 DAT / U0RXD
#define RTC_CLK_PIN 0       // DS1302 CLK / önyükleme pini (RTC tarafında yalnızca giriş)
#define RTC_CE_PIN 2        // DS1302 RST/CE; güvenli önyükleme için GND'ye 10k pull-down direnci ekleyin
#define ENABLE_TEST_MODE 0 // Gerçek mod: yönetici kimlik doğrulaması etkindir.

#define BASIC_ABSENCE_LIMIT 5
#define MAX_GRACE_DAYS 30
#define WAIT_CARD_TIMEOUT_MS 60000UL
#define SESSION_TIMEOUT_MS 1800000UL

// ----------------------- DONANIMLAR ------------------------
WebServer server(80);
DNSServer dnsServer;
MFRC522 mfrc522(RFID_SS_PIN, 0xFF);
ThreeWire rtcWire(RTC_IO_PIN, RTC_CLK_PIN, RTC_CE_PIN); // IO, SCLK, CE
RtcDS1302<ThreeWire> rtc(rtcWire);
Servo gateServo;

// Servo bariyer konumları ve bloklamayan başlangıç konumuna dönüş zamanlayıcısı.
static const int SERVO_HOME_ANGLE = 90;
static const int SERVO_ENTRY_ANGLE = 180;
static const int SERVO_EXIT_ANGLE = 0;
static const unsigned long SERVO_HOLD_MS = 3000UL;
unsigned long servoActionStarted = 0;
bool servoReturnPending = false;

void moveServoForPassage(int angle) {
  gateServo.write(angle);
  servoActionStarted = millis();
  servoReturnPending = true;
}

void updateServoReturn() {
  if (servoReturnPending && (unsigned long)(millis() - servoActionStarted) >= SERVO_HOLD_MS) {
    gateServo.write(SERVO_HOME_ANGLE);
    servoReturnPending = false;
  }
}

// ----------------------- VERİ MODELİ -----------------------
struct Student {
  uint32_t id = 0;
  String name;
  String number;
  String uid;
  uint32_t absences = 0;
  uint8_t graceDays = 0;
  bool attendedToday = false;
  bool inside = false;
  String lastIn;
  String lastOut;
  String graceNote;
  String graceAt;
};

bool adminExists = false;
String adminTc, adminName, adminSurname, adminUsername, adminPasswordHash, adminUid;
String adminLastLogin, adminLastLogout;
uint32_t adminLoginCount = 0;
// Yönetici/öğretmenin şu anda sınıfta olup olmadığını takip eder.
// Elektrik kesintisinin sonraki giriş/çıkış işlemini sıfırlamaması için kalıcı saklanır.
bool adminInside = false;

// Geçmiş RTC doğrulaması kalıcı saklanır; güncel sağlık durumu ve yedek saat
// her açılışta yeniden belirlenir ve bu bayraktan asla varsayılmaz.
bool clockConfigured = false;
bool softwareClockReady = false;
uint32_t softwareClockSeconds = 0;
uint32_t softwareClockLastMillis = 0;
static const unsigned long RTC_POLL_INTERVAL_MS=1000UL;
static const uint8_t RTC_READ_ATTEMPTS=2;
static const uint8_t RTC_FAILURE_THRESHOLD=3;
static const unsigned long RTC_STALL_TIMEOUT_MS=5000UL;
static const uint32_t RTC_ALIGNMENT_TOLERANCE_SECONDS=2UL;
bool rtcMonitorPolled=false,rtcHealthy=false,rtcEverHealthy=false,rtcFaultConfirmed=false;
uint32_t rtcMonitorLastPollMs=0;
uint8_t rtcFailureCount=0;
bool rtcValidatedReady=false,rtcCandidateReady=false;
uint32_t rtcValidatedSeconds=0,rtcValidatedAtMs=0;
uint32_t rtcCandidateSeconds=0,rtcCandidateAtMs=0;
uint32_t rtcProgressSeconds=0,rtcLastProgressMs=0;
bool clockAnchorReady=false;
uint32_t clockAnchorSeconds=0,clockAnchorAtMs=0;
bool rtcStartupAttendanceCheckPending=false;
bool attendanceActive = false;
String attendanceDate = "";

String waitMode = ""; // setupAdmin (yönetici kurulumu), login (giriş), enroll (öğrenci kaydı)
unsigned long waitStarted = 0;
String pendingAdminUid = "";
String pendingStudentName = "";
String pendingStudentNumber = "";
bool enrollmentComplete = false;
String lastEvent = "Cihaz başlatıldı.";
String lastEventType = "";
uint32_t eventVersion = 1;
bool cardLoginReady = false;
unsigned long cardLoginReadyAt = 0;
bool resetPasswordReady = false;
unsigned long resetPasswordReadyAt = 0;
bool deleteAccountReady = false;
unsigned long deleteAccountReadyAt = 0;

String activeSessionId = "";
unsigned long lastAuthorizedActivity = 0;
String lastSeenUid = "";
unsigned long lastSeenUidAt = 0;
String readerVersion = "unknown";
bool readerReady = false;
uint32_t rfidCardReadCount = 0;
uint32_t rfidCardReadFailures = 0;
unsigned long rfidLastCardReadAt = 0;
unsigned long rfidLastInitAttemptAt = 0;
bool filesystemReady = false;
bool captiveNetworkConfigured = false;
bool captiveDnsReady = false;
static const uint32_t ACCESS_POINT_RETRY_INTERVAL_MS=5000UL;
bool accessPointRecoveryPending=false;
uint32_t accessPointLastAttemptMs=0;
bool databaseWritable=true;
bool saveDatabase();
void cancelCardActions();
bool catalogTargetValid(const String& kind,uint32_t id);
bool catalogTargetActive(const String& kind,uint32_t id);
void sendStorageError();
void clearNetworkProposal();
bool validNetworkSsid(const String& ssid);
bool validNetworkPassword(const String& password);
void scheduleNetworkApply(const String& previousSsid,const String& previousPassword,bool factoryReset=false);
bool applyAccessPointConfig(const String& ssid,const String& password);
void updateNetworkApply();
void retryAccessPointIfNeeded();
void resetRtcMonitor();
void updateRtcMonitor(bool force=false);

// ----------------------- YARDIMCI ARAÇLAR ------------------
bool validNetworkSsid(const String& ssid) {
  const size_t length=ssid.length();
  if(length<1 || length>32) return false;
  // SSID uzunluğu görünen karakter sayısına değil bayt sayısına göredir. Bozuk UTF-8 ve
  // kontrol karakterlerini reddederek kaydedilen adın güvenle gösterilmesini ve yeniden bağlanılmasını sağlar.
  const uint8_t* bytes=reinterpret_cast<const uint8_t*>(ssid.c_str());
  for(size_t i=0;i<length;) {
    uint8_t lead=bytes[i]; size_t count=0; uint32_t codePoint=0,minimum=0;
    if(lead<0x80) { if(lead<0x20 || lead==0x7F) return false; ++i; continue; }
    if(lead>=0xC2 && lead<=0xDF) { count=2; codePoint=lead&0x1F; minimum=0x80; }
    else if(lead>=0xE0 && lead<=0xEF) { count=3; codePoint=lead&0x0F; minimum=0x800; }
    else if(lead>=0xF0 && lead<=0xF4) { count=4; codePoint=lead&0x07; minimum=0x10000; }
    else return false;
    if(i+count>length) return false;
    for(size_t j=1;j<count;++j) { uint8_t part=bytes[i+j]; if((part&0xC0)!=0x80) return false; codePoint=(codePoint<<6)|(part&0x3F); }
    if(codePoint<minimum || codePoint>0x10FFFF || (codePoint>=0xD800 && codePoint<=0xDFFF) || (codePoint>=0x80 && codePoint<=0x9F)) return false;
    i+=count;
  }
  return true;
}
bool validNetworkPassword(const String& password) {
  if(password.length()<8 || password.length()>63) return false;
  for(size_t i=0;i<password.length();++i) { uint8_t c=(uint8_t)password[i]; if(c<0x20 || c>0x7E) return false; }
  return true;
}
void clearNetworkProposal() {
  networkChangeReady=false; networkChangeReadyAt=0; networkChangeId="";
  networkChangeSsid=""; networkChangePassword=""; networkChangeSession="";
}
void scheduleNetworkApply(const String& previousSsid,const String& previousPassword,bool factoryReset) {
  networkRollbackSsid=factoryReset?String(""):previousSsid;
  networkRollbackPassword=factoryReset?String(""):previousPassword;
  networkApplyFactoryReset=factoryReset; networkApplyError="";
  networkApplyScheduledAt=millis(); networkApplyPending=true;
}
String dateTimeText(const RtcDateTime& dt) {
  char b[24]; snprintf(b, sizeof(b), "%02u.%02u.%04u %02u:%02u:%02u", dt.Day(), dt.Month(), dt.Year(), dt.Hour(), dt.Minute(), dt.Second());
  return String(b);
}
String dateKey(const RtcDateTime& dt) {
  char b[12]; snprintf(b, sizeof(b), "%04u-%02u-%02u", dt.Year(), dt.Month(), dt.Day()); return String(b);
}
void updateSoftwareClock() {
  if(!softwareClockReady) return;
  // millis() taşmasında geçen süreyi korumak için tam saniyeleri düzenli olarak işler.
  uint32_t elapsed=(uint32_t)millis()-softwareClockLastMillis;
  uint32_t seconds=elapsed/1000UL;
  softwareClockSeconds+=seconds;
  softwareClockLastMillis+=seconds*1000UL;
}
uint32_t projectedClockSeconds() {
  return clockAnchorSeconds+((uint32_t)millis()-clockAnchorAtMs)/1000UL;
}
void advanceClockAnchor() {
  if(!clockAnchorReady) return;
  uint32_t seconds=((uint32_t)millis()-clockAnchorAtMs)/1000UL;
  clockAnchorSeconds+=seconds; clockAnchorAtMs+=seconds*1000UL;
}
void setClockAnchor(uint32_t seconds) {
  // Kaynak değişikliği hızı ayarlayabilir, ancak kayıtlı olayları geriye
  // alamaz. Açık telefon eşitlemesi bu referans noktasını ayrıca sıfırlar.
  if(clockAnchorReady) { uint32_t previous=projectedClockSeconds(); if(seconds<previous) seconds=previous; }
  clockAnchorReady=true; clockAnchorSeconds=seconds; clockAnchorAtMs=(uint32_t)millis();
}
void resetRtcMonitor() {
  rtcMonitorPolled=false; rtcMonitorLastPollMs=0; rtcFailureCount=0;
  rtcHealthy=false; rtcEverHealthy=false; rtcFaultConfirmed=false;
  rtcValidatedReady=false; rtcValidatedSeconds=0; rtcValidatedAtMs=0;
  rtcCandidateReady=false; rtcCandidateSeconds=0; rtcCandidateAtMs=0;
  rtcProgressSeconds=0; rtcLastProgressMs=0;
  clockAnchorReady=false; clockAnchorSeconds=0; clockAnchorAtMs=(uint32_t)millis();
  rtcStartupAttendanceCheckPending=false;
}
bool rtcSamplePlausible(const RtcDateTime& sample,bool running,uint32_t sampledAt) {
  if(!running || !sample.IsValid() || sample.Year()<2024 || sample.Year()>2099) return false;
  uint32_t seconds=sample.TotalSeconds();
  if(rtcValidatedReady) {
    uint32_t expected=rtcValidatedSeconds+(uint32_t)(sampledAt-rtcValidatedAtMs)/1000UL;
    int64_t difference=(int64_t)seconds-(int64_t)expected;
    if(seconds<rtcValidatedSeconds || difference<-(int64_t)RTC_ALIGNMENT_TOLERANCE_SECONDS || difference>(int64_t)RTC_ALIGNMENT_TOLERANCE_SECONDS) return false;
  } else if(softwareClockReady) {
    uint32_t expected=softwareClockSeconds+(uint32_t)(sampledAt-softwareClockLastMillis)/1000UL;
    int64_t difference=(int64_t)seconds-(int64_t)expected;
    if(difference<-(int64_t)RTC_ALIGNMENT_TOLERANCE_SECONDS || difference>(int64_t)RTC_ALIGNMENT_TOLERANCE_SECONDS) return false;
  }
  if(rtcProgressSeconds>0 && seconds<=rtcProgressSeconds && (uint32_t)(sampledAt-rtcLastProgressMs)>RTC_STALL_TIMEOUT_MS) return false;
  if(!rtcHealthy && rtcCandidateReady) {
    uint32_t elapsed=(uint32_t)(sampledAt-rtcCandidateAtMs)/1000UL;
    if(seconds<rtcCandidateSeconds || seconds-rtcCandidateSeconds>elapsed+2UL) return false;
  }
  return true;
}
void acceptRtcSample(uint32_t seconds,uint32_t sampledAt) {
  rtcHealthy=true; rtcEverHealthy=true; rtcFaultConfirmed=false; rtcFailureCount=0;
  // Tekrarlanan aynı okumalar güvenilir zaman çizelgesinin başlangıcını kaydırmamalıdır.
  // Aksi halde donmuş bir değer yeni okunmuş gibi görünür ve doğru kurtarmayı engeller.
  if(!rtcValidatedReady || seconds>rtcValidatedSeconds) { rtcValidatedSeconds=seconds; rtcValidatedAtMs=sampledAt; }
  rtcValidatedReady=true;
  rtcCandidateReady=false; clockConfigured=true;
  if(seconds>rtcProgressSeconds || !rtcMonitorPolled) { rtcProgressSeconds=seconds; rtcLastProgressMs=sampledAt; }
  setClockAnchor(seconds);
}
void updateRtcMonitor(bool force) {
  updateSoftwareClock(); advanceClockAnchor();
  uint32_t now=(uint32_t)millis();
  if(!force && rtcMonitorPolled && (uint32_t)(now-rtcMonitorLastPollMs)<RTC_POLL_INTERVAL_MS) return;
  rtcMonitorPolled=true; rtcMonitorLastPollMs=now;
  bool valid=false; uint32_t seconds=0,sampledAt=now;
  // Makuna'nın IsDateTimeValid() işlevi ek bir seri okuma yapar. Bu kesin
  // GetDateTime sonucunu, yoklama döngüsü başına yalnızca bir sınırlı denemeyle doğrulayın.
  for(uint8_t attempt=0;attempt<RTC_READ_ATTEMPTS;++attempt) {
    RtcDateTime sample=rtc.GetDateTime(); bool running=rtc.GetIsRunning(); sampledAt=(uint32_t)millis();
    if(rtcSamplePlausible(sample,running,sampledAt)) { seconds=sample.TotalSeconds(); valid=true; break; }
  }
  if(!valid) {
    rtcCandidateReady=false;
    if(rtcFailureCount<255) ++rtcFailureCount;
    if(rtcFailureCount>=RTC_FAILURE_THRESHOLD) {
      rtcHealthy=false; rtcFaultConfirmed=rtcEverHealthy;
      if(softwareClockReady) setClockAnchor(softwareClockSeconds);
    }
    return;
  }
  rtcFailureCount=0;
  if(rtcHealthy) { acceptRtcSample(seconds,sampledAt); return; }
  if(!rtcCandidateReady) {
    rtcCandidateReady=true; rtcCandidateSeconds=seconds; rtcCandidateAtMs=sampledAt;
    if(!rtcValidatedReady && !softwareClockReady && clockConfigured) {
      // Daha önce doğrulanmış bir RTC geçici koruma saati sağlayabilir, ancak
      // sonraki bir okuma ilerlediğini kanıtlayana kadar sağlıklı kabul edilmez.
      rtcValidatedReady=true; rtcValidatedSeconds=seconds; rtcValidatedAtMs=sampledAt; setClockAnchor(seconds);
    }
    if(seconds>rtcProgressSeconds || !rtcValidatedReady) { rtcProgressSeconds=seconds; rtcLastProgressMs=sampledAt; }
    return;
  }
  if(seconds>rtcProgressSeconds) { rtcProgressSeconds=seconds; rtcLastProgressMs=sampledAt; }
  if((uint32_t)(sampledAt-rtcCandidateAtMs)>=RTC_POLL_INTERVAL_MS && seconds>rtcCandidateSeconds) acceptRtcSample(seconds,sampledAt);
}
String clockSourceText() {
  if(rtcHealthy && rtcValidatedReady && clockAnchorReady) return "rtc";
  if(softwareClockReady && clockAnchorReady) return "phone";
  if(rtcValidatedReady && clockAnchorReady) return "holdover";
  return "unset";
}
String clockHealthText() {
  if(rtcHealthy) return "healthy";
  if(rtcFaultConfirmed) return "fault";
  if(rtcCandidateReady || (rtcMonitorPolled && rtcFailureCount<RTC_FAILURE_THRESHOLD)) return "checking";
  return "unverified";
}
bool hasUsableClock() { return clockAnchorReady && clockSourceText()!="unset"; }
String clockWarningText() {
  String source=clockSourceText(),health=clockHealthText();
  if(source=="rtc") return "";
  if(health=="checking") {
    if(source=="holdover") return "DS1302 saati kontrol ediliyor; son RTC kaydı geçici olarak kullanılıyor.";
    if(source=="phone") return "DS1302 saati kontrol ediliyor; telefon saati geçici olarak kullanılıyor.";
    return "DS1302 saati kontrol ediliyor. Gerekirse Profil bölümünden telefon saatini aktarın.";
  }
  if(source=="phone") return health=="fault"?"DS1302 saati art arda kontrollerde doğrulanamadı; telefon saati geçici olarak kullanılıyor. Cihaz yeniden başlatılırsa telefon saatini yeniden aktarın.":"DS1302 saati henüz doğrulanmadı; telefon saati geçici olarak kullanılıyor. Cihaz yeniden başlatılırsa telefon saatini yeniden aktarın.";
  if(source=="holdover") return health=="fault"?"DS1302 saati art arda kontrollerde doğrulanamadı; son doğrulanan RTC kaydıyla cihaz saati ilerletiliyor. Profil bölümünden telefon saatini aktarabilirsiniz.":"DS1302 saati henüz doğrulanmadı; son RTC kaydıyla cihaz saati geçici olarak ilerletiliyor.";
  return "Saat henüz doğrulanmadı. Ders başlatmadan önce Profil bölümünden telefon saatini aktarın.";
}
RtcDateTime currentDateTime() { return RtcDateTime(clockAnchorReady?projectedClockSeconds():0); }
String nowText() {
  if(!hasUsableClock()) return String("Saat ayarlanmamış");
  return dateTimeText(currentDateTime());
}
String todayKey() { return hasUsableClock()?dateKey(currentDateTime()):String(""); }
String uidText() {
  String s;
  for (byte i = 0; i < mfrc522.uid.size; i++) { if (mfrc522.uid.uidByte[i] < 0x10) s += '0'; s += String(mfrc522.uid.uidByte[i], HEX); }
  s.toUpperCase(); return s;
}
String sha256Hex(const String& input) {
  uint8_t digest[32]; mbedtls_sha256(reinterpret_cast<const unsigned char*>(input.c_str()), input.length(), digest, 0);
  static const char hex[] = "0123456789abcdef"; String out; out.reserve(64);
  for (uint8_t b : digest) { out += hex[b >> 4]; out += hex[b & 0x0F]; } return out;
}
String htmlEscape(const String& s) {
  String o; o.reserve(s.length()+8);
  for (size_t i=0;i<s.length();++i) { char c=s[i]; if(c=='&')o+="&amp;";else if(c=='<')o+="&lt;";else if(c=='>')o+="&gt;";else if(c=='\"')o+="&quot;";else if(c=='\'')o+="&#39;";else o+=c; }
  return o;
}
void setEvent(const String& text, const String& type="") { lastEvent=text; lastEventType=type; eventVersion++; }
void buzzerPulse(uint16_t ms) { digitalWrite(BUZZER_PIN, HIGH); delay(ms); digitalWrite(BUZZER_PIN, LOW); }
void beepEntry() { buzzerPulse(180); }
void beepExit() { buzzerPulse(80); delay(70); buzzerPulse(80); }
void beepUnknown() { for (uint8_t i=0;i<3;i++){buzzerPulse(55);delay(55);} }
void beepFailed() { buzzerPulse(420); }
void beepEntryRequest() { buzzerPulse(60); delay(100); buzzerPulse(180); }
// Arduino IDE'nin Student ile otomatik prototip sıralama sorunlarını önlemek için makro kullanılmıştır.
#define isFailed(s) ((s).absences >= (BASIC_ABSENCE_LIMIT + (s).graceDays))
#define studentStatus(s) (isFailed(s) ? String("Kaldı") : ((s).inside ? String("Var") : String("Yok")))
void sendJson(int code, JsonDocument& doc) {
  String out; out.reserve(measureJson(doc)+1); serializeJson(doc,out); server.sendHeader("Cache-Control","no-store"); server.send(code,"application/json; charset=utf-8",out);
}
void sendError(const String& message, int code=400) { StaticJsonDocument<256> d; d["ok"]=false; d["message"]=message; sendJson(code,d); }
bool readJson(DynamicJsonDocument& doc) { if(!server.hasArg("plain")) return false; DeserializationError e=deserializeJson(doc,server.arg("plain")); return !e; }
String cookieValue(const String& key) {
  String c=server.header("Cookie"); String needle=key+"="; int p=c.indexOf(needle); if(p<0)return ""; p+=needle.length(); int e=c.indexOf(';',p); if(e<0)e=c.length(); return c.substring(p,e);
}
void newSession() { cancelCardActions(); activeSessionId=String((uint32_t)ESP.getEfuseMac(),HEX)+String(random(0x7FFFFFFF),HEX)+String(random(0x7FFFFFFF),HEX); activeSessionId.toUpperCase(); lastAuthorizedActivity=millis(); }
bool isAuthorized(bool touchActivity=true) {
#if ENABLE_TEST_MODE
  (void)touchActivity;
  return true; // Yalnızca yerel test içindir; gerçek kullanım için ENABLE_TEST_MODE'u kapatın.
#else
  if(activeSessionId.length()<8) return false;
  if(millis()-lastAuthorizedActivity>SESSION_TIMEOUT_MS) { activeSessionId=""; cancelCardActions(); adminLastLogout=nowText(); saveDatabase(); return false; }
  if(cookieValue("SID") != activeSessionId) return false;
  if(touchActivity) lastAuthorizedActivity=millis(); return true;
#endif
}
bool requireAuth() { if(!filesystemReady || !databaseWritable){sendError("Kayıt belleği kullanılamıyor; mevcut dosyalar korundu.",503);return false;} if(isAuthorized()) return true; sendError("Oturum sona erdi. Lütfen tekrar giriş yapın.",401); return false; }
void setSessionCookie() { server.sendHeader("Set-Cookie","SID="+activeSessionId+"; Path=/; HttpOnly; SameSite=Strict"); }
void clearSessionCookie() { server.sendHeader("Set-Cookie","SID=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict"); }

// ----------------------- RTC / KALICI DEPOLAMA -------------
uint32_t rtcSecondsFrom2000(int y, int mo, int d, int h, int mi, int se) {
  uint32_t days = 0;
  for (int yy = 2000; yy < y; ++yy) {
    bool leap = ((yy % 4 == 0) && (yy % 100 != 0)) || (yy % 400 == 0);
    days += leap ? 366U : 365U;
  }
  static const uint8_t monthDays[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
  for (int mm = 1; mm < mo; ++mm) {
    days += monthDays[mm - 1];
    if (mm == 2 && (((y % 4 == 0) && (y % 100 != 0)) || (y % 400 == 0))) days++;
  }
  days += (uint32_t)(d - 1);
  return days * 86400UL + (uint32_t)h * 3600UL + (uint32_t)mi * 60UL + (uint32_t)se;
}

bool setRtcFromJson(JsonObject now) {
  int y=now["year"]|0, mo=now["month"]|0, d=now["day"]|0, h=now["hour"]|0, mi=now["minute"]|0, se=now["second"]|0;
  if(y<2024||y>2099||mo<1||mo>12||d<1||d>31||h<0||h>23||mi<0||mi>59||se<0||se>59) return false;
  // Seçilen ay için gün sayısını doğrular (artık yıllar dahil).
  static const uint8_t mdays[12] = {31,28,31,30,31,30,31,31,30,31,30,31};
  int maxDay = mdays[mo-1];
  bool leap = ((y%4==0)&&(y%100!=0)) || (y%400==0);
  if (mo==2 && leap) maxDay=29;
  if (d>maxDay) return false;

  RtcDateTime requested(y,mo,d,h,mi,se);
  // RTC olmasa bile doğrulanmış bir telefon tarihi bu açılış için yeterlidir.
  resetRtcMonitor(); clockConfigured=false;
  softwareClockSeconds=requested.TotalSeconds();
  softwareClockLastMillis=(uint32_t)millis();
  softwareClockReady=true;
  setClockAnchor(softwareClockSeconds);
  rtc.SetIsWriteProtected(false);
  // Seri yazma, ek bir saniye yazmacı okuma/değiştirme/yazma işlemine gerek kalmadan
  // saniye CH bitini temizler. Donanım yazmaları yalnızca açık telefon eşitlemesinde yapılır.
  rtc.SetDateTime(requested);
  delay(25);

  // Kontrollü bir yazma işlemi istenen değerle hemen doğrulanabilir;
  // pasif açılış/kurtarma ise ilerleyen okumalar gerektirir.
  for(uint8_t attempt=0;attempt<RTC_READ_ATTEMPTS;++attempt) {
    RtcDateTime actual=rtc.GetDateTime(); bool running=rtc.GetIsRunning(); uint32_t sampledAt=(uint32_t)millis();
    if(rtcSamplePlausible(actual,running,sampledAt)) {
      rtcProgressSeconds=actual.TotalSeconds(); rtcLastProgressMs=sampledAt;
      acceptRtcSample(actual.TotalSeconds(),sampledAt); break;
    }
  }
  rtcMonitorPolled=true; rtcMonitorLastPollMs=(uint32_t)millis();
  if(!rtcHealthy) rtcFailureCount=1;
  return true;
}
// Her dersin akışlı (streamed) bir öğrenci listesi vardır. RAM'de yalnızca bir öğrenci ve bir sonuç sayfası
// tutulur; bu nedenle öğrenci sayısı bir diziyle değil flash bellekle sınırlıdır.
struct ClassRoom { uint32_t id; String name; };
struct Lesson { uint32_t id; uint32_t classId; String name; };
struct RosterState { bool active=false; String date,runId; uint32_t nextId=1; };
struct EntryRequest {
  String id,uid,name,number,reason,runId,ownerUid;
  uint32_t classId=0,lessonId=0,sourceClassId=0,sourceLessonId=0,sourceStudentId=0,createdAt=0;
};
struct GuestVisit { Student student; uint32_t sourceClassId=0,sourceLessonId=0; };
static const uint32_t ENTRY_REQUEST_TIMEOUT_MS=120000UL;
static const size_t MAX_PENDING_ENTRY_REQUESTS=12;
std::vector<EntryRequest> pendingEntryRequests;
String attendanceRunId;
uint32_t entryRequestSequence=0;
std::vector<ClassRoom> classRooms;
std::vector<Lesson> lessons;
uint32_t selectedClassId=0, selectedLessonId=0;
uint32_t nextClassId=1, nextLessonId=1, pendingLessonId=0;
bool catalogDeleteReady=false;
unsigned long catalogDeleteReadyAt=0;
String catalogDeleteKind, catalogDeleteSession;
uint32_t catalogDeleteId=0;
String adminLastRoomEntry,adminLastRoomExit;
String lastStorageError;
void clearEntryRequests();
void updateEntryRequests();
bool openGuestVisits(File& f,bool& current);
bool findGuestVisit(const String& uid,GuestVisit& visit,bool& found);
bool writeGuestVisit(const GuestVisit& visit);

// Açık bildirimler, Arduino'nun ürettiği prototiplerin bu uygulamaya özgü
// struct yapılarının tanımlanma sırasından bağımsız olmasını sağlar.
bool saveDatabase();
bool readRosterHeader(File& f, RosterState& state);
bool openRoster(uint32_t id, File& f, RosterState& state);
bool readStudentRecord(File& f, Student& s, bool& atEnd);
void studentFromJson(JsonObjectConst j, Student& s);
void studentToJson(JsonObject j, const Student& s, bool publicFields=false);
bool writeStudentRecord(File& f, const Student& s);
bool writeRosterHeader(File& f, const RosterState& state);
bool createRoster(uint32_t id, bool active=false, const String& date="");
bool rewriteRoster(uint32_t lessonId, const String& operation, Student* change=nullptr, uint32_t* absentCount=nullptr);
bool findStudentRecord(uint32_t lessonId, const String& field, const String& value, Student& result, bool& found);
bool closeAttendanceInternal(bool countAbsences);
bool matchesStudent(const Student& s,const String& query);
bool catalogTargetValid(const String& kind,uint32_t id);
bool catalogTargetActive(const String& kind,uint32_t id);

int classIndex(uint32_t id) { for(size_t i=0;i<classRooms.size();++i) if(classRooms[i].id==id) return (int)i; return -1; }
int lessonIndex(uint32_t id) { for(size_t i=0;i<lessons.size();++i) if(lessons[i].id==id) return (int)i; return -1; }
bool validContext(uint32_t classId,uint32_t lessonId) { int i=lessonIndex(lessonId); return classIndex(classId)>=0 && i>=0 && lessons[i].classId==classId; }
String rosterPath(uint32_t id) { return "/lesson_"+String(id)+".jsonl"; }
bool storageFailure(const String& message) { lastStorageError=message; setEvent(message,"red"); return false; }
void clearCatalogProof() { catalogDeleteReady=false; catalogDeleteReadyAt=0; catalogDeleteKind=""; catalogDeleteId=0; catalogDeleteSession=""; }
void cancelCardActions() {
  waitMode=""; pendingLessonId=0; cardLoginReady=false;
  resetPasswordReady=false; deleteAccountReady=false; clearCatalogProof(); clearNetworkProposal();
}

bool recoverFile(const String& path) {
  if(!LittleFS.exists(path) && LittleFS.exists(path+".bak")) return LittleFS.rename(path+".bak",path);
  return true;
}
bool commitFile(const String& path,const String& temporary) {
  String backup=path+".bak";
  if(LittleFS.exists(backup) && !LittleFS.remove(backup)) return storageFailure("Önceki yedek dosyası temizlenemedi; kayıt değiştirilmedi.");
  bool hadCurrent=LittleFS.exists(path);
  if(hadCurrent && !LittleFS.rename(path,backup)) { LittleFS.remove(temporary); return storageFailure("Önceki kayıt yedeklenemedi; kayıt değiştirilmedi."); }
  if(!LittleFS.rename(temporary,path)) {
    if(hadCurrent) LittleFS.rename(backup,path);
    return storageFailure("Yeni kayıt tamamlanamadı; önceki kayıt korundu.");
  }
  // Bir sonraki başarılı yeniden yazma işlemine kadar önceki eksiksiz kopya saklanır.
  return true;
}
bool writeJsonLine(File& f,JsonDocument& d) {
  if(d.overflowed()) return false;
  size_t expected=measureJson(d);
  return serializeJson(d,f)==expected && f.write('\n')==1;
}
void studentFromJson(JsonObjectConst j, Student& s) {
  s.id=j["id"]|0UL; s.name=j["name"]|""; s.number=j["number"]|""; s.uid=j["uid"]|"";
  s.absences=j["absences"]|0UL; s.graceDays=j["graceDays"]|0;
  s.attendedToday=j["attendedToday"]|false; s.inside=j["inside"]|false;
  s.lastIn=j["lastIn"]|""; s.lastOut=j["lastOut"]|""; s.graceNote=j["graceNote"]|""; s.graceAt=j["graceAt"]|"";
}
void studentToJson(JsonObject j,const Student& s,bool publicFields) {
  j["id"]=s.id; j["name"]=s.name; j["number"]=s.number; j["uid"]=s.uid;
  j["absences"]=s.absences; j["graceDays"]=s.graceDays; j["attendedToday"]=s.attendedToday; j["inside"]=s.inside;
  j["lastIn"]=s.lastIn; j["lastOut"]=s.lastOut; j["graceNote"]=s.graceNote; j["graceAt"]=s.graceAt;
  if(publicFields) { j["limit"]=BASIC_ABSENCE_LIMIT+s.graceDays; j["failed"]=isFailed(s); j["status"]=studentStatus(s); }
}
bool readStudentRecord(File& f,Student& s,bool& atEnd) {
  while(f.available() && f.peek()<=' ') f.read();
  atEnd=!f.available(); if(atEnd) return true;
  DynamicJsonDocument d(2048);
  if(deserializeJson(d,f) || d.overflowed()) return storageFailure("Öğrenci dosyası okunamadı; mevcut kayıt korundu.");
  JsonObjectConst j=d.as<JsonObjectConst>();
  if(!j["id"].is<uint32_t>() || !j["name"].is<const char*>() || !j["number"].is<const char*>() || !j["uid"].is<const char*>()) return storageFailure("Öğrenci kaydı geçersiz; dosya korundu.");
  studentFromJson(j,s); if(!s.id) return storageFailure("Öğrenci kimliği geçersiz; dosya korundu."); return true;
}
bool writeStudentRecord(File& f,const Student& s) {
  DynamicJsonDocument d(2048); studentToJson(d.to<JsonObject>(),s); return writeJsonLine(f,d);
}
bool readRosterHeader(File& f,RosterState& state) {
  DynamicJsonDocument d(512);
  if(deserializeJson(d,f) || String(d["type"]|"")!="roster" || !d["nextId"].is<uint32_t>()) return storageFailure("Ders dosyası okunamadı; dosya korundu.");
  state.active=d["active"]|false; state.date=d["date"]|""; state.runId=d["runId"]|""; state.nextId=d["nextId"]|1UL; return true;
}
bool writeRosterHeader(File& f,const RosterState& state) {
  DynamicJsonDocument d(512); d["type"]="roster"; d["schema"]=1; d["active"]=state.active; d["date"]=state.date; d["runId"]=state.runId; d["nextId"]=state.nextId; return writeJsonLine(f,d);
}
bool createRoster(uint32_t id,bool active,const String& date) {
  if(!filesystemReady || !databaseWritable) return storageFailure("Kayıt belleği kullanılamıyor.");
  String path=rosterPath(id), temporary=path+".tmp";
  if(!recoverFile(path) || LittleFS.exists(path)) return storageFailure("Ders dosyası zaten mevcut veya kurtarılamadı.");
  File f=LittleFS.open(temporary,"w"); if(!f) return storageFailure("Ders dosyası açılamadı; boş alanı kontrol edin.");
  RosterState state; state.active=active; state.date=date;
  bool ok=writeRosterHeader(f,state); f.flush(); f.close();
  if(!ok) { LittleFS.remove(temporary); return storageFailure("Ders dosyası yazılamadı; boş alanı kontrol edin."); }
  return commitFile(path,temporary);
}
bool openRoster(uint32_t id,File& f,RosterState& state) {
  if(!filesystemReady || !databaseWritable || !id) return storageFailure("Önce bir ders seçin veya kayıt belleğini kontrol edin.");
  String path=rosterPath(id); if(!recoverFile(path)) return storageFailure("Ders dosyası kurtarılamadı.");
  f=LittleFS.open(path,"r"); if(!f) return storageFailure("Dersin öğrenci dosyası açılamadı; kayıtlar değiştirilmedi.");
  if(!readRosterHeader(f,state)) { f.close(); return false; } return true;
}
bool loadSelectedRosterState() {
  attendanceActive=false; attendanceDate=""; attendanceRunId="";
  if(!selectedLessonId) return true;
  File f; RosterState state; if(!openRoster(selectedLessonId,f,state)) return false;
  f.close(); attendanceActive=state.active; attendanceDate=state.date;
  attendanceRunId=state.runId.length()?state.runId:String("legacy-")+String(selectedLessonId)+"-"+state.date;
  return true;
}
bool findStudentRecord(uint32_t lessonId,const String& field,const String& value,Student& result,bool& found) {
  found=false; File f; RosterState state; if(!openRoster(lessonId,f,state)) return false;
  bool atEnd=false; Student s;
  while(true) {
    if(!readStudentRecord(f,s,atEnd)) { f.close(); return false; } if(atEnd) break;
    bool match=(field=="uid"?s.uid==value:field=="number"?s.number==value:String(s.id)==value);
    if(match) { result=s; found=true; break; } yield();
  }
  f.close(); return true;
}
bool rewriteRoster(uint32_t lessonId,const String& operation,Student* change,uint32_t* absentCount) {
  File source; RosterState state; if(!openRoster(lessonId,source,state)) return false;
  if(operation=="start") {
    state.active=true; state.date=todayKey();
    state.runId=String((uint32_t)random(0x7FFFFFFF),HEX)+"-"+String((uint32_t)random(0x7FFFFFFF),HEX)+"-"+String((uint32_t)millis(),HEX);
  }
  if(operation=="end" || operation=="close") state.active=false;
  if(operation=="append") {
    if(!change || !state.nextId || state.nextId==UINT32_MAX) { source.close(); return storageFailure("Öğrenci kimliği üretilemedi."); }
    change->id=state.nextId++;
  }
  String path=rosterPath(lessonId), temporary=path+".tmp";
  File destination=LittleFS.open(temporary,"w");
  if(!destination) { source.close(); return storageFailure("Öğrenci kaydı yazılamadı; boş alanı kontrol edin."); }
  bool ok=writeRosterHeader(destination,state), atEnd=false, found=false;
  uint32_t absent=0; Student s;
  while(ok) {
    if(!readStudentRecord(source,s,atEnd)) { ok=false; break; } if(atEnd) break;
    if(operation=="start") { s.attendedToday=false; s.inside=false; }
    if(operation=="end" || operation=="close") {
      // Aşağıdaki sınıf durumunu temizlemeden önce ders sonundaki mevcut durumu kullan.
      if(operation=="end" && !s.inside) { if(s.absences<UINT32_MAX) ++s.absences; ++absent; }
      s.inside=false;
    }
    if(change && s.id==change->id && (operation=="update" || operation=="delete")) { found=true; if(operation=="delete") continue; s=*change; }
    ok=writeStudentRecord(destination,s); yield();
  }
  if(ok && operation=="append") ok=writeStudentRecord(destination,*change);
  if((operation=="update" || operation=="delete") && !found) ok=false;
  destination.flush(); destination.close(); source.close();
  if(!ok) { LittleFS.remove(temporary); return storageFailure("Öğrenci değişikliği kaydedilemedi; önceki liste korundu."); }
  if(!commitFile(path,temporary)) return false;
  if(absentCount) *absentCount=absent;
  if(lessonId==selectedLessonId) {
    attendanceActive=state.active; attendanceDate=state.date;
    attendanceRunId=state.runId.length()?state.runId:String("legacy-")+String(lessonId)+"-"+state.date;
  }
  return true;
}

// Onaylı misafirlerin kayıt listesinden ayrı, oturuma bağlı ve akışlı bir dosyası vardır.
String guestVisitsPath(uint32_t lessonId) { return "/visitors_"+String(lessonId)+".jsonl"; }
bool readGuestRecord(File& f,GuestVisit& visit,bool& atEnd) {
  while(f.available() && f.peek()<=' ') f.read();
  atEnd=!f.available(); if(atEnd) return true;
  DynamicJsonDocument d(2048);
  if(deserializeJson(d,f) || d.overflowed()) return storageFailure("Misafir kaydı okunamadı; kayıtlar korundu.");
  JsonObjectConst j=d.as<JsonObjectConst>();
  if(!j["id"].is<uint32_t>() || !j["uid"].is<const char*>() || !j["name"].is<const char*>() ||
     !j["number"].is<const char*>() || !j["sourceClassId"].is<uint32_t>() || !j["sourceLessonId"].is<uint32_t>())
    return storageFailure("Misafir kaydı geçersiz; kayıtlar korundu.");
  studentFromJson(j,visit.student);
  visit.sourceClassId=j["sourceClassId"]|0UL; visit.sourceLessonId=j["sourceLessonId"]|0UL;
  return visit.student.id && visit.student.uid.length() && visit.sourceClassId && visit.sourceLessonId ? true : storageFailure("Misafir kimliği geçersiz.");
}
bool writeGuestRecord(File& f,const GuestVisit& visit) {
  DynamicJsonDocument d(2048); JsonObject j=d.to<JsonObject>(); studentToJson(j,visit.student);
  j["sourceClassId"]=visit.sourceClassId; j["sourceLessonId"]=visit.sourceLessonId;
  return writeJsonLine(f,d);
}
bool openGuestVisits(File& f,bool& current) {
  current=false;
  if(!selectedLessonId || !attendanceRunId.length()) return true;
  if(!filesystemReady || !databaseWritable) return storageFailure("Misafir kayıt belleği kullanılamıyor.");
  String path=guestVisitsPath(selectedLessonId);
  if(!recoverFile(path)) return storageFailure("Misafir kaydı kurtarılamadı.");
  if(!LittleFS.exists(path)) return true;
  f=LittleFS.open(path,"r"); if(!f) return storageFailure("Misafir dosyası açılamadı.");
  RosterState state; if(!readRosterHeader(f,state)) { f.close(); return false; }
  current=state.runId==attendanceRunId;
  if(!current) f.close();
  return true;
}
bool findGuestVisit(const String& uid,GuestVisit& visit,bool& found) {
  found=false; File f; bool current=false;
  if(!openGuestVisits(f,current)) return false;
  if(!current) return true;
  bool atEnd=false;
  while(true) {
    if(!readGuestRecord(f,visit,atEnd)) { f.close(); return false; }
    if(atEnd) break;
    if(visit.student.uid==uid) { found=true; break; }
    yield();
  }
  f.close(); return true;
}
bool writeGuestVisit(const GuestVisit& visit) {
  File source; bool current=false;
  if(!openGuestVisits(source,current)) return false;
  if(!selectedLessonId || !attendanceRunId.length()) return storageFailure("Misafir için ders seçilmedi.");
  String path=guestVisitsPath(selectedLessonId),temporary=path+".tmp";
  File destination=LittleFS.open(temporary,"w");
  if(!destination) { source.close(); return storageFailure("Misafir kaydı yazılamadı."); }
  RosterState state; state.runId=attendanceRunId; state.date=attendanceDate;
  bool ok=writeRosterHeader(destination,state),found=false,atEnd=false;
  while(ok && current) {
    GuestVisit existing;
    if(!readGuestRecord(source,existing,atEnd)) { ok=false; break; }
    if(atEnd) break;
    if(existing.student.uid==visit.student.uid) {
      if(found) { ok=false; break; }
      ok=writeGuestRecord(destination,visit); found=true;
    } else ok=writeGuestRecord(destination,existing);
    yield();
  }
  if(ok && !found) ok=writeGuestRecord(destination,visit);
  destination.flush(); destination.close(); source.close();
  if(!ok) { LittleFS.remove(temporary); return storageFailure("Misafir kaydı tamamlanamadı; önceki kayıt korundu."); }
  return commitFile(path,temporary);
}
void clearEntryRequests() { pendingEntryRequests.clear(); }
void removeEntryRequestsForUid(const String& uid) {
  pendingEntryRequests.erase(std::remove_if(pendingEntryRequests.begin(),pendingEntryRequests.end(),
    [&](const EntryRequest& request) { return request.uid==uid; }),pendingEntryRequests.end());
}
void updateEntryRequests() {
  uint32_t now=(uint32_t)millis();
  pendingEntryRequests.erase(std::remove_if(pendingEntryRequests.begin(),pendingEntryRequests.end(),
    [&](const EntryRequest& request) {
      return !attendanceActive || !adminExists || request.ownerUid!=adminUid ||
        !validContext(request.classId,request.lessonId) || !validContext(request.sourceClassId,request.sourceLessonId) ||
        request.classId!=selectedClassId || request.lessonId!=selectedLessonId || request.runId!=attendanceRunId ||
        (uint32_t)(now-request.createdAt)>=ENTRY_REQUEST_TIMEOUT_MS;
    }),pendingEntryRequests.end());
}
void rejectEntryRequestTone(const String& reason) { if(reason=="failed") beepFailed(); else beepUnknown(); }
bool findKnownStudent(const String& uid,Student& student,uint32_t& sourceClass,uint32_t& sourceLesson,bool& found) {
  found=false;
  for(const auto& lesson:lessons) {
    if(lesson.id==selectedLessonId) continue;
    if(!findStudentRecord(lesson.id,"uid",uid,student,found)) return false;
    if(found) { sourceClass=lesson.classId; sourceLesson=lesson.id; return true; }
    yield();
  }
  return true;
}
void requestStudentEntry(const Student& student,const String& reason,uint32_t sourceClass,uint32_t sourceLesson) {
  updateEntryRequests();
  for(const auto& request:pendingEntryRequests) if(request.uid==student.uid) return;
  if(pendingEntryRequests.size()>=MAX_PENDING_ENTRY_REQUESTS) {
    setEvent("Bekleyen giriş istekleri dolu. Öğretmen kararından sonra kartı yeniden okutun.","amber");
    rejectEntryRequestTone(reason); return;
  }
  EntryRequest request;
  request.id=String((uint32_t)random(0x7FFFFFFF),HEX)+"-"+String((uint32_t)random(0x7FFFFFFF),HEX)+"-"+String(++entryRequestSequence,HEX);
  request.uid=student.uid; request.name=student.name; request.number=student.number; request.reason=reason;
  request.runId=attendanceRunId; request.ownerUid=adminUid; request.classId=selectedClassId; request.lessonId=selectedLessonId;
  request.sourceClassId=sourceClass; request.sourceLessonId=sourceLesson; request.sourceStudentId=student.id; request.createdAt=(uint32_t)millis();
  pendingEntryRequests.push_back(request);
  setEvent(student.name+": öğretmene giriş onayı isteği gönderildi.","amber"); beepEntryRequest();
}
String entryClassName(uint32_t id) { int i=classIndex(id); return i>=0?classRooms[i].name:String("Silinmiş sınıf"); }
String entryLessonName(uint32_t id) { int i=lessonIndex(id); return i>=0?lessons[i].name:String("Silinmiş ders"); }
void addEntryRequestsStatus(JsonDocument& d) {
  JsonArray requests=d.createNestedArray("entryRequests");
  for(const auto& request:pendingEntryRequests) {
    JsonObject j=requests.createNestedObject();
    j["id"]=request.id; j["uid"]=request.uid; j["name"]=request.name; j["number"]=request.number; j["reason"]=request.reason;
    j["classId"]=request.classId; j["lessonId"]=request.lessonId; j["className"]=entryClassName(request.classId); j["lessonName"]=entryLessonName(request.lessonId);
    j["sourceClassId"]=request.sourceClassId; j["sourceLessonId"]=request.sourceLessonId;
    j["sourceClassName"]=entryClassName(request.sourceClassId); j["sourceLessonName"]=entryLessonName(request.sourceLessonId);
    uint32_t elapsed=(uint32_t)((uint32_t)millis()-request.createdAt);
    j["remainingMs"]=elapsed<ENTRY_REQUEST_TIMEOUT_MS?ENTRY_REQUEST_TIMEOUT_MS-elapsed:0;
  }
}

size_t metadataCapacity() {
  size_t size=4608;
  for(const auto& c:classRooms) size+=JSON_OBJECT_SIZE(2)+c.name.length()+80;
  for(const auto& l:lessons) size+=JSON_OBJECT_SIZE(3)+l.name.length()+100;
  return size+JSON_ARRAY_SIZE(classRooms.size())+JSON_ARRAY_SIZE(lessons.size());
}
bool saveDatabase() {
  if(!filesystemReady || !databaseWritable) return storageFailure("Veri tabanı yazılamıyor; kayıtlar değiştirilmedi.");
  DynamicJsonDocument doc(metadataCapacity()); doc["schema"]=2;
  JsonObject a=doc.createNestedObject("admin"); a["exists"]=adminExists; a["tc"]=adminTc; a["name"]=adminName; a["surname"]=adminSurname; a["username"]=adminUsername; a["passwordHash"]=adminPasswordHash; a["uid"]=adminUid; a["lastLogin"]=adminLastLogin; a["lastLogout"]=adminLastLogout; a["lastRoomEntry"]=adminLastRoomEntry; a["lastRoomExit"]=adminLastRoomExit; a["loginCount"]=adminLoginCount;
  JsonObject network=doc.createNestedObject("network"); network["ssid"]=networkSsid; network["password"]=networkPassword; network["defaultsVersion"]=2;
  doc["clockConfigured"]=clockConfigured; doc["adminInside"]=adminInside;
  doc["selectedClassId"]=selectedClassId; doc["selectedLessonId"]=selectedLessonId; doc["nextClassId"]=nextClassId; doc["nextLessonId"]=nextLessonId;
  JsonArray classes=doc.createNestedArray("classes"); for(const auto& c:classRooms) { JsonObject j=classes.createNestedObject(); j["id"]=c.id; j["name"]=c.name; }
  JsonArray ls=doc.createNestedArray("lessons"); for(const auto& l:lessons) { JsonObject j=ls.createNestedObject(); j["id"]=l.id; j["classId"]=l.classId; j["name"]=l.name; }
  if(doc.overflowed()) return storageFailure("Katalog için yeterli bellek yok; kayıtlar korunuyor.");
  File f=LittleFS.open("/db.tmp","w"); if(!f) return storageFailure("Veri tabanı geçici dosyası açılamadı.");
  size_t expected=measureJson(doc), written=serializeJson(doc,f); f.flush(); f.close();
  if(written!=expected) { LittleFS.remove("/db.tmp"); return storageFailure("Veri tabanı yazılamadı; önceki kayıt korundu."); }
  return commitFile("/db.json","/db.tmp");
}
bool preserveLegacyDatabase() {
  if(LittleFS.exists("/db.legacy.json")) return true;
  File source=LittleFS.open("/db.json","r"), target=LittleFS.open("/db.legacy.tmp","w");
  if(!source || !target) { source.close(); target.close(); return false; }
  uint8_t buffer[256]; bool ok=true;
  while(source.available()) { size_t n=source.read(buffer,sizeof(buffer)); if(!n || target.write(buffer,n)!=n) { ok=false; break; } yield(); }
  target.flush(); source.close(); target.close();
  return ok && LittleFS.rename("/db.legacy.tmp","/db.legacy.json");
}
void loadDatabase() {
  clearEntryRequests(); attendanceRunId="";
  networkSsid=AP_SSID; networkPassword=""; networkApplyPending=false; networkApplyFactoryReset=false;
  networkRollbackSsid=""; networkRollbackPassword=""; networkApplyError=""; clearNetworkProposal();
  // Telefon saati yeniden başlatmadan sonra korunamaz: eski kaydedilmiş zaman damgasını asla yüklemeyin.
  softwareClockReady=false; softwareClockSeconds=0; softwareClockLastMillis=(uint32_t)millis();
  resetRtcMonitor(); clockConfigured=false;
  if(!LittleFS.exists("/db.json") && LittleFS.exists("/db.bak")) LittleFS.rename("/db.bak","/db.json");
  if(!recoverFile("/db.json")) { databaseWritable=false; storageFailure("Veri tabanı kurtarılamadı; dosyalar korundu."); return; }
  if(!LittleFS.exists("/db.json")) return;
  File f=LittleFS.open("/db.json","r"); if(!f) { databaseWritable=false; return; }
  size_t capacity=f.size()*2+4096;
  DynamicJsonDocument doc(capacity); DeserializationError err=deserializeJson(doc,f); f.close();
  if(err || doc.overflowed() || !doc["admin"].is<JsonObject>()) { databaseWritable=false; storageFailure("Veri dosyası okunamadı; dosya korundu. Yeniden başlatmadan kayıt yapmayın."); return; }
  int schema=doc["schema"]|1;
  if(schema!=1 && schema!=2) { databaseWritable=false; storageFailure("Veri tabanı sürümü desteklenmiyor; dosya korundu."); return; }
  JsonObject a=doc["admin"]; adminExists=a["exists"]|false; adminTc=a["tc"]|""; adminName=a["name"]|""; adminSurname=a["surname"]|""; adminUsername=a["username"]|""; adminPasswordHash=a["passwordHash"]|""; adminUid=a["uid"]|""; adminLastLogin=a["lastLogin"]|""; adminLastLogout=a["lastLogout"]|""; adminLastRoomEntry=a["lastRoomEntry"]|""; adminLastRoomExit=a["lastRoomExit"]|""; adminLoginCount=a["loginCount"]|0UL;
  if(!doc["network"].isNull()) {
    JsonObject network=doc["network"].as<JsonObject>(); String savedSsid=network["ssid"]|"",savedPassword=network["password"]|"";
    if(network["ssid"].is<const char*>() && network["password"].is<const char*>() && validNetworkSsid(savedSsid) && (savedPassword.length()==0 || validNetworkPassword(savedPassword))) {
      // Özel ağ adlarını veya şifrelerini değiştirmeden önceki fabrika adını
      // günceller. Yeni açık seçimler saveDatabase() tarafından işaretlenir.
      bool legacyDefault=(network["defaultsVersion"]|0)<2 && savedSsid=="RFID-Yoklama";
      networkSsid=legacyDefault?String(AP_SSID):savedSsid; networkPassword=savedPassword;
    }
    else setEvent("Kayıtlı Wi-Fi ayarları geçersiz; Yoklama Sistemi açık ağı kurtarma için kullanılacak.","amber");
  }
  clockConfigured=doc["clockConfigured"]|false; adminInside=doc["adminInside"]|false;
  classRooms.clear(); lessons.clear();
  if(schema==2) {
    if(!doc["classes"].is<JsonArray>() || !doc["lessons"].is<JsonArray>()) { databaseWritable=false; storageFailure("Katalog okunamadı; dosya korundu."); return; }
    for(JsonObject j:doc["classes"].as<JsonArray>()) {
      uint32_t id=j["id"]|0UL; String name=j["name"]|"";
      if(!id || name.length()==0 || classIndex(id)>=0) { databaseWritable=false; break; }
      classRooms.push_back({id,name});
    }
    for(JsonObject j:doc["lessons"].as<JsonArray>()) {
      uint32_t id=j["id"]|0UL, classId=j["classId"]|0UL; String name=j["name"]|"";
      if(!id || classIndex(classId)<0 || name.length()==0 || lessonIndex(id)>=0) { databaseWritable=false; break; }
      lessons.push_back({id,classId,name});
    }
    if(!databaseWritable) { storageFailure("Katalog kaydı geçersiz; dosya korundu."); return; }
    nextClassId=doc["nextClassId"]|1UL; nextLessonId=doc["nextLessonId"]|1UL;
    // Eski bir sayaç, var olan bir katalog kaydıyla asla çakışmamalıdır.
    for(const auto& c:classRooms) if(c.id>=nextClassId) nextClassId=c.id==UINT32_MAX?0:c.id+1;
    for(const auto& l:lessons) if(l.id>=nextLessonId) nextLessonId=l.id==UINT32_MAX?0:l.id+1;
    selectedClassId=doc["selectedClassId"]|0UL; selectedLessonId=doc["selectedLessonId"]|0UL;
    if(selectedLessonId && !validContext(selectedClassId,selectedLessonId)) { databaseWritable=false; storageFailure("Seçili ders kaydı geçersiz; dosya korundu."); return; }
    if(!loadSelectedRosterState()) databaseWritable=false;
    return;
  }
  // Herhangi bir taşıma yazmasından önce dokunulmamış eksiksiz bir eski kopya saklanır.
  if(!preserveLegacyDatabase()) { databaseWritable=false; storageFailure("Eski kayıt yedeklenemedi; dönüştürme yapılmadı."); return; }
  classRooms.push_back({1,"Mevcut Sınıf"}); lessons.push_back({1,1,"Mevcut Ders"}); selectedClassId=1; selectedLessonId=1; nextClassId=2; nextLessonId=2;
  RosterState state; state.active=doc["attendanceActive"]|false; state.date=doc["attendanceDate"]|"";
  JsonArray oldStudents=doc["students"].as<JsonArray>();
  for(JsonObject j:oldStudents) { uint32_t id=j["id"]|0UL; if(id>=state.nextId && id<UINT32_MAX) state.nextId=id+1; }
  File roster=LittleFS.open(rosterPath(1)+".tmp","w"); bool ok=bool(roster) && writeRosterHeader(roster,state);
  for(JsonObject j:oldStudents) { Student s; studentFromJson(j,s); if(!s.id) s.id=state.nextId++; if(ok) ok=writeStudentRecord(roster,s); }
  roster.flush(); roster.close();
  if(!ok || !commitFile(rosterPath(1),rosterPath(1)+".tmp") || !saveDatabase()) { databaseWritable=false; storageFailure("Eski kayıt dönüştürülemedi; özgün kayıt db.legacy.json içinde korundu."); return; }
  attendanceActive=state.active; attendanceDate=state.date;
  attendanceRunId=state.runId.length()?state.runId:String("legacy-")+String(selectedLessonId)+"-"+state.date;
  setEvent("Mevcut öğrenciler Mevcut Sınıf / Mevcut Ders içine taşındı.","green");
}
bool closeAttendanceInternal(bool countAbsences) {
  if(!selectedLessonId || !rewriteRoster(selectedLessonId,countAbsences?"end":"close")) return false;
  clearEntryRequests();
  gateServo.write(SERVO_HOME_ANGLE); servoReturnPending=false; return true;
}


// ----------------------- KART İŞLEMLERİ --------------------
bool hardwareSessionActive() {
#if ENABLE_TEST_MODE
  return true;
#else
  return activeSessionId.length()>=8 && (unsigned long)(millis()-lastAuthorizedActivity)<=SESSION_TIMEOUT_MS;
#endif
}
void beginWaitMode(const String& mode) {
  cancelCardActions(); waitMode=mode; waitStarted=millis(); pendingAdminUid="";
  enrollmentComplete=false; lastSeenUid=""; lastSeenUidAt=0;
}
bool uidUsedAcrossLessons(const String& uid) {
  if(adminExists && adminUid==uid) return true;
  for(const auto& l:lessons) { Student existing; bool found=false; if(!findStudentRecord(l.id,"uid",uid,existing,found) || found) return true; }
  return false;
}
void handleCard(const String& uid) {
  updateEntryRequests();
  if(waitMode.length() && millis()-waitStarted>WAIT_CARD_TIMEOUT_MS) { cancelCardActions(); setEvent("Kart okutma süresi doldu.","amber"); beepUnknown(); return; }
  if((waitMode=="enroll" || waitMode=="resetPassword" || waitMode=="deleteAccount" || waitMode=="deleteCatalog" || waitMode=="networkSettings") && !hardwareSessionActive()) {
    cancelCardActions(); setEvent("Oturum sona erdi. Kart işlemi iptal edildi.","red"); beepUnknown(); return;
  }
  if(waitMode=="setupAdmin") {
    if(uidUsedAcrossLessons(uid)) { setEvent("Bu kart başka bir hesaba bağlı veya kayıt belleği okunamıyor.","red"); beepUnknown(); return; }
    pendingAdminUid=uid; waitMode=""; setEvent("Yönetici kartı okundu.","green"); beepEntry(); return;
  }
  if(waitMode=="login") {
    if(adminExists && uid==adminUid) { cardLoginReady=true; cardLoginReadyAt=millis(); waitMode=""; setEvent("Yönetici kartı doğrulandı.","green"); beepEntry(); return; }
    setEvent("Bu kart yönetici kartı değil.","red"); beepUnknown(); return;
  }
  if(waitMode=="resetPassword") {
    if(adminExists && uid==adminUid) { resetPasswordReady=true; resetPasswordReadyAt=millis(); waitMode=""; setEvent("Yönetici kartı doğrulandı. Yeni şifreyi kaydedebilirsiniz.","green"); beepEntry(); return; }
    setEvent("Bu kart kayıtlı öğretmen kartı değil.","red"); beepUnknown(); return;
  }
  if(waitMode=="deleteAccount") {
    if(adminExists && uid==adminUid) { deleteAccountReady=true; deleteAccountReadyAt=millis(); waitMode=""; setEvent("Hesap silme için öğretmen kartı doğrulandı.","amber"); beepEntry(); return; }
    setEvent("Bu kart kayıtlı öğretmen kartı değil. Hesap silinmedi.","red"); beepUnknown(); return;
  }
  if(waitMode=="deleteCatalog") {
    if(catalogDeleteSession!=activeSessionId || !catalogTargetValid(catalogDeleteKind,catalogDeleteId) || catalogTargetActive(catalogDeleteKind,catalogDeleteId)) {
      cancelCardActions(); setEvent("Silme isteği değişti veya oturum sona erdi; işlem iptal edildi.","red"); beepUnknown(); return;
    }
    if(adminExists && uid==adminUid) { catalogDeleteReady=true; catalogDeleteReadyAt=millis(); waitMode=""; setEvent("Öğretmen kartı doğrulandı. Seçili kaydın silinmesini onaylayabilirsiniz.","amber"); beepEntry(); return; }
    setEvent("Bu kart kayıtlı öğretmen kartı değil. Kayıt silinmedi.","red"); beepUnknown(); return;
  }
  if(waitMode=="networkSettings") {
    if(networkApplyPending || networkChangeId.length()==0 || networkChangeSession!=activeSessionId) {
      cancelCardActions(); setEvent("Wi-Fi ayarı isteği değişti veya oturum sona erdi; işlem iptal edildi.","red"); beepUnknown(); return;
    }
    if(adminExists && uid==adminUid) { networkChangeReady=true; networkChangeReadyAt=millis(); waitMode=""; setEvent("Öğretmen kartı doğrulandı. Yerel ağ ayarlarını kaydedebilirsiniz.","green"); beepEntry(); return; }
    setEvent("Bu kart kayıtlı öğretmen kartı değil. Wi-Fi ayarları değiştirilmedi.","red"); beepUnknown(); return;
  }
  if(waitMode=="enroll") {
    if(!pendingLessonId || pendingLessonId!=selectedLessonId || !validContext(selectedClassId,pendingLessonId)) { cancelCardActions(); setEvent("Ders seçimi değişti; öğrenci ekleme iptal edildi.","red"); beepUnknown(); return; }
    if(adminExists && uid==adminUid) { setEvent("Öğretmen kartı öğrenciye bağlanamaz.","red"); beepUnknown(); return; }
    Student existing; bool found=false;
    if(!findStudentRecord(pendingLessonId,"uid",uid,existing,found)) { waitMode=""; beepFailed(); return; }
    if(found) { setEvent("Bu kart seçili derste zaten kayıtlı.","red"); beepUnknown(); return; }
    if(!findStudentRecord(pendingLessonId,"number",pendingStudentNumber,existing,found)) { waitMode=""; beepFailed(); return; }
    if(found) { cancelCardActions(); setEvent("Bu öğrenci numarası seçili derste zaten kayıtlı.","red"); beepUnknown(); return; }
    Student s; s.name=pendingStudentName; s.number=pendingStudentNumber; s.uid=uid;
    if(!rewriteRoster(pendingLessonId,"append",&s)) { waitMode=""; pendingLessonId=0; beepFailed(); return; }
    waitMode=""; pendingLessonId=0; enrollmentComplete=true; lastSeenUid=uid;
    setEvent("Öğrenci kartı seçili derse kaydedildi.","green"); beepEntry(); return;
  }
  if(!adminExists && !ENABLE_TEST_MODE) { beepUnknown(); return; }
  if(adminExists && uid==adminUid) {
    bool previousInside=adminInside; String previousEntry=adminLastRoomEntry,previousExit=adminLastRoomExit;
    adminInside=!adminInside; if(adminInside) adminLastRoomEntry=nowText(); else adminLastRoomExit=nowText();
    if(!saveDatabase()) { adminInside=previousInside; adminLastRoomEntry=previousEntry; adminLastRoomExit=previousExit; beepFailed(); return; }
    if(adminInside) { moveServoForPassage(SERVO_ENTRY_ANGLE); setEvent(adminName+" "+adminSurname+": öğretmen girişi, kapı açıldı.","green"); beepEntry(); }
    else { moveServoForPassage(SERVO_EXIT_ANGLE); setEvent(adminName+" "+adminSurname+": öğretmen çıkışı, kapı açıldı.","amber"); beepExit(); }
    return;
  }
  // Öğretmen tarafından kabul edilmiş bir misafir, kayıt değişse veya ders
  // yeni bitmiş olsa bile aynı oturumda her zaman çıkış yapabilir.
  GuestVisit visitor; bool visitorFound=false;
  if(!findGuestVisit(uid,visitor,visitorFound)) { beepFailed(); return; }
  if(visitorFound && visitor.student.inside) {
    visitor.student.inside=false; visitor.student.lastOut=nowText();
    if(!writeGuestVisit(visitor)) { beepFailed(); return; }
    removeEntryRequestsForUid(uid);
    moveServoForPassage(SERVO_EXIT_ANGLE); setEvent(visitor.student.name+": Misafir çıkışı yapıldı (Yok).","amber"); beepExit(); return;
  }
  if(!attendanceActive || !selectedLessonId) { setEvent("Yoklama aktif değil. Giriş reddedildi.","amber"); beepUnknown(); return; }
  Student s; bool found=false;
  if(!findStudentRecord(selectedLessonId,"uid",uid,s,found)) { beepFailed(); return; }
  if(!found) {
    uint32_t sourceClass=0,sourceLesson=0;
    if(!findKnownStudent(uid,s,sourceClass,sourceLesson,found)) { beepFailed(); return; }
    if(!found) { setEvent("Bu kart hiçbir öğrenciye kayıtlı değil. Giriş reddedildi.","red"); beepUnknown(); return; }
    requestStudentEntry(s,"not_enrolled",sourceClass,sourceLesson); return;
  }
  if(isFailed(s) && !s.inside) { requestStudentEntry(s,"failed",selectedClassId,selectedLessonId); return; }
  bool entry=!s.inside; s.inside=entry;
  if(entry) { s.attendedToday=true; s.lastIn=nowText(); } else s.lastOut=nowText();
  if(!rewriteRoster(selectedLessonId,"update",&s)) { beepFailed(); return; }
  removeEntryRequestsForUid(uid);
  if(entry) { moveServoForPassage(SERVO_ENTRY_ANGLE); setEvent(s.name+": Giriş yapıldı (Var).","green"); beepEntry(); }
  else { moveServoForPassage(SERVO_EXIT_ANGLE); setEvent(s.name+": Çıkış yapıldı (Yok).","amber"); beepExit(); }
}

void scanRfid() {
  // Yalnızca açılıştaki VersionReg denetimi başarısız oldu diye yoklamayı durdurmayın;
  // yavaş bir güç açılışından sonra yeniden deneme okuyucuyu düzeltebilir.
  if (!mfrc522.PICC_IsNewCardPresent()) return;
  if (!mfrc522.PICC_ReadCardSerial()) {
    rfidCardReadFailures++;
    return;
  }
  String uid = uidText();
  rfidCardReadCount++;
  rfidLastCardReadAt = millis();
  if (uid == lastSeenUid && (unsigned long)(millis() - lastSeenUidAt) < 1400UL) {
    mfrc522.PICC_HaltA();
    mfrc522.PCD_StopCrypto1();
    return;
  }
  lastSeenUid = uid;
  lastSeenUidAt = millis();
  handleCard(uid);
  mfrc522.PICC_HaltA();
  mfrc522.PCD_StopCrypto1();
}

// ----------------------- API: DURUM ------------------------
String searchFold(String text) {
  text.replace("İ","i"); text.replace("I","ı"); text.replace("Ş","ş"); text.replace("Ğ","ğ"); text.replace("Ü","ü"); text.replace("Ö","ö"); text.replace("Ç","ç"); text.toLowerCase(); return text;
}
bool matchesStudent(const Student& s,const String& query) { return query.length()==0 || searchFold(s.name+" "+s.number).indexOf(query)>=0; }
void sendStorageError() { sendError(lastStorageError.length()?lastStorageError:String("Kayıt belleği kullanılamıyor."),503); }
bool requireLesson() {
  if(!validContext(selectedClassId,selectedLessonId)) { sendError("Önce bir sınıf ve ders seçin.",409); return false; }
  return true;
}
bool selectContext(uint32_t classId,uint32_t lessonId) {
  if(!validContext(classId,lessonId)) { sendError("Sınıf veya ders bulunamadı.",404); return false; }
  if(attendanceActive && lessonId!=selectedLessonId) { sendError("Başka bir ders seçmeden önce aktif dersi bitirin.",409); return false; }
  File f; RosterState state; if(!openRoster(lessonId,f,state)) { sendStorageError(); return false; } f.close();
  if(classId==selectedClassId && lessonId==selectedLessonId) return true;
  uint32_t oldClass=selectedClassId,oldLesson=selectedLessonId;
  selectedClassId=classId; selectedLessonId=lessonId;
  if(!saveDatabase()) { selectedClassId=oldClass; selectedLessonId=oldLesson; sendStorageError(); return false; }
  cancelCardActions(); clearEntryRequests(); enrollmentComplete=false; attendanceActive=state.active; attendanceDate=state.date;
  attendanceRunId=state.runId.length()?state.runId:String("legacy-")+String(lessonId)+"-"+state.date;
  return true;
}
void apiContextSelect() {
  if(!requireAuth()) return; DynamicJsonDocument d(256);
  if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  if(!selectContext(d["classId"]|0UL,d["lessonId"]|0UL)) return;
  StaticJsonDocument<256> out; out["ok"]=true; out["selectedClassId"]=selectedClassId; out["selectedLessonId"]=selectedLessonId; out["message"]="Ders seçildi."; sendJson(200,out);
}
bool catalogTargetValid(const String& kind,uint32_t id) { return kind=="class"?classIndex(id)>=0:kind=="lesson"?lessonIndex(id)>=0:false; }
bool catalogTargetActive(const String& kind,uint32_t id) { return attendanceActive && (kind=="class"?id==selectedClassId:id==selectedLessonId); }
void apiClassAdd() {
  if(!requireAuth()) return; DynamicJsonDocument d(512); if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  String name=d["name"]|""; name.trim(); if(name.length()<1 || name.length()>120) { sendError("Sınıf adı 1 ile 120 bayt arasında olmalıdır."); return; }
  for(const auto& c:classRooms) if(searchFold(c.name)==searchFold(name)) { sendError("Bu sınıf adı zaten kayıtlı.",409); return; }
  if(!nextClassId || nextClassId==UINT32_MAX || ESP.getFreeHeap()<8192+metadataCapacity()*2) { sendError("Yeni sınıf için yeterli bellek veya kimlik yok.",507); return; }
  uint32_t id=nextClassId++; classRooms.push_back({id,name});
  if(!saveDatabase()) { classRooms.pop_back(); nextClassId=id; sendStorageError(); return; }
  StaticJsonDocument<256> out; out["ok"]=true; out["id"]=id; out["name"]=name; out["message"]="Sınıf eklendi."; sendJson(200,out);
}
void apiLessonAdd() {
  if(!requireAuth()) return; DynamicJsonDocument d(512); if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  uint32_t classId=d["classId"]|0UL; String name=d["name"]|""; name.trim();
  if(classIndex(classId)<0) { sendError("Sınıf bulunamadı.",404); return; }
  if(name.length()<1 || name.length()>120) { sendError("Ders adı 1 ile 120 bayt arasında olmalıdır."); return; }
  for(const auto& l:lessons) if(l.classId==classId && searchFold(l.name)==searchFold(name)) { sendError("Bu ders adı bu sınıfta zaten kayıtlı.",409); return; }
  if(!nextLessonId || nextLessonId==UINT32_MAX || ESP.getFreeHeap()<8192+metadataCapacity()*2) { sendError("Yeni ders için yeterli bellek veya kimlik yok.",507); return; }
  // Liste oluşturma ile kataloğu kaydetme arasındaki bir elektrik kesintisi başvurulmayan
  // bir dosya bırakabilir. Üzerine yazmak veya yeni ders oluşturulmasını engellemek yerine
  // dosyayı koruyun ve yeni bir kimlik (ID) seçin.
  while(nextLessonId && nextLessonId<UINT32_MAX && (lessonIndex(nextLessonId)>=0 || LittleFS.exists(rosterPath(nextLessonId)) || LittleFS.exists(rosterPath(nextLessonId)+".bak") || LittleFS.exists(rosterPath(nextLessonId)+".tmp"))) ++nextLessonId;
  if(!nextLessonId || nextLessonId==UINT32_MAX) { sendError("Yeni ders kimliği üretilemedi.",507); return; }
  uint32_t id=nextLessonId; if(!createRoster(id)) { sendStorageError(); return; }
  ++nextLessonId; lessons.push_back({id,classId,name});
  if(!saveDatabase()) { lessons.pop_back(); nextLessonId=id; LittleFS.remove(rosterPath(id)); LittleFS.remove(rosterPath(id)+".bak"); sendStorageError(); return; }
  StaticJsonDocument<256> out; out["ok"]=true; out["id"]=id; out["classId"]=classId; out["name"]=name; out["message"]="Ders eklendi."; sendJson(200,out);
}
void apiCatalogDeleteStart() {
  if(!requireAuth()) return; DynamicJsonDocument d(256); if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  String kind=d["kind"]|""; uint32_t id=d["id"]|0UL;
  if(d["confirm"]!=true) { sendError("Sınıf veya ders silmek için açık onay gerekir."); return; }
  if(!catalogTargetValid(kind,id)) { sendError("Sınıf veya ders bulunamadı.",404); return; }
  if(catalogTargetActive(kind,id)) { sendError("Aktif ders veya sınıf silinemez. Önce dersi bitirin.",409); return; }
  if(!adminExists || adminUid.length()<4) { sendError("Silme işlemi için kayıtlı öğretmen kartı gerekir.",409); return; }
  beginWaitMode("deleteCatalog"); catalogDeleteKind=kind; catalogDeleteId=id; catalogDeleteSession=activeSessionId;
  setEvent("Silme onayı için kayıtlı öğretmen kartını okutun.","amber");
  StaticJsonDocument<192> out; out["ok"]=true; out["message"]="Kayıtlı öğretmen kartı bekleniyor."; sendJson(200,out);
}
void apiCatalogDeleteCancel() {
  if(!requireAuth()) return; if(waitMode=="deleteCatalog") waitMode=""; clearCatalogProof();
  StaticJsonDocument<128> out; out["ok"]=true; out["message"]="Silme işlemi iptal edildi."; sendJson(200,out);
}
void apiCatalogDeleteComplete() {
  if(!requireAuth()) return; DynamicJsonDocument d(256); if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  String kind=d["kind"]|""; uint32_t id=d["id"]|0UL;
  bool proof=catalogDeleteReady && millis()-catalogDeleteReadyAt<=WAIT_CARD_TIMEOUT_MS && catalogDeleteSession==activeSessionId && catalogDeleteKind==kind && catalogDeleteId==id;
  if(d["confirm"]!=true || !proof) { clearCatalogProof(); sendError("Silinmedi. Bu kayıt için onay verin ve öğretmen kartını yeniden okutun.",403); return; }
  clearCatalogProof();
  if(!catalogTargetValid(kind,id)) { sendError("Sınıf veya ders bulunamadı.",404); return; }
  if(catalogTargetActive(kind,id)) { sendError("Aktif ders veya sınıf silinemez. Önce dersi bitirin.",409); return; }
  std::vector<ClassRoom> oldClasses=classRooms; std::vector<Lesson> oldLessons=lessons;
  uint32_t oldClass=selectedClassId,oldLesson=selectedLessonId; String oldDate=attendanceDate;
  classRooms.erase(std::remove_if(classRooms.begin(),classRooms.end(),[&](const ClassRoom& c){return kind=="class" && c.id==id;}),classRooms.end());
  lessons.erase(std::remove_if(lessons.begin(),lessons.end(),[&](const Lesson& l){return kind=="class"?l.classId==id:l.id==id;}),lessons.end());
  if(!validContext(selectedClassId,selectedLessonId)) { selectedClassId=0; selectedLessonId=0; attendanceDate=""; }
  if(!saveDatabase()) { classRooms=oldClasses; lessons=oldLessons; selectedClassId=oldClass; selectedLessonId=oldLesson; attendanceDate=oldDate; sendStorageError(); return; }
  // Sahipsiz liste dosyalarını silme işlemi kaydedilmiş katalog değişikliğini izler;
  // böylece yarım kalan temizlik katalogda hala başvurulan bir dersi asla silmez.
  for(const auto& l:oldLessons) if(kind=="class"?l.classId==id:l.id==id) {
    String path=rosterPath(l.id); LittleFS.remove(path); LittleFS.remove(path+".bak"); LittleFS.remove(path+".tmp");
    path=guestVisitsPath(l.id); LittleFS.remove(path); LittleFS.remove(path+".bak"); LittleFS.remove(path+".tmp");
  }
  if(!selectedLessonId) attendanceRunId="";
  updateEntryRequests();
  if(waitMode=="enroll") { waitMode=""; pendingLessonId=0; }
  setEvent(kind=="class"?"Sınıf ve dersleri silindi.":"Ders ve öğrenci kayıtları silindi.","amber");
  StaticJsonDocument<192> out; out["ok"]=true; out["message"]=lastEvent; sendJson(200,out);
}

void apiNetworkStart() {
  if(!requireAuth()) return;
  if(networkApplyPending) { sendError("Kaydedilen Wi-Fi ayarları uygulanıyor. Yeniden bağlandıktan sonra tekrar deneyin.",409); return; }
  if(!adminExists || adminUid.length()<4) { sendError("Yerel ağ ayarlarını değiştirmek için kayıtlı öğretmen kartı gerekir.",409); return; }
  DynamicJsonDocument request(1024);
  if(!readJson(request) || !request["ssid"].is<const char*>() || !request["passwordMode"].is<const char*>()) { sendError("Geçersiz Wi-Fi ayarı isteği."); return; }
  String ssid=request["ssid"].as<String>(),mode=request["passwordMode"].as<String>(); ssid.trim();
  if(!validNetworkSsid(ssid)) { sendError("Wi-Fi adı 1 ile 32 UTF-8 bayt arasında olmalı ve denetim karakteri içermemelidir."); return; }
  String password;
  if(mode=="keep") password=networkPassword;
  else if(mode=="open") password="";
  else if(mode=="set") {
    if(!request["password"].is<const char*>()) { sendError("Yeni Wi-Fi şifresini girin."); return; }
    password=request["password"].as<String>();
    if(!validNetworkPassword(password)) { sendError("Wi-Fi şifresi 8 ile 63 yazdırılabilir ASCII karakteri arasında olmalıdır."); return; }
  } else { sendError("Şifre seçimi geçersiz. Mevcut şifreyi koruyun, yeni şifre belirleyin veya açık ağı seçin."); return; }
  beginWaitMode("networkSettings");
  networkChangeId=String((uint32_t)random(0x7FFFFFFF),HEX)+String((uint32_t)random(0x7FFFFFFF),HEX)+String((uint32_t)millis(),HEX);
  networkChangeSession=activeSessionId; networkChangeSsid=ssid; networkChangePassword=password;
  setEvent("Yerel ağ ayarları için kayıtlı öğretmen kartı bekleniyor.","amber");
  StaticJsonDocument<512> out; out["ok"]=true; out["requestId"]=networkChangeId; out["ssid"]=networkChangeSsid; out["passwordSet"]=networkChangePassword.length()>0; out["message"]="Kaydetmeden önce kayıtlı öğretmen kartınızı okutun."; sendJson(200,out);
}
void apiNetworkCancel() {
  if(!requireAuth()) return;
  if(waitMode=="networkSettings") waitMode="";
  clearNetworkProposal();
  StaticJsonDocument<192> out; out["ok"]=true; out["message"]="Yerel ağ ayarı onayı iptal edildi."; sendJson(200,out);
}
void apiNetworkComplete() {
  if(!requireAuth()) return;
  if(networkApplyPending) { sendError("Kaydedilen Wi-Fi ayarları uygulanıyor.",409); return; }
  DynamicJsonDocument request(256); if(!readJson(request)) { sendError("Geçersiz istek."); return; }
  String requestId=request["requestId"]|"";
  bool proof=networkChangeReady && networkChangeId.length()>0 && requestId==networkChangeId && networkChangeSession==activeSessionId && millis()-networkChangeReadyAt<=WAIT_CARD_TIMEOUT_MS;
  if(request["confirm"]!=true || !proof) {
    if(waitMode=="networkSettings") waitMode="";
    clearNetworkProposal(); sendError("Wi-Fi ayarları değiştirilmedi. Bu değişiklik için öğretmen kartını yeniden okutun.",403); return;
  }
  // Önerilen ayarlar cihazda tutulur; bu tamamlama isteğine eklenen alanlar
  // öğretmen kartının onayladığı SSID veya şifreyi değiştiremez.
  String previousSsid=networkSsid,previousPassword=networkPassword;
  networkSsid=networkChangeSsid; networkPassword=networkChangePassword; clearNetworkProposal();
  if(!saveDatabase()) { networkSsid=previousSsid; networkPassword=previousPassword; sendStorageError(); return; }
  scheduleNetworkApply(previousSsid,previousPassword);
  setEvent("Yerel ağ ayarları kaydedildi. Wi-Fi ağı 3 saniye içinde güncellenecek.","green");
  StaticJsonDocument<640> out; out["ok"]=true; out["ssid"]=networkSsid; out["passwordSet"]=networkPassword.length()>0; out["reconnect"]=true; out["applyDelayMs"]=NETWORK_APPLY_DELAY_MS; out["message"]="Ayarlar kaydedildi. Wi-Fi ağı 3 saniye içinde güncellenecek; yeni ağ ayarlarıyla yeniden bağlanın."; sendJson(200,out);
}

void apiStatus() {
  updateEntryRequests();
  updateRtcMonitor();
  // Tutarlı bir saat anlık görüntüsü dondur; okuma işlevleri donanım G/Ç işlemi yapmaz.
  const String clockSourceSnapshot=clockSourceText(),clockHealthSnapshot=clockHealthText();
  const String clockWarningSnapshot=clockWarningText(),clockSnapshot=nowText();
  bool auth=isAuthorized(false);
  uint32_t total=0,inside=0,attended=0,failed=0,matched=0;
  long requested=server.arg("page").toInt(), requestedSize=server.arg("pageSize").toInt();
  uint32_t page=requested>0?(uint32_t)requested:1, pageSize=requestedSize>0?(uint32_t)requestedSize:50;
  if(pageSize>50) pageSize=50;
  String query=server.arg("q"); if(query.length()>180) query=query.substring(0,180); query=searchFold(query);
  if(auth && selectedLessonId) {
    File f; RosterState rs; if(!openRoster(selectedLessonId,f,rs)) { sendStorageError(); return; }
    bool atEnd=false; Student s;
    while(true) {
      if(!readStudentRecord(f,s,atEnd)) { f.close(); sendStorageError(); return; } if(atEnd) break;
      ++total; if(s.inside) ++inside; if(s.attendedToday) ++attended; if(isFailed(s)) ++failed; if(matchesStudent(s,query)) ++matched; yield();
    }
    f.close();
  }
  uint32_t pages=matched?(matched-1)/pageSize+1:1; if(page>pages) page=pages;
  uint32_t guestCount=0,guestPage=1;
  const uint32_t guestPageSize=25;
  long requestedGuestPage=server.arg("guestPage").toInt(); if(requestedGuestPage>0) guestPage=(uint32_t)requestedGuestPage;
  if(auth && selectedLessonId) {
    File f; bool current=false;
    if(!openGuestVisits(f,current)) { sendStorageError(); return; }
    if(current) {
      bool atEnd=false; GuestVisit visit;
      while(true) {
        if(!readGuestRecord(f,visit,atEnd)) { f.close(); sendStorageError(); return; }
        if(atEnd) break; if(visit.student.inside) ++guestCount; yield();
      }
      f.close();
    }
  }
  uint32_t guestPages=guestCount?(guestCount-1)/guestPageSize+1:1; if(guestPage>guestPages) guestPage=guestPages;
  DynamicJsonDocument d(auth?metadataCapacity()+3072+pendingEntryRequests.size()*1024:3072);
  d["ok"]=true; d["adminExists"]=adminExists; d["authenticated"]=auth; d["testMode"]=bool(ENABLE_TEST_MODE); d["rc522Version"]=readerVersion; d["readerReady"]=readerReady; d["rfidCardReadCount"]=rfidCardReadCount; d["rfidCardReadFailures"]=rfidCardReadFailures; d["rfidLastCardReadAtMs"]=rfidLastCardReadAt; d["filesystemReady"]=filesystemReady; d["captiveNetworkConfigured"]=captiveNetworkConfigured; d["captiveDnsReady"]=captiveDnsReady; d["databaseWritable"]=databaseWritable; d["clockConfigured"]=clockConfigured; d["clockSource"]=clockSourceSnapshot; d["clockHealth"]=clockHealthSnapshot; d["clockWarning"]=clockWarningSnapshot; d["clock"]=clockSnapshot; d["attendanceActive"]=attendanceActive; d["attendanceDate"]=attendanceDate; d["waitMode"]=waitMode; d["pendingAdminUid"]=pendingAdminUid; d["enrollmentComplete"]=auth && enrollmentComplete; d["lastCapturedUid"]=lastSeenUid; d["lastEvent"]=lastEvent; d["eventType"]=lastEventType; d["eventVersion"]=eventVersion; d["cardLoginReady"]=cardLoginReady; d["resetPasswordReady"]=resetPasswordReady; d["deleteAccountReady"]=deleteAccountReady;
  if(auth) {
    addEntryRequestsStatus(d);
    d["guestCount"]=guestCount; d["guestPage"]=guestPage; d["guestPageSize"]=guestPageSize; d["guestPages"]=guestPages;
    d["networkChangeReady"]=networkChangeReady; d["networkChangeId"]=networkChangeId; d["networkChangeSsid"]=networkChangeSsid;
    d["rtcFailureCount"]=rtcFailureCount;
    JsonObject network=d.createNestedObject("network"); network["ssid"]=networkSsid; network["passwordSet"]=networkPassword.length()>0; network["applyPending"]=networkApplyPending; network["applyError"]=networkApplyError;
    d["selectedClassId"]=selectedClassId; d["selectedLessonId"]=selectedLessonId; d["catalogDeleteReady"]=catalogDeleteReady; d["catalogDeleteKind"]=catalogDeleteKind; d["catalogDeleteId"]=catalogDeleteId;
    d["studentCount"]=total; d["studentMatchedCount"]=matched; d["studentPage"]=page; d["studentPageSize"]=pageSize; d["studentPages"]=pages;
    JsonObject stats=d.createNestedObject("stats"); stats["total"]=total; stats["inside"]=inside; stats["attended"]=attended; stats["failed"]=failed;
    JsonObject a=d.createNestedObject("admin"); a["tc"]=(ENABLE_TEST_MODE&&!adminExists)?String("TEST"):adminTc; a["name"]=(ENABLE_TEST_MODE&&!adminExists)?String("Deneme"):adminName; a["surname"]=(ENABLE_TEST_MODE&&!adminExists)?String("Yöneticisi"):adminSurname; a["username"]=(ENABLE_TEST_MODE&&!adminExists)?String("test-mode"):adminUsername; a["uid"]=(ENABLE_TEST_MODE&&!adminExists)?String("TEST"):adminUid; a["lastLogin"]=adminLastLogin; a["lastLogout"]=adminLastLogout; a["lastRoomEntry"]=adminLastRoomEntry; a["lastRoomExit"]=adminLastRoomExit; a["inside"]=adminInside; a["loginCount"]=adminLoginCount;
    JsonArray classes=d.createNestedArray("classes"); for(const auto& c:classRooms) { JsonObject j=classes.createNestedObject(); j["id"]=c.id; j["name"]=c.name; }
    JsonArray ls=d.createNestedArray("lessons"); for(const auto& l:lessons) { JsonObject j=ls.createNestedObject(); j["id"]=l.id; j["classId"]=l.classId; j["name"]=l.name; }
  }
  if(d.overflowed()) { sendError("Durum için yeterli bellek yok.",503); return; }
  String prefix; serializeJson(d,prefix); if(prefix.length()<2) { sendError("Durum oluşturulamadı.",503); return; } prefix.remove(prefix.length()-1);
  server.sendHeader("Cache-Control","no-store"); server.setContentLength(CONTENT_LENGTH_UNKNOWN); server.send(200,"application/json; charset=utf-8",""); server.sendContent(prefix); server.sendContent(",\"students\":[");
  if(auth && selectedLessonId) {
    File f; RosterState rs; bool first=true;
    if(openRoster(selectedLessonId,f,rs)) {
      uint32_t position=0,offset=(page-1)*pageSize,sent=0; bool atEnd=false; Student s;
      while(sent<pageSize) {
        if(!readStudentRecord(f,s,atEnd) || atEnd) break;
        if(!matchesStudent(s,query)) continue;
        if(position++<offset) continue;
        DynamicJsonDocument row(2048); studentToJson(row.to<JsonObject>(),s,true); String text; serializeJson(row,text);
        if(!first) server.sendContent(","); first=false; server.sendContent(text); ++sent; yield();
      }
      f.close();
    }
  }
  server.sendContent("]");
  if(auth) {
    server.sendContent(",\"guests\":[");
    File f; bool current=false,first=true;
    if(openGuestVisits(f,current) && current) {
      uint32_t position=0,sent=0,offset=(guestPage-1)*guestPageSize; bool atEnd=false; GuestVisit visit;
      while(sent<guestPageSize) {
        if(!readGuestRecord(f,visit,atEnd) || atEnd) break;
        if(!visit.student.inside || position++<offset) continue;
        DynamicJsonDocument row(2048); JsonObject j=row.to<JsonObject>();
        j["uid"]=visit.student.uid; j["name"]=visit.student.name; j["number"]=visit.student.number;
        j["inside"]=true; j["lastIn"]=visit.student.lastIn; j["lastOut"]=visit.student.lastOut;
        j["sourceClassId"]=visit.sourceClassId; j["sourceLessonId"]=visit.sourceLessonId;
        j["sourceClassName"]=entryClassName(visit.sourceClassId); j["sourceLessonName"]=entryLessonName(visit.sourceLessonId);
        String text; serializeJson(row,text); if(!first) server.sendContent(","); first=false; server.sendContent(text); ++sent; yield();
      }
      f.close();
    }
    server.sendContent("]");
  }
  server.sendContent("}"); server.sendContent("");
  if(auth && enrollmentComplete) enrollmentComplete=false;
}

void apiDayStart() {
  if(!requireAuth()) return; DynamicJsonDocument d(256); if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  uint32_t classId=d["classId"]|0UL,lessonId=d["lessonId"]|0UL;
  if(!validContext(classId,lessonId)) { sendError("Başlatmak için sınıf ve ders seçin.",409); return; }
  if(attendanceActive) {
    if(lessonId!=selectedLessonId || classId!=selectedClassId) { sendError("Önce açık olan dersi bitirin.",409); return; }
    StaticJsonDocument<256> out; out["ok"]=true; out["alreadyActive"]=true; out["attendanceActive"]=true; out["attendanceDate"]=attendanceDate; out["message"]="Ders zaten aktif. Dersi Bitir düğmesini kullanın."; sendJson(200,out); return;
  }
  if(!hasUsableClock()) { sendError("Saat ayarlı değil. Profil bölümünden telefon saatini aktarın.",409); return; }
  if(!selectContext(classId,lessonId)) return;
  if(!rewriteRoster(lessonId,"start")) { sendStorageError(); return; }
  cancelCardActions(); clearEntryRequests(); setEvent("Ders başlatıldı: "+lessons[lessonIndex(lessonId)].name,"green");
  StaticJsonDocument<256> out; out["ok"]=true; out["attendanceActive"]=true; out["attendanceDate"]=attendanceDate; out["message"]="Ders başladı. Bu derse kayıtlı öğrenciler giriş yapabilir."; sendJson(200,out);
}
void apiDayEnd() {
  if(!requireAuth() || !requireLesson()) return; if(!attendanceActive) { sendError("Aktif yoklama bulunmuyor.",409); return; }
  uint32_t absent=0; if(!rewriteRoster(selectedLessonId,"end",nullptr,&absent)) { sendStorageError(); return; }
  gateServo.write(SERVO_HOME_ANGLE); servoReturnPending=false; cancelCardActions(); clearEntryRequests();
  setEvent("Yoklama tamamlandı. "+String(absent)+" öğrenci devamsız yazıldı.","green");
  StaticJsonDocument<256> out; out["ok"]=true; out["message"]="Ders bitti. "+String(absent)+" öğrenciye 1 gün devamsızlık eklendi."; sendJson(200,out);
}
void apiEntryDecide() {
  if(!requireAuth()) return;
  DynamicJsonDocument body(512);
  if(!readJson(body) || !body["requestId"].is<const char*>() || !body["approve"].is<bool>()) { sendError("Geçerli istek kimliği ve kabul/ret kararı gerekir."); return; }
  updateEntryRequests();
  String id=body["requestId"]|""; size_t index=pendingEntryRequests.size();
  for(size_t i=0;i<pendingEntryRequests.size();++i) if(pendingEntryRequests[i].id==id) { index=i; break; }
  if(index==pendingEntryRequests.size()) { sendError("Giriş isteği sona erdi veya daha önce yanıtlandı.",409); return; }
  EntryRequest request=pendingEntryRequests[index];
  if(!body["approve"].as<bool>()) {
    removeEntryRequestsForUid(request.uid);
    setEvent(request.name+": Giriş isteği reddedildi.","red"); rejectEntryRequestTone(request.reason);
    StaticJsonDocument<256> out; out["ok"]=true; out["approved"]=false; out["message"]="Giriş isteği reddedildi."; sendJson(200,out); return;
  }
  // İstekte görünen eski adı değil, gerçek kaynak öğrenciyi yeniden doğrula.
  Student source; bool sourceFound=false;
  if(!findStudentRecord(request.sourceLessonId,"uid",request.uid,source,sourceFound)) { sendStorageError(); return; }
  if(!sourceFound || source.id!=request.sourceStudentId || request.uid==adminUid) {
    removeEntryRequestsForUid(request.uid); sendError("Öğrenci kaydı değişti. Yeni giriş isteği için kartı yeniden okutun.",409); return;
  }
  GuestVisit visitor; bool visitorFound=false;
  if(!findGuestVisit(request.uid,visitor,visitorFound)) { sendStorageError(); return; }
  Student active; bool activeFound=false;
  if(!findStudentRecord(selectedLessonId,"uid",request.uid,active,activeFound)) { sendStorageError(); return; }
  if((visitorFound && visitor.student.inside) || (activeFound && active.inside)) {
    removeEntryRequestsForUid(request.uid); sendError("Öğrenci zaten içeride; ikinci giriş yapılmadı.",409); return;
  }
  if(request.reason=="failed" && (!activeFound || active.id!=request.sourceStudentId)) {
    removeEntryRequestsForUid(request.uid); sendError("Ders kaydı değişti. Kartı yeniden okutun.",409); return;
  }
  if((uint32_t)((uint32_t)millis()-request.createdAt)>=ENTRY_REQUEST_TIMEOUT_MS) {
    removeEntryRequestsForUid(request.uid); sendError("Giriş isteğinin süresi doldu. Kartı yeniden okutun.",409); return;
  }
  if(activeFound) {
    active.inside=true; active.attendedToday=true; active.lastIn=nowText();
    if(!rewriteRoster(selectedLessonId,"update",&active)) { beepFailed(); sendStorageError(); return; }
  } else {
    visitor.student=source; visitor.student.inside=true; visitor.student.attendedToday=true;
    visitor.student.lastIn=nowText(); visitor.student.lastOut="";
    visitor.sourceClassId=request.sourceClassId; visitor.sourceLessonId=request.sourceLessonId;
    if(!writeGuestVisit(visitor)) { beepFailed(); sendStorageError(); return; }
  }
  removeEntryRequestsForUid(request.uid);
  moveServoForPassage(SERVO_ENTRY_ANGLE);
  setEvent(request.name+": Öğretmen onayıyla giriş yapıldı (Var).","green"); beepEntry();
  StaticJsonDocument<256> out; out["ok"]=true; out["approved"]=true; out["message"]="Giriş onaylandı. Tek giriş için kapı açıldı."; sendJson(200,out);
}
void apiStudentEnrollStart() {
  if(!requireAuth() || !requireLesson()) return; DynamicJsonDocument d(768); if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  String name=d["name"]|"",number=d["number"]|""; name.trim(); number.trim();
  if(name.length()<2 || name.length()>165 || number.length()<1 || number.length()>60) { sendError("Ad Soyad (en fazla 55 karakter) ve öğrenci numarası (en fazla 20 karakter) gereklidir."); return; }
  Student existing; bool found=false; if(!findStudentRecord(selectedLessonId,"number",number,existing,found)) { sendStorageError(); return; }
  if(found) { sendError("Bu öğrenci numarası seçili derste zaten kayıtlı.",409); return; }
  beginWaitMode("enroll"); pendingLessonId=selectedLessonId; pendingStudentName=name; pendingStudentNumber=number;
  setEvent("Seçili ders için öğrenci kartı bekleniyor.","amber"); StaticJsonDocument<128> out; out["ok"]=true; out["message"]="Kart bekleniyor."; sendJson(200,out);
}
void apiStudentEnrollCancel() {
  if(!requireAuth()) return;
  if(waitMode=="enroll") waitMode="";
  pendingLessonId=0; pendingStudentName=""; pendingStudentNumber="";
  StaticJsonDocument<128> out; out["ok"]=true; out["message"]="Öğrenci kartı bekleme iptal edildi."; sendJson(200,out);
}
void apiStudentGrace() {
  if(!requireAuth() || !requireLesson()) return; DynamicJsonDocument d(768); if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  uint32_t id=d["id"]|0UL; int days=d["days"]|0; String note=d["note"]|"";
  if(days<1 || days>MAX_GRACE_DAYS || note.length()>300) { sendError("Ek süre 1 ile 30 gün, açıklama en fazla 100 karakter olmalıdır."); return; }
  Student s; bool found=false; if(!findStudentRecord(selectedLessonId,"id",String(id),s,found)) { sendStorageError(); return; }
  if(!found) { sendError("Öğrenci bulunamadı.",404); return; }
  s.graceDays=(uint8_t)std::min((int)MAX_GRACE_DAYS,(int)s.graceDays+days); s.graceNote=note; s.graceAt=nowText();
  if(!rewriteRoster(selectedLessonId,"update",&s)) { sendStorageError(); return; }
  setEvent(s.name+" için bu derste ek süre verildi.","green"); StaticJsonDocument<192> out; out["ok"]=true; out["message"]="Ek süre kaydedildi."; sendJson(200,out);
}
void apiStudentDelete() {
  if(!requireAuth() || !requireLesson()) return; DynamicJsonDocument d(256); if(!readJson(d)) { sendError("Geçersiz istek."); return; }
  Student s; bool found=false; if(!findStudentRecord(selectedLessonId,"id",String(d["id"]|0UL),s,found)) { sendStorageError(); return; }
  if(!found) { sendError("Öğrenci bulunamadı.",404); return; }
  if(!rewriteRoster(selectedLessonId,"delete",&s)) { sendStorageError(); return; }
  setEvent(s.name+" seçili dersten silindi.","amber"); StaticJsonDocument<192> out; out["ok"]=true; out["message"]="Öğrenci bu dersten silindi."; sendJson(200,out);
}
void apiStudentDetail() {
  if(!requireAuth() || !requireLesson()) return; Student s; bool found=false;
  if(!findStudentRecord(selectedLessonId,"id",server.arg("id"),s,found)) { sendStorageError(); return; }
  if(!found) { sendError("Öğrenci bulunamadı.",404); return; }
  DynamicJsonDocument d(2304); d["ok"]=true; studentToJson(d.createNestedObject("student"),s,true); sendJson(200,d);
}

void reportPage() {
  if(!requireAuth() || !requireLesson()) return;
  File f; RosterState rs; if(!openRoster(selectedLessonId,f,rs)) { sendStorageError(); return; }
  // Parçalı yanıt başlatmadan önce kaynağı doğrula.
  bool atEnd=false; Student s;
  while(true) { if(!readStudentRecord(f,s,atEnd)) { f.close(); sendStorageError(); return; } if(atEnd) break; yield(); }
  f.close(); if(!openRoster(selectedLessonId,f,rs)) { sendStorageError(); return; }
  String heading=htmlEscape(classRooms[classIndex(selectedClassId)].name)+" / "+htmlEscape(lessons[lessonIndex(selectedLessonId)].name);
  server.sendHeader("Cache-Control","no-store"); server.setContentLength(CONTENT_LENGTH_UNKNOWN); server.send(200,"text/html; charset=utf-8","");
  server.sendContent("<!doctype html><html lang='tr'><head><meta charset='utf-8'><meta name='viewport' content='width=device-width'><title>Yoklama Raporu</title><style>body{font:13px Arial,sans-serif;color:#111;margin:24px}h1{font-size:22px}small{color:#555}.toolbar{margin:12px 0 20px}button{padding:9px 15px}@media print{.toolbar{display:none}body{margin:8mm}tr{break-inside:avoid}}table{border-collapse:collapse;width:100%;margin-top:18px}th,td{border:1px solid #888;padding:7px;text-align:left}th{background:#eee}</style></head><body><div class='toolbar'><button onclick='window.print()'>Yazdır / PDF olarak kaydet</button> <button onclick='window.close()'>Kapat</button></div><h1>RFID Yoklama Sistemi — Öğrenci Raporu</h1><h2>"+heading+"</h2><p>Rapor zamanı: "+htmlEscape(nowText())+"<br>Yoklama durumu: "+String(attendanceActive?"Aktif":"Kapalı")+"</p><table><thead><tr><th>#</th><th>Ad Soyad</th><th>Öğrenci No</th><th>Durum</th><th>Devamsızlık</th><th>Son Giriş</th><th>Son Çıkış</th></tr></thead><tbody>");
  uint32_t row=0;
  while(true) {
    if(!readStudentRecord(f,s,atEnd) || atEnd) break; ++row;
    server.sendContent("<tr><td>"+String(row)+"</td><td>"+htmlEscape(s.name)+"</td><td>"+htmlEscape(s.number)+"</td><td>"+studentStatus(s)+"</td><td>"+String(s.absences)+" / "+String(BASIC_ABSENCE_LIMIT+s.graceDays)+"</td><td>"+htmlEscape(s.lastIn)+"</td><td>"+htmlEscape(s.lastOut)+"</td></tr>"); yield();
  }
  f.close(); server.sendContent("</tbody></table><p><small>Bu rapor seçili dersin yerel kayıtlarından oluşturulmuştur.</small></p><script>window.onload=()=>setTimeout(()=>window.print(),250)</script></body></html>"); server.sendContent("");
}


void apiLogin() {
  if(!filesystemReady || !databaseWritable) { sendStorageError(); return; }
  DynamicJsonDocument d(1024);if(!readJson(d)){sendError("Geçersiz istek.");return;}String u=d["username"]|"",p=d["password"]|"";
  if(!adminExists||u!=adminUsername||sha256Hex(p)!=adminPasswordHash){setEvent("Başarısız yönetici giriş denemesi.","red");beepUnknown();sendError("Kullanıcı adı veya şifre hatalı.",401);return;}
  String previousLogin=adminLastLogin; uint32_t previousCount=adminLoginCount;
  adminLastLogin=nowText(); if(adminLoginCount<UINT32_MAX) ++adminLoginCount;
  if(!saveDatabase()) { adminLastLogin=previousLogin; adminLoginCount=previousCount; sendStorageError(); return; }
  newSession(); setSessionCookie(); StaticJsonDocument<256> out;out["ok"]=true;out["message"]="Giriş başarılı.";sendJson(200,out);
}
void apiCreateAdmin() {
  if(!filesystemReady || !databaseWritable){sendStorageError();return;}if(adminExists){sendError("Yönetici hesabı zaten mevcut.",409);return;}DynamicJsonDocument d(1800);if(!readJson(d)){sendError("Geçersiz istek.");return;}
  String tc=d["tc"]|"",name=d["name"]|"",surname=d["surname"]|"",user=d["username"]|"",pass=d["password"]|"",uid=d["uid"]|"";
  if(tc.length()!=11||name.length()<1||name.length()>165||surname.length()<1||surname.length()>165||user.length()<3||user.length()>64||pass.length()<8||pass.length()>128||uid.length()<4||uid!=pendingAdminUid){sendError("Bilgileri kontrol edin ve yönetici kartını okutun.");return;}
  // Hesap oluşturma, isteğe bağlı saat donanımından bağımsızdır.
  // Geçersiz/eksik telefon saati açıkça ayarlanmamış görünür ve Profilden ayarlanabilir.
  setRtcFromJson(d["now"].as<JsonObject>());
  adminExists=true;adminTc=tc;adminName=name;adminSurname=surname;adminUsername=user;adminPasswordHash=sha256Hex(pass);adminUid=uid;adminLastLogin=nowText();adminLastLogout="";adminLastRoomEntry="";adminLastRoomExit="";adminLoginCount=1;
  if(!saveDatabase()) { adminExists=false;adminTc="";adminName="";adminSurname="";adminUsername="";adminPasswordHash="";adminUid="";adminLastLogin="";adminLoginCount=0;sendStorageError();return; }
  pendingAdminUid="";newSession();setSessionCookie();
  StaticJsonDocument<1024> out;out["ok"]=true;out["message"]="Yönetici hesabı oluşturuldu.";out["clockSource"]=clockSourceText();out["clockHealth"]=clockHealthText();out["clockWarning"]=clockWarningText();sendJson(200,out);
}
void apiAdminCardStart(){if(adminExists){sendError("Yönetici hesabı zaten mevcut.",409);return;}beginWaitMode("setupAdmin");setEvent("Yönetici kartı bekleniyor.");StaticJsonDocument<128>d;d["ok"]=true;d["message"]="Kart bekleniyor.";sendJson(200,d);}
void apiCardLoginStart(){if(!adminExists){sendError("Önce yönetici hesabı oluşturun.",409);return;}beginWaitMode("login");cardLoginReady=false;setEvent("Yönetici kartı bekleniyor.");StaticJsonDocument<128>d;d["ok"]=true;sendJson(200,d);}
void apiCardLoginClaim(){
  if(!filesystemReady || !databaseWritable) { sendStorageError(); return; }
  if(!cardLoginReady||millis()-cardLoginReadyAt>15000){sendError("Kart doğrulaması bulunamadı veya süresi doldu.",401);return;}
  cardLoginReady=false; String previousLogin=adminLastLogin; uint32_t previousCount=adminLoginCount;
  adminLastLogin=nowText(); if(adminLoginCount<UINT32_MAX) ++adminLoginCount;
  if(!saveDatabase()) { adminLastLogin=previousLogin; adminLoginCount=previousCount; sendStorageError(); return; }
  newSession();setSessionCookie();StaticJsonDocument<128>d;d["ok"]=true;d["message"]="Kartla giriş başarılı.";sendJson(200,d);
}
void apiLogout(){
  if(!requireAuth())return; cancelCardActions(); adminLastLogout=nowText();
  bool saved=saveDatabase(); activeSessionId=""; clearSessionCookie();
  StaticJsonDocument<256>d;d["ok"]=true;d["message"]=saved?"Çıkış yapıldı.":"Oturum kapatıldı; oturum çıkış saati belleğe yazılamadı.";d["lastLogout"]=adminLastLogout;sendJson(200,d);
}

void apiPasswordResetStart(){
  if(!requireAuth()) return;
  if(!adminExists || adminUid.length()<4){sendError("Yönetici hesabı veya kayıtlı yönetici kartı bulunamadı.",409);return;}
  resetPasswordReady=false;
  resetPasswordReadyAt=0;
  deleteAccountReady=false;
  deleteAccountReadyAt=0;
  beginWaitMode("resetPassword");
  setEvent("Şifre sıfırlama için kayıtlı yönetici kartı bekleniyor.","amber");
  StaticJsonDocument<192> d; d["ok"]=true; d["message"]="Kayıtlı yönetici kartını okutun."; sendJson(200,d);
}

void apiPasswordResetCancel(){
  if(!requireAuth()) return;
  if(waitMode=="resetPassword") waitMode="";
  resetPasswordReady=false;
  resetPasswordReadyAt=0;
  setEvent("Şifre sıfırlama işlemi iptal edildi.","amber");
  StaticJsonDocument<128> o; o["ok"]=true; o["message"]="Şifre sıfırlama işlemi iptal edildi."; sendJson(200,o);
}

void apiPasswordResetComplete(){
  if(!requireAuth()) return;
  if(!resetPasswordReady || millis()-resetPasswordReadyAt>60000UL){
    resetPasswordReady=false;
    sendError("Şifre değişimi için önce kayıtlı yönetici kartını okutun. Kart doğrulamasının süresi 60 saniyedir.",401);
    return;
  }
  DynamicJsonDocument d(512);
  if(!readJson(d)){sendError("Geçersiz istek.");return;}
  String pass=d["password"]|"";
  if(pass.length()<8 || pass.length()>128){sendError("Yeni şifre 8 ile 128 karakter arasında olmalıdır.");return;}
  String previousHash=adminPasswordHash;
  adminPasswordHash=sha256Hex(pass);
  resetPasswordReady=false;
  resetPasswordReadyAt=0;
  if(!saveDatabase()) { adminPasswordHash=previousHash; sendStorageError(); return; }
  setEvent("Yönetici şifresi yönetici kartı doğrulamasıyla değiştirildi.","green");
  StaticJsonDocument<192> o; o["ok"]=true; o["message"]="Şifre değiştirildi. Yeni şifrenizle giriş yapabilirsiniz."; sendJson(200,o);
}

void apiDeleteAccountStart(){
  if(!requireAuth()) return;
  if(!adminExists || adminUid.length()<4){sendError("Kayıtlı yönetici kartı bulunamadı.",409);return;}
  deleteAccountReady=false;
  deleteAccountReadyAt=0;
  resetPasswordReady=false;
  resetPasswordReadyAt=0;
  beginWaitMode("deleteAccount");
  setEvent("Hesap silme için kayıtlı yönetici kartı bekleniyor.","amber");
  StaticJsonDocument<192> o; o["ok"]=true; o["message"]="Önce kayıtlı yönetici kartını okutun. Kart doğrulaması 60 saniye geçerlidir."; sendJson(200,o);
}

void apiDeleteAccountCancel(){
  if(!requireAuth()) return;
  if(waitMode=="deleteAccount") waitMode="";
  deleteAccountReady=false;
  deleteAccountReadyAt=0;
  setEvent("Hesap silme işlemi iptal edildi.","amber");
  StaticJsonDocument<128> o; o["ok"]=true; o["message"]="Hesap silme işlemi iptal edildi."; sendJson(200,o);
}

void apiDeleteAccount() {
  if(!requireAuth()) return;
  if(!deleteAccountReady || millis()-deleteAccountReadyAt>WAIT_CARD_TIMEOUT_MS) { deleteAccountReady=false; sendError("Hesap silinmedi. Önce kayıtlı öğretmen kartını okutun.",403); return; }
  DynamicJsonDocument request(256);
  if(!readJson(request) || String(request["confirm"]|"")!="DELETE_ACCOUNT_AND_STUDENTS") { sendError("Hesap ve kayıtların silinmesi için açık onay gerekir."); return; }
  deleteAccountReady=false;
  // Önce boş kataloğu kaydet. Başarısız bir yazma işlemi, yanlışlıkla başarılı sıfırlama
  // bildirmek yerine mevcut hesabı ve tüm listelerini bozulmadan bırakır.
  DynamicJsonDocument empty(2048); empty["schema"]=2; empty.createNestedObject("admin")["exists"]=false;
  empty["clockConfigured"]=clockConfigured; empty["adminInside"]=false; empty["selectedClassId"]=0; empty["selectedLessonId"]=0; empty["nextClassId"]=1; empty["nextLessonId"]=1; empty.createNestedArray("classes"); empty.createNestedArray("lessons");
  JsonObject defaultNetwork=empty.createNestedObject("network"); defaultNetwork["ssid"]=AP_SSID; defaultNetwork["password"]=""; defaultNetwork["defaultsVersion"]=2;
  File f=LittleFS.open("/db.tmp","w");
  if(!f) { storageFailure("Hesap silinemedi; önceki kayıt korundu."); sendStorageError(); return; }
  size_t expected=measureJson(empty),written=serializeJson(empty,f); f.flush(); f.close();
  if(written!=expected || !commitFile("/db.json","/db.tmp")) { storageFailure("Hesap silinemedi; önceki kayıt korundu."); sendStorageError(); return; }
  for(const auto& l:lessons) {
    String path=rosterPath(l.id); LittleFS.remove(path); LittleFS.remove(path+".bak"); LittleFS.remove(path+".tmp");
    path=guestVisitsPath(l.id); LittleFS.remove(path); LittleFS.remove(path+".bak"); LittleFS.remove(path+".tmp");
  }
  LittleFS.remove("/db.json.bak"); LittleFS.remove("/db.bak"); LittleFS.remove("/db.legacy.json"); LittleFS.remove("/db.legacy.tmp");
  classRooms.clear(); lessons.clear(); selectedClassId=0; selectedLessonId=0; nextClassId=1; nextLessonId=1;
  adminExists=false; adminTc=""; adminName=""; adminSurname=""; adminUsername=""; adminPasswordHash=""; adminUid="";
  adminLastLogin=""; adminLastLogout=""; adminLastRoomEntry=""; adminLastRoomExit=""; adminLoginCount=0; adminInside=false;
  attendanceActive=false; attendanceDate=""; cancelCardActions(); pendingAdminUid=""; pendingStudentName=""; pendingStudentNumber=""; enrollmentComplete=false; activeSessionId="";
  networkSsid=AP_SSID; networkPassword=""; scheduleNetworkApply("","",true);
  clearEntryRequests(); attendanceRunId="";
  gateServo.write(SERVO_HOME_ANGLE); servoReturnPending=false; clearSessionCookie();
  setEvent("Yönetici hesabı, sınıflar, dersler ve öğrenci/devam kayıtları silindi.","amber");
  StaticJsonDocument<640> out; out["ok"]=true; out["adminExists"]=false; out["reconnect"]=true; out["ssid"]=networkSsid; out["passwordSet"]=false; out["applyDelayMs"]=NETWORK_APPLY_DELAY_MS; out["message"]="Hesap ve tüm kayıtlar silindi. Wi-Fi ağı 3 saniye içinde şifresiz Yoklama Sistemi ağına dönecek; yeniden bağlanın."; sendJson(200,out);
}


void apiTimeSet(){
  if(!requireAuth()) return;
  DynamicJsonDocument d(512);
  if(!readJson(d)){sendError("Geçersiz istek.");return;}
  if(!setRtcFromJson(d["now"].as<JsonObject>())){
    sendError("Telefon tarih/saat bilgisi geçersiz. Telefonun tarih ve saatini kontrol edin.");
    return;
  }
  if(!saveDatabase()) { sendStorageError(); return; }
  StaticJsonDocument<1024> o; o["ok"]=true;
  o["message"]=rtcHealthy?"Telefon saati DS1302'ye yazıldı ve geri okunarak doğrulandı.":"Telefon saati cihazda kullanılmaya başlandı. DS1302 saati henüz doğrulanamadı.";
  o["clock"]=nowText();o["clockSource"]=clockSourceText();o["clockHealth"]=clockHealthText();o["clockWarning"]=clockWarningText();sendJson(200,o);
}
// ----------------------- GİRİŞ PORTALI (CAPTIVE PORTAL) ----
bool applyAccessPointConfig(const String& ssid,const String& password) {
  // Cihazı değil dinleyicileri durdur. softAP ayarlarını doğrudan güncellemek,
  // iki korumalı ağ arasında kısa süreliğine boş/açık bir ağ yayınlanmasını önler.
  server.stop(); dnsServer.stop(); captiveNetworkConfigured=false; captiveDnsReady=false;
  bool modeReady=WiFi.mode(WIFI_AP); WiFi.setSleep(false);
  if(modeReady) captiveNetworkConfigured=WiFi.softAPConfig(AP_IP,AP_IP,AP_MASK,AP_DHCP_START,AP_IP);
  dnsServer.setTTL(30); dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  if(captiveNetworkConfigured) captiveDnsReady=dnsServer.start(53,"*",AP_IP);
  // Yeni ad yayınlanmadan önce DNS hazırdır; kayıtlı HTTP rotaları,
  // mevcut tüm giriş portalı denetimleri dahil stop()/begin() boyunca korunur.
  server.begin();
  bool apReady=modeReady && WiFi.softAP(ssid.c_str(),password.length()?password.c_str():nullptr,6,false,4);
  accessPointRecoveryPending=!apReady;
  accessPointLastAttemptMs=(uint32_t)millis();
  return apReady && captiveNetworkConfigured && captiveDnsReady;
}
void retryAccessPointIfNeeded() {
  // Başarısız bir Wi-Fi başlatma, cihazı sıfırlanana kadar erişilemez bırakmamalıdır.
  // Yalnızca mevcut kayıtlı kimlik bilgileriyle yeniden dene ve onaylanmış değişikliklerin
  // önce bitmesini bekle. Kayıtları asla silme, ESP32'yi yeniden başlatma veya korumalı ağı açma.
  if(!accessPointRecoveryPending || networkApplyPending ||
     (uint32_t)((uint32_t)millis()-accessPointLastAttemptMs)<ACCESS_POINT_RETRY_INTERVAL_MS) return;
  bool configured=applyAccessPointConfig(networkSsid,networkPassword);
  // Tekrarlanan başarısız denemeler sessizdir; yalnızca başarılı Wi-Fi başlatmayı yayınla.
  if(!accessPointRecoveryPending) {
    if(configured) networkApplyError.replace("önceki ayarlar korundu ancak ağ yeniden başlatılamadı. Güç kaynağını kontrol edin.",
      "önceki ayarlar korundu ve ağ daha sonra yeniden başlatıldı.");
    setEvent(configured?"Wi-Fi ağı yeniden başlatıldı. Kayıtlı ağınıza bağlanabilirsiniz.":
      "Wi-Fi hazır; otomatik giriş sayfası için IP/DNS yapılandırması başlatılamadı.",configured?"green":"red");
  }
}
void updateNetworkApply() {
  if(!networkApplyPending || (unsigned long)(millis()-networkApplyScheduledAt)<NETWORK_APPLY_DELAY_MS) return;
  updateSoftwareClock();
  if(applyAccessPointConfig(networkSsid,networkPassword)) {
    networkApplyPending=false; networkApplyFactoryReset=false; networkApplyError="";
    networkRollbackSsid=""; networkRollbackPassword="";
    setEvent("Yerel Wi-Fi ayarları uygulandı. Yapılandırılan ağa bağlanabilirsiniz.","green"); return;
  }
  if(networkApplyFactoryReset) {
    // Hesap silme varsayılanları geçerli kıldı. Eski ayarlardan veya yedekten silinmiş bir
    // şifreyi asla kurtarma; yalnızca şifresiz varsayılan ağ ile yeniden dene.
    networkSsid=AP_SSID; networkPassword=""; networkRollbackSsid=""; networkRollbackPassword="";
    networkApplyError="Varsayılan Wi-Fi ağı henüz başlatılamadı; cihaz şifresiz Yoklama Sistemi ağını yeniden deneyecek.";
    networkApplyScheduledAt=millis(); setEvent(networkApplyError,"red"); return;
  }
  String previousSsid=networkRollbackSsid,previousPassword=networkRollbackPassword;
  networkSsid=previousSsid; networkPassword=previousPassword;
  bool restored=applyAccessPointConfig(previousSsid,previousPassword);
  bool rollbackSaved=saveDatabase();
  networkApplyPending=false; networkApplyFactoryReset=false; networkRollbackSsid=""; networkRollbackPassword="";
  networkApplyError=restored?"Yeni Wi-Fi ayarları uygulanamadı; önceki çalışan ağ ayarlarına dönüldü.":"Wi-Fi ayarları uygulanamadı; önceki ayarlar korundu ancak ağ yeniden başlatılamadı. Güç kaynağını kontrol edin.";
  if(!rollbackSaved) networkApplyError+=" Önceki ayarlar belleğe geri yazılamadı; yeniden başlatmadan önce ayarları tekrar kaydedin.";
  setEvent(networkApplyError,"red");
}
void sendPortalHeaders() {
  server.sendHeader("Cache-Control","no-store, no-cache, must-revalidate, max-age=0");
  server.sendHeader("Pragma","no-cache");
  server.sendHeader("Expires","0");
}
void redirectToRoot() {
  const String target=String("http://")+AP_IP.toString()+"/";
  sendPortalHeaders();
  server.sendHeader("Location",target,true);
  // Gerçek bir yönlendirme giriş portalını bildirir. Asla internet bağlantısı başarılı (204) döndürme.
  // Gövde içeriği, yönlendirme davranışı farklılık gösterirse gömülü tarayıcıların sayfayı açmasını sağlar.
  server.send(302,"text/html; charset=utf-8",
    "<!doctype html><html lang='tr'><head><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<meta http-equiv='refresh' content='0;url="+target+"'><title>RFID Yoklama</title></head>"
    "<body><p><a href='"+target+"'>RFID Yoklama sayfasını aç / Open network sign-in</a></p></body></html>");
}
void servePortalRoot() {
  String host=server.hostHeader(); host.trim(); host.toLowerCase();
  const String local=AP_IP.toString();
  // Bazı telefonlar uzak bir ana makine adında '/' adresini yoklar. Uygulamayı ve çerezlerini
  // o yoklama adı altında sunmak yerine aynı yerel kökene yönlendir.
  if(host.length() && host!=local && host!=local+":80") { redirectToRoot(); return; }
  sendPortalHeaders();
  server.send_P(200,"text/html; charset=utf-8",INDEX_HTML,sizeof(INDEX_HTML)-1);
}
void handleNotFound(){if(server.uri().startsWith("/api/")){sendError("API bulunamadı.",404);return;}redirectToRoot();}

void registerRoutes(){
  const char* headerKeys[]={"Cookie"};server.collectHeaders(headerKeys,1);
  server.on("/",HTTP_GET,servePortalRoot);
  server.on("/app.js",HTTP_GET,[]{server.sendHeader("Cache-Control","no-store, no-cache, must-revalidate, max-age=0");server.sendHeader("Pragma","no-cache");server.send_P(200,"application/javascript; charset=utf-8",APP_JS,sizeof(APP_JS)-1);});
  server.on("/api/context/select",HTTP_POST,apiContextSelect);
  server.on("/api/class/add",HTTP_POST,apiClassAdd);
  server.on("/api/lesson/add",HTTP_POST,apiLessonAdd);
  server.on("/api/catalog/delete/start",HTTP_POST,apiCatalogDeleteStart);
  server.on("/api/catalog/delete/cancel",HTTP_POST,apiCatalogDeleteCancel);
  server.on("/api/catalog/delete/complete",HTTP_POST,apiCatalogDeleteComplete);
  server.on("/api/student/detail",HTTP_GET,apiStudentDetail);
  server.on("/api/student/enroll-cancel",HTTP_POST,apiStudentEnrollCancel);
  server.on("/api/network/start",HTTP_POST,apiNetworkStart);
  server.on("/api/entry/decide",HTTP_POST,apiEntryDecide);
  server.on("/api/network/cancel",HTTP_POST,apiNetworkCancel);
  server.on("/api/network/complete",HTTP_POST,apiNetworkComplete);
  server.on("/api/status",HTTP_GET,apiStatus);server.on("/api/login",HTTP_POST,apiLogin);server.on("/api/create-admin",HTTP_POST,apiCreateAdmin);server.on("/api/admin-card/start",HTTP_POST,apiAdminCardStart);server.on("/api/card-login/start",HTTP_POST,apiCardLoginStart);server.on("/api/card-login/claim",HTTP_POST,apiCardLoginClaim);server.on("/api/logout",HTTP_POST,apiLogout);server.on("/api/password-reset/start",HTTP_POST,apiPasswordResetStart);server.on("/api/password-reset/cancel",HTTP_POST,apiPasswordResetCancel);server.on("/api/password-reset/complete",HTTP_POST,apiPasswordResetComplete);server.on("/api/account/delete/start",HTTP_POST,apiDeleteAccountStart);server.on("/api/account/delete/cancel",HTTP_POST,apiDeleteAccountCancel);server.on("/api/account/delete",HTTP_POST,apiDeleteAccount);server.on("/api/time/set",HTTP_POST,apiTimeSet);server.on("/api/day/start",HTTP_POST,apiDayStart);server.on("/api/day/end",HTTP_POST,apiDayEnd);server.on("/api/student/enroll-start",HTTP_POST,apiStudentEnrollStart);server.on("/api/student/grace",HTTP_POST,apiStudentGrace);server.on("/api/student/delete",HTTP_POST,apiStudentDelete);server.on("/report",HTTP_GET,reportPage);
  // Bilinen yoklamalar ve aşağıdaki yakalama kuralı farklı telefon/işletim sistemi çeşitlerini kapsar.
  const char* probePaths[]={"/generate_204","/gen_204","/generate204","/mobile/status.php",
    "/check_network_status.txt","/check_network_status","/connectivitycheck","/connectivity-check.html",
    "/hotspot-detect.html","/library/test/success.html","/connecttest.txt","/ncsi.txt",
    "/success.txt","/canonical.html","/redirect","/fwlink"};
  for(const char* path:probePaths) server.on(path,HTTP_GET,redirectToRoot);
  server.onNotFound(handleNotFound);server.begin();
}

void setup(){
  // Bunlar önyüklemeye duyarlı pinlerdir. README'de belgelenen donanım pull-down/pull-up dirençleri
  // ESP32-CAM'i normal SPI-flash önyükleme modunda tutar.
  pinMode(RTC_CE_PIN, OUTPUT); digitalWrite(RTC_CE_PIN, LOW);
  pinMode(BUZZER_PIN, OUTPUT); digitalWrite(BUZZER_PIN, LOW);
  randomSeed((uint32_t)ESP.getEfuseMac() ^ micros());

  // UART0 kapalı tutulur: GPIO3, DS1302 DAT pinine bağlıdır.
  gateServo.setPeriodHertz(50);
  gateServo.attach(RFID_SERVO_PIN, 500, 2400);
  gateServo.write(SERVO_HOME_ANGLE);
  servoReturnPending = false;

  rtc.Begin();

  filesystemReady = LittleFS.begin();
  if (!filesystemReady) {
    // Dosya sistemi olmadığında ilk biçimlendirme. Veri kurtarma önemliyse, LittleFS bölümünü
    // yeniden yazmadan veya biçimlendirmeden önce /db.json dosyasını yedekleyin.
    LittleFS.format();
    filesystemReady = LittleFS.begin();
  }
  if (filesystemReady) loadDatabase();
  else setEvent("Hafıza açılamadı; kayıtlar kaydedilemeyebilir.", "red");

  rtcStartupAttendanceCheckPending=attendanceActive && attendanceDate.length()>0 && clockConfigured;
  updateRtcMonitor(true);

  pinMode(RFID_SS_PIN, OUTPUT);
  digitalWrite(RFID_SS_PIN, HIGH);
  SPI.begin(RFID_SCK_PIN, RFID_MISO_PIN, RFID_MOSI_PIN, RFID_SS_PIN);
  delay(20);
  byte version = 0xFF;
  // MFRC522 kütüphanesinin normal başlatma yöntemini kullanarak üç kez yeniden dene.
  // PCD_Init anteni zaten etkinleştirir; özel kazanç yazmacı gerekmez.
  for (uint8_t attempt = 0; attempt < 3; ++attempt) {
    mfrc522.PCD_Init(); // RST pini 3V3'e bağlıdır; kütüphane SPI yazılımsal sıfırlama kullanır.
    delay(10);
    version = mfrc522.PCD_ReadRegister(MFRC522::VersionReg);
    if (version != 0x00 && version != 0xFF) break;
    delay(80);
  }
  char versionText[5]; snprintf(versionText, sizeof(versionText), "0x%02X", version);
  readerVersion = String(versionText);
  readerReady = (version != 0x00 && version != 0xFF);
  rfidLastInitAttemptAt = millis();

  WiFi.persistent(false);
  bool modeReady=WiFi.mode(WIFI_AP);
  WiFi.setSleep(false);
  // Arduino-ESP32 3.x: dördüncü argüman kira başlangıcı, beşinci argüman DHCP
  // seçenek 6 ile sunulan DNS'tir. Açık DNS telefon yoklamaları için önemlidir.
  captiveNetworkConfigured=modeReady && WiFi.softAPConfig(AP_IP,AP_IP,AP_MASK,AP_DHCP_START,AP_IP);
  dnsServer.setTTL(30);
  dnsServer.setErrorReplyCode(DNSReplyCode::NoError);
  captiveDnsReady=captiveNetworkConfigured && dnsServer.start(53,"*",AP_IP);
  registerRoutes();
  // Yapılandırılmış SSID yayınlanmadan önce DNS/HTTP dinleyicilerini hazır hale getir.
  bool ap = modeReady && WiFi.softAP(networkSsid.c_str(),networkPassword.length()?networkPassword.c_str():nullptr,6,false,4);
  accessPointRecoveryPending=!ap;
  accessPointLastAttemptMs=(uint32_t)millis();

  if (!ap) setEvent("Wi-Fi ağı başlatılamadı. Güç kaynağını kontrol edin.", "red");
  else if(!captiveNetworkConfigured || !captiveDnsReady) setEvent("Wi-Fi hazır; otomatik giriş sayfası için IP/DNS yapılandırması başlatılamadı.","red");
  else if (version == 0x00 || version == 0xFF) setEvent("Wi-Fi hazır; RC522 bağlantısını kontrol edin (" + readerVersion + ").", "red");
  else setEvent("Cihaz hazır. RC522 " + readerVersion + ", Wi-Fi ağına bağlanın.", "green");
}

void retryRfidInitIfNeeded() {
  if (readerReady) return;
  if ((unsigned long)(millis() - rfidLastInitAttemptAt) < 4000UL) return;
  rfidLastInitAttemptAt = millis();
  mfrc522.PCD_Init();
  delay(10);
  byte version = mfrc522.PCD_ReadRegister(MFRC522::VersionReg);
  char versionText[5]; snprintf(versionText, sizeof(versionText), "0x%02X", version);
  readerVersion = String(versionText);
  readerReady = (version != 0x00 && version != 0xFF);
}

void loop(){
  updateEntryRequests();
  // Web isteklerinin kart algılamayı geciktirmemesi için önce RFID okuyucuyu yokla.
  updateRtcMonitor();
  // Önceden kalmış eski bir ders, pasif RTC doğrulamasından sonra bir kez kapatılır.
  // Telefon/koruma/denetim saati asla otomatik devamsızlık kaydı tetiklememelidir.
  if(rtcStartupAttendanceCheckPending && !attendanceActive) rtcStartupAttendanceCheckPending=false;
  if(rtcStartupAttendanceCheckPending && rtcHealthy) {
    rtcStartupAttendanceCheckPending=false;
    if(attendanceDate.length()>0 && todayKey()!=attendanceDate) closeAttendanceInternal(true);
  }
  scanRfid();
  updateServoReturn();
  retryRfidInitIfNeeded();
  dnsServer.processNextRequest();
  server.handleClient();
  if(waitMode.length() && millis()-waitStarted>WAIT_CARD_TIMEOUT_MS){cancelCardActions();setEvent("Kart okutma süresi doldu.","amber");}
  if(cardLoginReady && millis()-cardLoginReadyAt>15000)cardLoginReady=false;
  if(resetPasswordReady && millis()-resetPasswordReadyAt>60000UL)resetPasswordReady=false;
  if(deleteAccountReady && millis()-deleteAccountReadyAt>60000UL)deleteAccountReady=false;
  if(catalogDeleteReady && millis()-catalogDeleteReadyAt>WAIT_CARD_TIMEOUT_MS)clearCatalogProof();
  if(networkChangeReady && millis()-networkChangeReadyAt>WAIT_CARD_TIMEOUT_MS)clearNetworkProposal();
  if(activeSessionId.length() && millis()-lastAuthorizedActivity>SESSION_TIMEOUT_MS){activeSessionId="";cancelCardActions();adminLastLogout=nowText();saveDatabase();}
  updateNetworkApply();
  retryAccessPointIfNeeded();
  yield();
}

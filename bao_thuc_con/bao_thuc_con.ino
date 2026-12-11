/*
  BÁO THỨC CHO CON - ESP32-S3 + MAX98357A (I2S) + loa      (bản v4)
  ------------------------------------------------------------------
  - Chỉ 1 nút trên mặt hộp: con phải ngồi dậy đi tới bấm mới tắt chuông
  - Nhạc MP3 lưu trong bộ nhớ mạch, tải lên qua trang web
      nhac.mp3  -> nhạc báo thức        giong.mp3 -> giọng nhắc (sau 3 phút)
  - Chuông kêu TO HẾT CỠ; sau 3 phút chưa bấm -> giọng nhắc; tự tắt sau 15 phút
  - Lấy giờ qua Internet (múi giờ VN)

  ĐĂNG NHẬP (một trang chung, tài khoản quyết định trang nào hiện ra):
    - Ba:  admin  / mật khẩu tạm 12345678 -> BẮT BUỘC đổi ở lần đăng nhập đầu
    - Con: kienky / 12345678 (ba đổi được trên trang ba)
    - Gõ sai 5 lần -> khóa tài khoản đó 5 phút + báo ba qua ntfy
    - Quên mật khẩu admin: mở hộp, giữ nút BOOT trên bo 5 giây
      -> admin về 12345678 (bắt đổi lại), WiFi BaoThuc về 12345678

  TRANG CON: giờ báo, thử/tắt chuông, lấy giờ từ điện thoại, tải nhạc & giọng nhắc
  TRANG BA : tất cả + nói qua loa, nhật ký giờ dậy, ntfy, healthchecks,
             tài khoản, WiFi, cập nhật code

  THÔNG BÁO VỀ ĐIỆN THOẠI BA (app ntfy): con tắt chuông, con đổi giờ/nhạc,
    khởi động lại, không lấy được giờ, có WiFi lại, không phát được nhạc,
    đăng nhập sai nhiều lần, đã cập nhật bản mới.
  CANH CHỪNG: gửi tín hiệu lên healthchecks.io mỗi 5 phút.
  TỰ CẬP NHẬT: 9:00 sáng mỗi ngày (tránh giờ báo -> dời 9:30), hoặc bấm nút.

  ĐẤU DÂY MAX98357A: Vin->5V  GND->GND  LRC->GPIO7  BCLK->GPIO15  DIN->GPIO6
  NÚT: GPIO5 và GND
  ARDUINO: gói esp32 3.3.12, thư viện ESP32-audioI2S 3.4.7, ESP32S3 Dev Module,
           Flash 16MB, Partition 16M Flash (3MB APP/9.9MB FATFS), PSRAM OPI,
           USB CDC On Boot: Enabled
*/

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <FFat.h>
#include <DNSServer.h>
#include <Update.h>
#include <HTTPClient.h>
#include <HTTPUpdate.h>
#include <WiFiClientSecure.h>
#include <sys/time.h>
#include <time.h>
#include "mbedtls/md.h"
#include "esp_system.h"
#include "Audio.h"

// ====== PHIÊN BẢN & GITHUB ======
#define FW_VERSION 4                         // tăng số này mỗi lần sửa code
const char* GH_OWNER = "quyetnhangon";
const char* GH_REPO  = "bao-thuc-esp32";
String otaMsg = "Chưa kiểm tra";
bool otaCheckPending = false;
volatile bool otaBusy = false;

// ====== TÀI KHOẢN ======
const char* USER_ADMIN = "admin";
const char* USER_CON   = "kienky";
const char* PASS_MACDINH = "12345678";      // mật khẩu tạm (admin bắt buộc đổi)

// ====== WIFI RIÊNG CỦA MẠCH ======
const char* AP_NAME = "BaoThuc";
DNSServer dns;
bool apMode = false;
String wifiSsid, wifiPass, apPass;

// ====== CHÂN ======
#define I2S_LRC    7
#define I2S_BCLK  15
#define I2S_DOUT   6
#define PIN_WALL   5   // nút trên mặt hộp: GPIO5 và GND
#define PIN_BOOT   0   // nút BOOT trên bo (bên trong hộp)
#ifdef RGB_BUILTIN
  #define PIN_LED RGB_BUILTIN
#else
  #define PIN_LED 48
#endif

const char* FILE_NHAC  = "/nhac.mp3";
const char* FILE_GIONG = "/giong.mp3";

const uint32_t VOICE_AFTER_MS = 180000;  // sau 3 phút chưa bấm -> giọng nhắc
const uint32_t AUTO_OFF_MS    = 900000;  // kêu tối đa 15 phút

// ====== BIẾN ======
Audio audio;
WebServer server(80);
Preferences prefs;
File upFile;

struct Alarm { uint8_t on, h, m; };
Alarm alarms[7];          // 0=CN, 1=T2 ... 6=T7

bool ringing = false;
bool ringIsTest = false;
uint16_t ringAlarmHM = 0;                  // giờ báo của lần đang kêu (phút trong ngày)
time_t ringStartEpoch = 0;
const char* curFile = nullptr;
uint32_t ringStartMs = 0;
long lastFiredKey = -1;

const char* TEN_THU[7]  = {"Chủ nhật","Thứ 2","Thứ 3","Thứ 4","Thứ 5","Thứ 6","Thứ 7"};
const char* THU_NGAN[7] = {"CN","T2","T3","T4","T5","T6","T7"};

// Bảo mật
uint8_t secretKey[16];
String hashAdmin, hashCon;                 // mật khẩu đã băm
bool adminMustChange = true;
bool conLocked = false;
uint32_t genAdmin = 1, genCon = 1;         // tăng lên -> mọi phiên đăng nhập cũ hết hạn
uint8_t failCount[3] = {0, 0, 0};          // 0 admin, 1 con, 2 tên khác
uint32_t lockUntilMs[3] = {0, 0, 0};

// Thông báo
String ntfyTopic, pingUrl;
SemaphoreHandle_t cfgMutex;
QueueHandle_t noteQueue;
struct NoteMsg { char text[320]; };

// Nhật ký giờ dậy
struct LogE { uint32_t start; uint16_t alarmHM; uint16_t secs; uint8_t how; uint8_t pad[3]; };
// how: 0 = con bấm nút, 1 = không bấm (tự tắt), 2 = con tắt trên điện thoại, 3 = ba tắt trên web
const int LOG_MAX = 30;
LogE logs[LOG_MAX];
int logCount = 0;

// ====== TIỆN ÍCH ======
String two(int v) { return v < 10 ? "0" + String(v) : String(v); }

String htmlEsc(String s) {
  s.replace("&", "&amp;"); s.replace("<", "&lt;"); s.replace(">", "&gt;");
  s.replace("'", "&#39;"); s.replace("\"", "&quot;");
  return s;
}

bool timeOK() { return time(nullptr) > 1700000000; }

String nowHM() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return "--:--";
  return two(t.tm_hour) + ":" + two(t.tm_min);
}

String epochHM(time_t e) {
  struct tm t; localtime_r(&e, &t);
  return two(t.tm_hour) + ":" + two(t.tm_min);
}

String hexOf(const uint8_t* b, int n) {
  String s; char x[3];
  for (int i = 0; i < n; i++) { snprintf(x, 3, "%02x", b[i]); s += x; }
  return s;
}

String hmacHex(const String& msg) {
  uint8_t out[32];
  mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), secretKey, sizeof(secretKey),
                  (const uint8_t*)msg.c_str(), msg.length(), out);
  return hexOf(out, 32);
}

String hashPass(const char* user, const String& pass) {
  return hmacHex(String("pw|") + user + "|" + pass);
}

// ====== THÔNG BÁO (gửi trong tác vụ riêng, không làm gián đoạn chuông) ======
void notify(const String& msg) {
  NoteMsg n;
  strncpy(n.text, msg.c_str(), sizeof(n.text) - 1);
  n.text[sizeof(n.text) - 1] = 0;
  if (noteQueue) xQueueSend(noteQueue, &n, 0);
  Serial.println("[ntfy] " + msg);
}

String getCfg(const String& v) {
  xSemaphoreTake(cfgMutex, portMAX_DELAY);
  String c = v;
  xSemaphoreGive(cfgMutex);
  return c;
}

bool ntfySend(const String& topic, const char* text) {
  WiFiClientSecure c; c.setInsecure();
  HTTPClient h; h.setTimeout(10000);
  if (!h.begin(c, "https://ntfy.sh/" + topic)) return false;
  h.addHeader("Title", "Bao thuc");
  h.addHeader("Tags", "alarm_clock");
  int code = h.POST((uint8_t*)text, strlen(text));
  h.end();
  return code == 200;
}

bool sendPing(const String& url) {
  HTTPClient h; h.setTimeout(10000);
  int code = -1;
  if (url.startsWith("https://")) {
    WiFiClientSecure c; c.setInsecure();
    if (h.begin(c, url)) { code = h.GET(); h.end(); }
  } else {
    WiFiClient c;
    if (h.begin(c, url)) { code = h.GET(); h.end(); }
  }
  return code == 200;
}

void netTask(void*) {
  uint32_t lastPing = 0;
  bool firstPing = true;
  NoteMsg n;
  bool havePending = false;
  int tries = 0;
  for (;;) {
    if (WiFi.status() != WL_CONNECTED || otaBusy) { vTaskDelay(pdMS_TO_TICKS(1000)); continue; }
    if (!havePending && xQueueReceive(noteQueue, &n, pdMS_TO_TICKS(1000)) == pdTRUE) { havePending = true; tries = 0; }
    if (havePending) {
      String topic = getCfg(ntfyTopic);
      if (!topic.length()) havePending = false;             // chưa cài mã ntfy -> bỏ qua
      else if (ntfySend(topic, n.text) || ++tries >= 3) havePending = false;
      else vTaskDelay(pdMS_TO_TICKS(5000));
    }
    String url = getCfg(pingUrl);
    if (url.length() && (firstPing || millis() - lastPing >= 300000UL)) {
      if (sendPing(url)) { firstPing = false; lastPing = millis(); }
      else lastPing = millis() - 240000UL;                  // lỗi -> thử lại sau 1 phút
    }
  }
}

// ====== LƯU / ĐỌC CÀI ĐẶT ======
void loadSettings() {
  prefs.begin("baothuc", false);
  size_t n = prefs.getBytes("alarms", alarms, sizeof(alarms));
  if (n != sizeof(alarms)) for (int i = 0; i < 7; i++) alarms[i] = { (uint8_t)(i != 0), 6, 0 };
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  apPass   = prefs.getString("appass", PASS_MACDINH);
  if (prefs.getBytes("sec", secretKey, sizeof(secretKey)) != sizeof(secretKey)) {
    for (int i = 0; i < 16; i += 4) { uint32_t r = esp_random(); memcpy(secretKey + i, &r, 4); }
    prefs.putBytes("sec", secretKey, sizeof(secretKey));
  }
  hashAdmin = prefs.getString("hA", "");
  hashCon   = prefs.getString("hC", "");
  adminMustChange = prefs.getBool("aMust", true);
  conLocked = prefs.getBool("cLock", false);
  genAdmin  = prefs.getUInt("gA", 1);
  genCon    = prefs.getUInt("gC", 1);
  ntfyTopic = prefs.getString("ntfy", "");
  pingUrl   = prefs.getString("ping", "");
  logCount  = prefs.getBytes("log", logs, sizeof(logs)) / sizeof(LogE);
  prefs.end();
  if (!hashAdmin.length()) hashAdmin = hashPass(USER_ADMIN, PASS_MACDINH);
  if (!hashCon.length())   hashCon   = hashPass(USER_CON, PASS_MACDINH);
}

void saveAlarms() {
  prefs.begin("baothuc", false);
  prefs.putBytes("alarms", alarms, sizeof(alarms));
  prefs.end();
}

void saveSecurity() {
  prefs.begin("baothuc", false);
  prefs.putString("hA", hashAdmin);
  prefs.putString("hC", hashCon);
  prefs.putBool("aMust", adminMustChange);
  prefs.putBool("cLock", conLocked);
  prefs.putUInt("gA", genAdmin);
  prefs.putUInt("gC", genCon);
  prefs.putString("appass", apPass);
  prefs.end();
}

void saveLogs() {
  prefs.begin("baothuc", false);
  prefs.putBytes("log", logs, sizeof(LogE) * logCount);
  prefs.end();
}

void addLog(const LogE& e) {
  int n = min(logCount, LOG_MAX - 1);
  for (int i = n; i > 0; i--) logs[i] = logs[i - 1];
  logs[0] = e;
  if (logCount < LOG_MAX) logCount++;
  saveLogs();
}

// ====== PHÁT NHẠC ======
bool playFile(const char* path) {
  if (!FFat.exists(path)) path = FFat.exists(FILE_NHAC) ? FILE_NHAC : FILE_GIONG;
  if (!FFat.exists(path)) { curFile = nullptr; return false; }
  curFile = path;
  return audio.connecttoFS(FFat, path);
}

void startRing(bool test) {
  ringing = true;
  ringIsTest = test;
  ringStartMs = millis();
  ringStartEpoch = time(nullptr);
  audio.setVolume(21);                       // luôn kêu to hết cỡ
  if (!playFile(FILE_NHAC) && !test)
    notify("Báo thức " + nowHM() + " không phát được nhạc (chưa có file MP3 hoặc file lỗi).");
  Serial.println(test ? "Thu chuong" : "Bat dau keu");
}

// how: 0 nút, 1 tự tắt, 2 con tắt trên web, 3 ba tắt trên web
void turnOff(uint8_t how) {
  if (!ringing) return;
  ringing = false;
  audio.stopSong();
  digitalWrite(PIN_LED, LOW);
  uint32_t secs = (millis() - ringStartMs) / 1000;
  Serial.println("Tat chuong");
  if (ringIsTest) return;                    // thử chuông: không ghi nhật ký

  LogE e = {};
  e.start = (uint32_t)ringStartEpoch;
  e.alarmHM = ringAlarmHM;
  e.secs = (uint16_t)min<uint32_t>(secs, 65535);
  e.how = how;
  addLog(e);

  String sau = secs < 60 ? String("dưới 1 phút") : String(secs / 60) + " phút";
  String bao = two(ringAlarmHM / 60) + ":" + two(ringAlarmHM % 60);
  if (how == 0)      notify("Con đã dậy lúc " + nowHM() + " (sau " + sau + ").");
  else if (how == 1) notify("Báo thức " + bao + ": con không bấm, chuông đã tự tắt sau 15 phút.");
  else if (how == 2) notify("Con tắt chuông bằng điện thoại lúc " + nowHM() + " (sau " + sau + ").");
}

void updateRinging() {
  if (!ringing) return;
  uint32_t elapsed = millis() - ringStartMs;
  digitalWrite(PIN_LED, (millis() / 300) % 2);
  if (curFile == FILE_NHAC && elapsed > VOICE_AFTER_MS && FFat.exists(FILE_GIONG)) {
    audio.stopSong();
    audio.setVolume(21);
    playFile(FILE_GIONG);
    Serial.println("Chuyen sang giong nhac");
  }
  if (curFile && !audio.isRunning()) playFile(curFile);   // hết bài -> phát lại
  if (elapsed > AUTO_OFF_MS) turnOff(1);
}

// ====== NÚT TRÊN MẶT HỘP ======
void handleButton() {
  static uint32_t since = 0;
  static bool fired = false;
  if (digitalRead(PIN_WALL) == LOW) {
    if (since == 0) since = millis();
    if (!fired && millis() - since > 80) { fired = true; if (ringing) turnOff(0); }
  } else { since = 0; fired = false; }
}

// ====== NÚT BOOT TRÊN BO: giữ 5 giây -> đặt lại mật khẩu admin ======
void handleBootButton() {
  static uint32_t since = 0;
  static bool done = false;
  if (digitalRead(PIN_BOOT) == LOW) {
    if (since == 0) since = millis();
    if (!done && millis() - since > 5000) {
      done = true;
      hashAdmin = hashPass(USER_ADMIN, PASS_MACDINH);
      adminMustChange = true;
      apPass = PASS_MACDINH;
      genAdmin++;
      saveSecurity();
      for (int i = 0; i < 6; i++) { digitalWrite(PIN_LED, i % 2); delay(150); }
      notify("Mật khẩu admin vừa được đặt lại bằng nút BOOT trên bo mạch.");
    }
  } else { since = 0; done = false; }
}

// ====== KIỂM TRA GIỜ BÁO ======
void checkAlarm() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return;
  long key = (long)t.tm_yday * 1440 + t.tm_hour * 60 + t.tm_min;
  Alarm& a = alarms[t.tm_wday];
  if (a.on && t.tm_hour == a.h && t.tm_min == a.m && key != lastFiredKey && !ringing) {
    lastFiredKey = key;
    ringAlarmHM = a.h * 60 + a.m;
    startRing(false);
  }
}

// Có giờ báo hôm nay trong khoảng ±15 phút quanh thời điểm nowM không
bool alarmNear(int wday, int nowM) {
  const Alarm& a = alarms[wday];
  return a.on && abs((a.h * 60 + a.m) - nowM) <= 15;
}

// ====== ĐĂNG NHẬP: phiên ký bằng HMAC trong cookie ======
// role: 0 chưa đăng nhập, 1 con, 2 ba
String makeToken(int role, uint32_t ttl) {
  uint32_t exp = timeOK() ? (uint32_t)time(nullptr) + ttl : 1;
  uint32_t gen = role == 2 ? genAdmin : genCon;
  String body = String(role) + "." + String(exp) + "." + String(gen);
  return body + "." + hmacHex(body).substring(0, 32);
}

String cookieToken() {
  String c = server.header("Cookie");
  int i = c.indexOf("s=");
  while (i > 0 && c[i - 1] != ' ' && c[i - 1] != ';') i = c.indexOf("s=", i + 1);
  if (i < 0) return "";
  int j = c.indexOf(';', i);
  return c.substring(i + 2, j < 0 ? c.length() : j);
}

int currentRole() {
  String t = cookieToken();
  int p1 = t.indexOf('.'), p2 = t.indexOf('.', p1 + 1), p3 = t.indexOf('.', p2 + 1);
  if (p1 < 0 || p2 < 0 || p3 < 0) return 0;
  String body = t.substring(0, p3);
  if (hmacHex(body).substring(0, 32) != t.substring(p3 + 1)) return 0;
  int role = t.substring(0, p1).toInt();
  uint32_t exp = t.substring(p1 + 1, p2).toInt();
  uint32_t gen = t.substring(p2 + 1, p3).toInt();
  if (role == 2 && gen != genAdmin) return 0;
  if (role == 1 && (gen != genCon || conLocked)) return 0;
  if (role != 1 && role != 2) return 0;
  if (timeOK() && (uint32_t)time(nullptr) > exp) return 0;
  return role;
}

void setSession(int role, bool remember) {
  uint32_t ttl = role == 2 ? 86400UL : (remember ? 30UL * 86400 : 86400UL);
  String ck = "s=" + makeToken(role, ttl) + "; Path=/; HttpOnly; SameSite=Lax";
  if (remember) ck += "; Max-Age=" + String(ttl);
  server.sendHeader("Set-Cookie", ck);
}

void redirectHome() { server.sendHeader("Location", "/"); server.send(303); }

// Trả về true nếu đủ quyền; nếu không thì tự chuyển về trang đăng nhập
bool requireRole(int need) {
  int r = currentRole();
  if (r >= need) return true;
  if (r == 0) redirectHome();
  else server.send(403, "text/html; charset=utf-8",
         "<meta charset='utf-8'><p style='font-family:sans-serif'>Tài khoản này không có quyền. <a href='/'>Về trang chính</a></p>");
  return false;
}

// ====== GIAO DIỆN ======
const char CSS[] PROGMEM =
  "<!DOCTYPE html><html><head><meta charset='utf-8'>"
  "<meta name='viewport' content='width=device-width,initial-scale=1'><title>Báo thức</title><style>"
  "body{font-family:-apple-system,sans-serif;max-width:440px;margin:auto;padding:12px;color:#222}"
  "h2{margin:6px 0 10px}td{padding:5px}input[type=time]{font-size:18px}"
  "button{font-size:16px;padding:9px 13px;margin:6px 4px 0 0;border-radius:8px;border:1px solid #bbb;background:#f6f6f6}"
  ".pri{background:#0a7cff;color:#fff;border:0}.dan{color:#b00}"
  "fieldset{margin-top:14px;border:1px solid #ddd;border-radius:10px}legend{font-weight:600}"
  "input[type=text],input[type=password],textarea{width:95%;font-size:16px;padding:6px;border:1px solid #ccc;border-radius:6px}"
  ".sm{font-size:13px;color:#666}.tag{border-radius:6px;padding:1px 7px;font-size:13px}"
  ".g{background:#e3f4e6;color:#1f7a34}.y{background:#fbefd5;color:#8a5a00}.r{background:#fbe3e3;color:#a32020}"
  ".box{background:#f3f3f3;border-radius:8px;padding:8px 10px;display:inline-block;margin:0 6px 6px 0;min-width:120px}"
  ".lg td{border-bottom:1px solid #eee;font-size:14px}"
  "</style></head><body>";

void sendPage(const String& body) {
  server.send(200, "text/html; charset=utf-8", String(FPSTR(CSS)) + body + "</body></html>");
}

void pageLogin(const String& err) {
  String h = "<div style='max-width:320px;margin:40px auto;text-align:center'>"
             "<div style='font-size:34px'>⏰</div><h2>Báo thức</h2><p class='sm'>Đăng nhập để tiếp tục</p>"
             "<form method='POST' action='/login' style='text-align:left'>"
             "<p>Tên đăng nhập<br><input type='text' name='u' autocapitalize='none' autocomplete='username'></p>"
             "<p>Mật khẩu<br><input type='password' name='p' autocomplete='current-password'></p>"
             "<p><label><input type='checkbox' name='r' checked> Ghi nhớ đăng nhập trên máy này</label></p>"
             "<button class='pri' style='width:100%'>Đăng nhập</button></form>";
  if (err.length()) h += "<p class='dan'>" + err + "</p>";
  h += "</div>";
  sendPage(h);
}

void pageFirstPass(const String& err) {
  String h = "<h2>Đổi mật khẩu admin</h2>"
             "<p>Đây là lần đầu đăng nhập tài khoản ba. Hãy đặt mật khẩu mới chỉ ba biết "
             "(ít nhất 8 ký tự, khác 12345678).</p>"
             "<form method='POST' action='/firstpass'>"
             "<p>Mật khẩu mới<br><input type='password' name='p1'></p>"
             "<p>Nhập lại<br><input type='password' name='p2'></p>"
             "<button class='pri'>Lưu mật khẩu</button></form>";
  if (err.length()) h += "<p class='dan'>" + err + "</p>";
  sendPage(h);
}

String fileInfo(const char* path) {
  if (!FFat.exists(path)) return "<span class='dan'>chưa có</span>";
  File f = FFat.open(path);
  String s = String(f.size() / 1024) + " KB";
  f.close();
  return s;
}

String headerBlock(int role) {
  struct tm t;
  String now = getLocalTime(&t, 0)
    ? String(TEN_THU[t.tm_wday]) + " " + two(t.tm_hour) + ":" + two(t.tm_min)
    : "Chưa lấy được giờ";
  String h = "<h2>⏰ Báo thức</h2><p class='sm'>Đăng nhập: <b>" +
             String(role == 2 ? "ba (admin)" : "con") + "</b> · <a href='/logout'>Đăng xuất</a></p>"
             "<p>Giờ máy: <b>" + now + "</b><br>Trạng thái: <b>" + String(ringing ? "ĐANG KÊU" : "Chờ") + "</b></p>";
  if (!timeOK())
    h += "<button onclick=\"fetch('/settime',{method:'POST',headers:{'Content-Type':"
         "'application/x-www-form-urlencoded'},body:'t='+Math.floor(Date.now()/1000)})"
         ".then(()=>location.reload())\">Lấy giờ từ điện thoại</button>";
  return h;
}

String alarmBlock(int role) {
  String h = "<form method='POST' action='/save'><table>";
  for (int i = 1; i <= 7; i++) {
    int d = i % 7;
    h += "<tr><td><label><input type='checkbox' name='on" + String(d) + "'" +
         (alarms[d].on ? " checked" : "") + "> " + TEN_THU[d] + "</label></td>"
         "<td><input type='time' name='t" + String(d) + "' value='" +
         two(alarms[d].h) + ":" + two(alarms[d].m) + "'></td></tr>";
  }
  h += "</table><p class='sm'>Âm lượng: to hết cỡ</p><button class='pri' type='submit'>Lưu</button></form>"
       "<form method='POST' action='/test' style='display:inline'><button>Thử chuông</button></form>"
       "<form method='POST' action='/off' style='display:inline'><button>Tắt chuông</button></form>";
  if (role == 2)
    h += "<form method='POST' action='/alloff' style='display:inline'><button class='dan'>Tắt tất cả giờ báo</button></form>";
  return h;
}

String fileBlock() {
  return "<fieldset><legend>File âm thanh (MP3)</legend>"
         "<p>Nhạc báo thức: " + fileInfo(FILE_NHAC) + "</p>"
         "<form method='POST' action='/up1' enctype='multipart/form-data'>"
         "<input type='file' name='f' accept='.mp3,audio/mpeg'><button>Tải lên</button></form>"
         "<p>Giọng nhắc (sau 3 phút): " + fileInfo(FILE_GIONG) + "</p>"
         "<form method='POST' action='/up2' enctype='multipart/form-data'>"
         "<input type='file' name='f' accept='.mp3,audio/mpeg'><button>Tải lên</button></form>"
         "<p class='sm'>Còn trống: " + String((FFat.totalBytes() - FFat.usedBytes()) / 1024) + " KB</p></fieldset>";
}

String logBlock() {
  time_t now = time(nullptr);
  uint32_t sum = 0; int cntOk = 0, cntMiss = 0;
  for (int i = 0; i < logCount; i++) {
    if (!timeOK() || (time_t)logs[i].start < now - 7 * 86400) continue;
    if (logs[i].how == 1) cntMiss++; else { sum += logs[i].secs; cntOk++; }
  }
  String avg = cntOk ? (sum / cntOk < 60 ? String("dưới 1 phút") : String(sum / cntOk / 60) + " phút") : String("—");
  String h = "<fieldset><legend>Nhật ký giờ dậy</legend>"
             "<div class='box'><span class='sm'>Trung bình 7 ngày</span><br><b>" + avg + "</b></div>"
             "<div class='box'><span class='sm'>Không bấm (7 ngày)</span><br><b>" + String(cntMiss) + " lần</b></div>";
  if (!logCount) h += "<p class='sm'>Chưa có lần báo nào.</p>";
  else {
    h += "<table class='lg' style='width:100%;border-collapse:collapse'><tr class='sm'><td>Ngày</td><td>Báo</td><td>Tắt</td><td>Kết quả</td></tr>";
    for (int i = 0; i < logCount; i++) {
      const LogE& e = logs[i];
      time_t st = e.start; struct tm t; localtime_r(&st, &t);
      String day = String(THU_NGAN[t.tm_wday]) + " " + two(t.tm_mday) + "/" + two(t.tm_mon + 1);
      String bao = two(e.alarmHM / 60) + ":" + two(e.alarmHM % 60);
      String tat = e.how == 1 ? String("—") : epochHM(st + e.secs);
      String sau = e.secs < 60 ? String("Dưới 1 phút") : String(e.secs / 60) + " phút";
      String kq;
      if (e.how == 1) kq = "<span class='tag r'>Không bấm</span> <span class='sm'>tự tắt</span>";
      else {
        kq = "<span class='tag " + String(e.secs < 180 ? "g" : "y") + "'>" + (e.secs < 180 ? sau : "quá 3 phút (" + sau + ")") + "</span>";
        if (e.how == 2) kq += " <span class='sm'>tắt trên điện thoại</span>";
        if (e.how == 3) kq += " <span class='sm'>ba tắt</span>";
      }
      h += "<tr><td>" + day + "</td><td>" + bao + "</td><td>" + tat + "</td><td>" + kq + "</td></tr>";
    }
    h += "</table>";
  }
  h += "<p class='sm'>Xanh: dưới 3 phút · Vàng: quá 3 phút · Đỏ: không bấm</p>"
       "<form method='POST' action='/logclear' onsubmit=\"return confirm('Xóa toàn bộ nhật ký?')\">"
       "<button class='dan'>Xóa nhật ký</button></form></fieldset>";
  return h;
}

void pageCon() {
  String h = headerBlock(1) + alarmBlock(1) + fileBlock();
  sendPage(h);
}

void pageAdmin(const String& msg) {
  String h = headerBlock(2);
  if (msg.length()) h += "<p style='background:#e8f2ff;padding:8px;border-radius:8px'>" + msg + "</p>";
  h += alarmBlock(2);

  h += "<fieldset><legend>Nói qua loa</legend><form method='POST' action='/speak'>"
       "<textarea id='tt' name='t' maxlength='200' rows='3' placeholder='Gõ câu muốn loa đọc...'></textarea><br>"
       "<button type='button' onclick=\"tt.value='Con ơi dậy đi học thôi'\">Dậy đi học</button>"
       "<button type='button' onclick=\"tt.value='Con xuống ăn cơm nhé'\">Ăn cơm</button>"
       "<button type='button' onclick=\"tt.value='Đến giờ đi ngủ rồi con'\">Đi ngủ</button>"
       "<p>Âm lượng: <select name='v' style='font-size:16px'><option value='10'>Nhỏ</option>"
       "<option value='15' selected>Vừa</option><option value='21'>To</option></select> "
       "<button class='pri' type='submit'>Đọc</button></p></form></fieldset>";

  h += logBlock();
  h += fileBlock();

  h += "<fieldset><legend>Thông báo về điện thoại</legend><form method='POST' action='/notify'>"
       "<p>Mã ntfy<br><input type='text' name='n' autocapitalize='none' value='" + htmlEsc(ntfyTopic) + "'></p>"
       "<p>Ping URL healthchecks.io<br><input type='text' name='u' autocapitalize='none' value='" + htmlEsc(pingUrl) + "'></p>"
       "<button class='pri'>Lưu</button></form>"
       "<form method='POST' action='/notifytest' style='display:inline'><button>Gửi thử</button></form>"
       "<p class='sm'>Để trống ô nào thì tính năng đó tắt. Tín hiệu \"còn sống\" gửi mỗi 5 phút.</p></fieldset>";

  h += "<fieldset><legend>Tài khoản</legend>"
       "<form method='POST' action='/acct'><input type='hidden' name='a' value='admin'>"
       "<p><b>Mật khẩu ba (admin)</b><br><input type='password' name='p1' placeholder='Mật khẩu mới (ít nhất 8 ký tự)'><br>"
       "<input type='password' name='p2' placeholder='Nhập lại' style='margin-top:4px'></p><button>Đổi mật khẩu ba</button></form>"
       "<form method='POST' action='/acct'><input type='hidden' name='a' value='con'>"
       "<p><b>Mật khẩu con (kienky)</b><br><input type='password' name='p1' placeholder='Mật khẩu mới (ít nhất 4 ký tự)'><br>"
       "<input type='password' name='p2' placeholder='Nhập lại' style='margin-top:4px'></p><button>Đổi mật khẩu con</button></form>"
       "<p>Tài khoản con: <b>" + String(conLocked ? "ĐANG KHÓA" : "đang mở") + "</b></p>"
       "<form method='POST' action='/acct' style='display:inline'><input type='hidden' name='a' value='" +
       String(conLocked ? "unlock" : "lock") + "'><button>" + String(conLocked ? "Mở khóa con" : "Tạm khóa con") + "</button></form>"
       "<form method='POST' action='/acct' style='display:inline'><input type='hidden' name='a' value='conlogout'>"
       "<button>Đăng xuất con khỏi mọi máy</button></form></fieldset>";

  h += "<fieldset><legend>WiFi</legend><form method='POST' action='/wifi'>"
       "<p>WiFi nhà: <b>" + String(WiFi.status() == WL_CONNECTED ? htmlEsc(wifiSsid) : String("chưa kết nối")) + "</b></p>"
       "<p>Tên WiFi<br><input type='text' name='s' value='" + htmlEsc(wifiSsid) + "'></p>"
       "<p>Mật khẩu<br><input type='password' name='p'></p>"
       "<button>Lưu và khởi động lại</button></form>"
       "<form method='POST' action='/appass'><p><b>Mật khẩu WiFi riêng \"BaoThuc\"</b> (khi mất WiFi nhà)<br>"
       "<input type='password' name='p' placeholder='Ít nhất 8 ký tự'></p><button>Đổi</button></form></fieldset>";

  h += "<fieldset><legend>Cập nhật code</legend>"
       "<p>Phiên bản đang chạy: <b>v" + String(FW_VERSION) + "</b><br>"
       "<span class='sm'>Tự kiểm tra lúc 9:00 sáng mỗi ngày. Lần gần nhất: " + otaMsg + "</span></p>"
       "<form method='POST' action='/checkupdate'><button>Kiểm tra cập nhật ngay</button></form>"
       "<p class='sm'>Hoặc tải file .bin lên bằng tay:</p>"
       "<form method='POST' action='/update' enctype='multipart/form-data'>"
       "<input type='file' name='f' accept='.bin'><button>Cập nhật</button></form></fieldset>"
       "<p class='sm' style='margin-top:16px'>Quên mật khẩu ba: mở hộp, giữ nút BOOT trên bo 5 giây.</p>";
  sendPage(h);
}

// ====== XỬ LÝ ĐĂNG NHẬP ======
int userIndex(const String& u) { return u == USER_ADMIN ? 0 : (u == USER_CON ? 1 : 2); }

void handleLogin() {
  String u = server.arg("u"); u.trim(); u.toLowerCase();
  String p = server.arg("p");
  bool remember = server.hasArg("r");
  int ui = userIndex(u);
  if (lockUntilMs[ui] && (int32_t)(millis() - lockUntilMs[ui]) < 0) {
    pageLogin("Gõ sai quá nhiều lần. Thử lại sau " + String((lockUntilMs[ui] - millis()) / 60000 + 1) + " phút.");
    return;
  }
  int role = 0;
  if (ui == 0 && hashPass(USER_ADMIN, p) == hashAdmin) role = 2;
  if (ui == 1 && hashPass(USER_CON, p) == hashCon) role = conLocked ? -1 : 1;
  if (role == -1) { pageLogin("Tài khoản con đang tạm khóa. Hỏi ba nhé."); return; }
  if (role == 0) {
    if (++failCount[ui] >= 5) {
      failCount[ui] = 0;
      lockUntilMs[ui] = millis() + 300000UL;
      notify("Có người đăng nhập sai 5 lần vào tài khoản " + String(ui == 0 ? "admin" : (ui == 1 ? "kienky" : "lạ")) +
             " lúc " + nowHM() + ". Đã khóa đăng nhập 5 phút.");
    }
    pageLogin("Sai tên hoặc mật khẩu.");
    return;
  }
  failCount[ui] = 0;
  setSession(role, remember);
  redirectHome();
}

void handleLogout() {
  server.sendHeader("Set-Cookie", "s=; Path=/; Max-Age=0");
  redirectHome();
}

void handleRoot() {
  int role = currentRole();
  if (role == 0) { pageLogin(""); return; }
  if (role == 2 && adminMustChange) { pageFirstPass(""); return; }
  if (role == 2) pageAdmin(""); else pageCon();
}

void handleFirstPass() {
  if (currentRole() != 2) { redirectHome(); return; }
  String p1 = server.arg("p1"), p2 = server.arg("p2");
  if (p1.length() < 8 || p1 == PASS_MACDINH) { pageFirstPass("Mật khẩu phải có ít nhất 8 ký tự và khác 12345678."); return; }
  if (p1 != p2) { pageFirstPass("Hai lần nhập không giống nhau."); return; }
  hashAdmin = hashPass(USER_ADMIN, p1);
  adminMustChange = false;
  genAdmin++;
  saveSecurity();
  setSession(2, false);
  redirectHome();
}

// ====== XỬ LÝ CÁC NÚT ======
void handleSave(int role) {
  String changes;
  for (int d = 0; d < 7; d++) {
    Alarm old = alarms[d];
    alarms[d].on = server.hasArg("on" + String(d));
    String v = server.arg("t" + String(d));
    if (v.length() >= 5) { alarms[d].h = v.substring(0, 2).toInt(); alarms[d].m = v.substring(3, 5).toInt(); }
    if (role == 1 && (old.on != alarms[d].on || (alarms[d].on && (old.h != alarms[d].h || old.m != alarms[d].m)))) {
      String a = old.on ? two(old.h) + ":" + two(old.m) : String("tắt");
      String b = alarms[d].on ? two(alarms[d].h) + ":" + two(alarms[d].m) : String("tắt");
      changes += String(changes.length() ? "; " : "") + TEN_THU[d] + " " + a + " → " + b;
    }
  }
  saveAlarms();
  if (changes.length()) notify("Con vừa đổi giờ báo: " + changes + ".");
  redirectHome();
}

void handleAllOff() {
  for (int d = 0; d < 7; d++) alarms[d].on = 0;
  saveAlarms();
  redirectHome();
}

void handleSpeak() {
  String text = server.arg("t");
  text.trim();
  if (text.length() && !ringing && WiFi.status() == WL_CONNECTED) {
    int v = constrain(server.arg("v").toInt(), 5, 21);
    audio.stopSong();
    audio.setVolume(v);
    bool ok = audio.connecttospeech(text.c_str(), "vi");
    Serial.println(String(ok ? "Doc: " : "Loi doc: ") + text);
  }
  redirectHome();
}

void handleSetTime() {
  long epoch = server.arg("t").toInt();
  if (epoch > 1700000000) {
    struct timeval tv = { epoch, 0 };
    settimeofday(&tv, nullptr);
  }
  server.send(200, "text/plain", "OK");
}

void handleNotifySave() {
  String n = server.arg("n"); n.trim();
  String u = server.arg("u"); u.trim();
  xSemaphoreTake(cfgMutex, portMAX_DELAY);
  ntfyTopic = n; pingUrl = u;
  xSemaphoreGive(cfgMutex);
  prefs.begin("baothuc", false);
  prefs.putString("ntfy", n);
  prefs.putString("ping", u);
  prefs.end();
  pageAdmin("Đã lưu cài đặt thông báo.");
}

void handleAcct() {
  String a = server.arg("a");
  String p1 = server.arg("p1"), p2 = server.arg("p2");
  String msg;
  if (a == "admin") {
    if (p1.length() < 8 || p1 == PASS_MACDINH) msg = "Mật khẩu ba phải có ít nhất 8 ký tự và khác 12345678.";
    else if (p1 != p2) msg = "Hai lần nhập không giống nhau.";
    else {
      hashAdmin = hashPass(USER_ADMIN, p1);
      genAdmin++;                                  // đăng xuất ba khỏi các máy khác
      saveSecurity();
      setSession(2, false);
      msg = "Đã đổi mật khẩu ba. Các máy khác đang đăng nhập ba đã bị đăng xuất.";
    }
  } else if (a == "con") {
    if (p1.length() < 4) msg = "Mật khẩu con phải có ít nhất 4 ký tự.";
    else if (p1 != p2) msg = "Hai lần nhập không giống nhau.";
    else { hashCon = hashPass(USER_CON, p1); genCon++; saveSecurity(); msg = "Đã đổi mật khẩu con."; }
  } else if (a == "lock")      { conLocked = true;  genCon++; saveSecurity(); msg = "Đã tạm khóa tài khoản con."; }
  else if (a == "unlock")      { conLocked = false; saveSecurity(); msg = "Đã mở khóa tài khoản con."; }
  else if (a == "conlogout")   { genCon++; saveSecurity(); msg = "Đã đăng xuất con khỏi mọi máy."; }
  pageAdmin(msg);
}

void handleWifi() {
  prefs.begin("baothuc", false);
  prefs.putString("ssid", server.arg("s"));
  prefs.putString("pass", server.arg("p"));
  prefs.end();
  sendPage("<p>Đã lưu. Mạch đang khởi động lại...<br>Điện thoại chuyển về WiFi nhà rồi mở <b>http://baothuc.local</b></p>");
  delay(1500);
  ESP.restart();
}

void handleApPass() {
  String p = server.arg("p");
  if (p.length() < 8) { pageAdmin("Mật khẩu WiFi BaoThuc phải có ít nhất 8 ký tự."); return; }
  apPass = p;
  saveSecurity();
  pageAdmin("Đã đổi mật khẩu WiFi BaoThuc.");
}

// ====== CẬP NHẬT TỪ GITHUB ======
String ghUrl(const char* file) {
  return String("https://github.com/") + GH_OWNER + "/" + GH_REPO + "/releases/latest/download/" + file;
}

int fetchRemoteVersion() {
  WiFiClientSecure client; client.setInsecure();
  HTTPClient http;
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(15000);
  int v = -1;
  if (http.begin(client, ghUrl("version.txt"))) {
    if (http.GET() == 200) v = http.getString().toInt();
    http.end();
  }
  return v;
}

void checkOnlineUpdate() {
  String when = nowHM();
  if (WiFi.status() != WL_CONNECTED) { otaMsg = when + " – không có Internet"; return; }
  if (ringing) { otaMsg = when + " – đang báo thức, để lần sau"; return; }
  int rv = fetchRemoteVersion();
  Serial.printf("Kiem tra cap nhat: may v%d, GitHub v%d\n", FW_VERSION, rv);
  if (rv < 0)           { otaMsg = when + " – không đọc được bản mới trên GitHub"; return; }
  if (rv <= FW_VERSION) { otaMsg = when + " – đang là bản mới nhất"; return; }
  otaMsg = when + " – đang tải bản v" + String(rv) + "...";
  otaBusy = true;
  audio.stopSong();
  WiFiClientSecure client; client.setInsecure();
  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(true);
  t_httpUpdate_return r = httpUpdate.update(client, ghUrl("bao_thuc_con.ino.bin"));
  otaBusy = false;
  if (r == HTTP_UPDATE_FAILED) otaMsg = when + " – lỗi cập nhật: " + httpUpdate.getLastErrorString();
}

void handleCheckUpdate() {
  otaCheckPending = true;
  sendPage("<meta http-equiv='refresh' content='60;url=/'>"
           "<p>Đang kiểm tra bản mới trên GitHub...<br>Nếu có bản mới, mạch tự cập nhật và khởi động lại "
           "(khoảng 1 phút).<br>Trang tự quay về sau 60 giây.</p>");
}

// Tự cập nhật lúc 9:00; nếu có giờ báo quanh 9:00 hoặc đang kêu thì dời 9:30
void autoUpdateTick() {
  static int lastMin = -1, doneDay = -1;
  static bool postponed = false;
  struct tm t;
  if (!getLocalTime(&t, 0) || t.tm_min == lastMin) return;
  lastMin = t.tm_min;
  int nowM = t.tm_hour * 60 + t.tm_min;
  if (nowM == 540 && doneDay != t.tm_yday) {
    if (ringing || alarmNear(t.tm_wday, 540)) postponed = true;
    else { doneDay = t.tm_yday; otaCheckPending = true; }
  }
  if (nowM == 570 && postponed && doneDay != t.tm_yday) {
    postponed = false;
    doneDay = t.tm_yday;
    if (!ringing && !alarmNear(t.tm_wday, 570)) otaCheckPending = true;
  }
}

// ====== TẢI FILE LÊN ======
bool otaAllowed = false;

void handleOtaUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    otaAllowed = currentRole() == 2 && !adminMustChange;
    if (!otaAllowed) return;
    if (ringing) turnOff(3);
    otaBusy = true;
    Update.begin(UPDATE_SIZE_UNKNOWN);
  } else if (!otaAllowed) {
    return;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    Update.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END) {
    Update.end(true);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
    otaBusy = false;
  }
}

void handleOtaDone() {
  bool ok = otaAllowed && !Update.hasError() && Update.isFinished();
  otaBusy = false;
  sendPage(String("<p>") + (ok ? "Cập nhật xong. Mạch đang khởi động lại, chờ 30 giây rồi mở lại trang."
                               : "Lỗi cập nhật: kiểm tra đúng file .bin chưa.") +
           "</p><p><a href='/'>Về trang chính</a></p>");
  if (ok) { delay(1500); ESP.restart(); }
}

int uploadRole = 0;

void handleUploadTo(const char* path) {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    uploadRole = currentRole();
    if (uploadRole == 2 && adminMustChange) uploadRole = 0;
    if (!uploadRole) return;
    if (ringing) turnOff(uploadRole == 2 ? 3 : 2);
    upFile = FFat.open(path, FILE_WRITE);
  }
  if (!uploadRole) return;
  if (up.status == UPLOAD_FILE_WRITE) {
    if (upFile) upFile.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (upFile) upFile.close();
    if (up.status == UPLOAD_FILE_END && uploadRole == 1)
      notify(String("Con vừa đổi ") + (strcmp(path, FILE_NHAC) == 0 ? "nhạc báo thức" : "giọng nhắc") + ".");
  }
}

// ====== WIFI RIÊNG CỦA MẠCH ======
void startAP() {
  WiFi.mode(wifiSsid.length() ? WIFI_AP_STA : WIFI_AP);
  WiFi.softAP(AP_NAME, apPass.c_str());
  dns.start(53, "*", WiFi.softAPIP());
  apMode = true;
  Serial.println("Phat WiFi rieng: " + String(AP_NAME) + "  -> mo http://192.168.4.1");
}

// ====== THEO DÕI SỰ CỐ ======
void watchTick() {
  static bool noTimeSent = false;
  if (!noTimeSent && millis() > 300000UL && !timeOK()) {
    noTimeSent = true;
    notify("Báo thức chưa lấy được giờ sau 5 phút khởi động — chuông sẽ không kêu. "
           "Mở trang web bấm \"Lấy giờ từ điện thoại\".");
  }
  if (timeOK()) noTimeSent = true;

  static bool wasConnected = true;
  static uint32_t lostMs = 0;
  static time_t lostEpoch = 0;
  bool conn = WiFi.status() == WL_CONNECTED;
  if (!wifiSsid.length()) return;
  if (wasConnected && !conn) { lostMs = millis(); lostEpoch = time(nullptr); }
  if (!wasConnected && conn && lostMs && millis() - lostMs > 60000UL) {
    uint32_t mins = (millis() - lostMs) / 60000;
    notify("Báo thức mất WiFi từ " + (timeOK() ? epochHM(lostEpoch) : String("?")) + " đến " + nowHM() +
           " (" + String(mins) + " phút), giờ đã bình thường.");
  }
  wasConnected = conn;
}

void bootNotify() {
  prefs.begin("baothuc", false);
  int prevFw = prefs.getInt("fw", 0);
  prefs.putInt("fw", FW_VERSION);
  prefs.end();
  esp_reset_reason_t r = esp_reset_reason();
  if (prevFw != FW_VERSION && r == ESP_RST_SW) notify("Báo thức đã cập nhật lên v" + String(FW_VERSION) + ".");
  else if (r == ESP_RST_POWERON) notify("Báo thức vừa có điện lại (trước đó bị rút phích, adapter lỗi hoặc mất điện).");
  else if (r == ESP_RST_SW) notify("Báo thức vừa khởi động lại (sau khi đổi cài đặt hoặc cập nhật).");
  else notify("Báo thức vừa tự khởi động lại do lỗi (mã " + String((int)r) + ").");
}

// ====== KHỞI ĐỘNG ======
void setup() {
  Serial.begin(115200);
  pinMode(PIN_WALL, INPUT_PULLUP);
  pinMode(PIN_BOOT, INPUT_PULLUP);
  pinMode(PIN_LED, OUTPUT);
  digitalWrite(PIN_LED, LOW);

  cfgMutex = xSemaphoreCreateMutex();
  noteQueue = xQueueCreate(10, sizeof(NoteMsg));
  loadSettings();

  if (!FFat.begin(true)) Serial.println("Loi bo nho FFat: kiem tra Partition Scheme");

  audio.setPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);
  audio.setVolume(21);

  WiFi.setSleep(false);
  if (wifiSsid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) delay(500);
  }
  if (WiFi.status() == WL_CONNECTED) Serial.println("IP: " + WiFi.localIP().toString());
  else startAP();

  configTzTime("ICT-7", "pool.ntp.org", "time.google.com");
  MDNS.begin("baothuc");

  xTaskCreatePinnedToCore(netTask, "net", 12288, nullptr, 1, nullptr, 0);
  bootNotify();

  const char* hdrs[] = {"Cookie"};
  server.collectHeaders(hdrs, 1);

  server.on("/",          HTTP_GET,  handleRoot);
  server.on("/login",     HTTP_POST, handleLogin);
  server.on("/logout",    HTTP_GET,  handleLogout);
  server.on("/firstpass", HTTP_POST, handleFirstPass);

  // Con và ba
  server.on("/save",    HTTP_POST, []() { if (requireRole(1)) handleSave(currentRole()); });
  server.on("/test",    HTTP_POST, []() { if (requireRole(1)) { if (!ringing) { ringAlarmHM = 0; startRing(true); } redirectHome(); } });
  server.on("/off",     HTTP_POST, []() { if (requireRole(1)) { turnOff(currentRole() == 2 ? 3 : 2); redirectHome(); } });
  server.on("/settime", HTTP_POST, []() { if (requireRole(1)) handleSetTime(); });
  server.on("/up1", HTTP_POST, []() { if (requireRole(1)) redirectHome(); }, []() { handleUploadTo(FILE_NHAC); });
  server.on("/up2", HTTP_POST, []() { if (requireRole(1)) redirectHome(); }, []() { handleUploadTo(FILE_GIONG); });

  // Chỉ ba (và đã đổi mật khẩu lần đầu)
  auto admin = []() { if (!requireRole(2)) return false; if (adminMustChange) { redirectHome(); return false; } return true; };
  server.on("/alloff",      HTTP_POST, [admin]() { if (admin()) handleAllOff(); });
  server.on("/speak",       HTTP_POST, [admin]() { if (admin()) handleSpeak(); });
  server.on("/logclear",    HTTP_POST, [admin]() { if (admin()) { logCount = 0; saveLogs(); redirectHome(); } });
  server.on("/notify",      HTTP_POST, [admin]() { if (admin()) handleNotifySave(); });
  server.on("/notifytest",  HTTP_POST, [admin]() { if (admin()) { notify("Tin thử từ báo thức lúc " + nowHM() + ". Nhận được là cài đặt đúng."); pageAdmin("Đã gửi tin thử, xem điện thoại."); } });
  server.on("/acct",        HTTP_POST, [admin]() { if (admin()) handleAcct(); });
  server.on("/wifi",        HTTP_POST, [admin]() { if (admin()) handleWifi(); });
  server.on("/appass",      HTTP_POST, [admin]() { if (admin()) handleApPass(); });
  server.on("/checkupdate", HTTP_POST, [admin]() { if (admin()) handleCheckUpdate(); });
  server.on("/update",      HTTP_POST, [admin]() { if (admin()) handleOtaDone(); }, handleOtaUpload);
  server.onNotFound(redirectHome);
  server.begin();
}

void loop() {
  audio.loop();
  server.handleClient();
  handleButton();
  handleBootButton();
  checkAlarm();
  updateRinging();
  autoUpdateTick();
  watchTick();

  if (apMode) dns.processNextRequest();
  if (otaCheckPending) { otaCheckPending = false; checkOnlineUpdate(); }

  static uint32_t lastTry = 0;
  if (wifiSsid.length() && WiFi.status() != WL_CONNECTED && millis() - lastTry > 60000) {
    lastTry = millis();
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  }
  if (apMode && wifiSsid.length() && WiFi.status() == WL_CONNECTED) {
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    apMode = false;
  }
  if (!ringing) digitalWrite(PIN_LED, timeOK() ? LOW : (millis() / 1000) % 2);
}

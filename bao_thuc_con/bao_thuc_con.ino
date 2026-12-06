/*
  BÁO THỨC CHO CON - ESP32-S3 + MAX98357A (I2S) + loa
  ---------------------------------------------------
  - Chỉ 1 nút: con phải ngồi dậy đi tới bấm mới tắt chuông
  - Nhạc MP3 lưu ngay trong bộ nhớ ESP32-S3, tải lên bằng điện thoại
    qua trang web, không cần thẻ nhớ
      nhac.mp3  -> nhạc báo thức
      giong.mp3 -> giọng ba/mẹ nhắc "Dậy đi con..."
  - Mọi cài đặt làm trên trang web của chính mạch, không sửa code:
      * Lần đầu: điện thoại nối WiFi "BaoThuc" (mật khẩu 12345678),
        trang cài đặt tự mở (hoặc vào http://192.168.4.1)
      * Nhập WiFi nhà -> sau đó vào http://baothuc.local
      * Không có mạng: bấm "Lấy giờ từ điện thoại"
  - Có WiFi nhà thì tự lấy giờ chuẩn qua Internet (múi giờ VN)
  - Chuông luôn kêu TO HẾT CỠ ngay từ giây đầu;
    sau 3 phút chưa bấm -> chuyển sang giọng nhắc (cũng to hết cỡ)
  - An toàn: kêu tối đa 15 phút rồi tự tắt
  - Ba mẹ có thể bấm "Tắt" trên trang web
  - Cập nhật code từ GitHub (quyetnhangon/bao-thuc-esp32): bấm
    "Kiểm tra cập nhật ngay" trên web (không tự cập nhật ban đêm). Mỗi lần sửa code: tăng FW_VERSION.
  - Không báo vào ngày nghỉ lễ, Tết Việt Nam (tự tính lịch âm) + ngày nghỉ thêm nhập trên web
  - Trang web có mật khẩu: tên admin, mật khẩu mặc định 12345678 (đổi được trên web).
    Quên mật khẩu: giữ nút trên hộp lúc khởi động 3 giây -> về 12345678
  - "Nói qua loa": gõ chữ trên điện thoại, loa đọc bằng giọng tiếng Việt
    (tối đa 200 ký tự, cần WiFi nhà có Internet)

  ĐẤU DÂY MAX98357A:
      Vin  -> 5V        GND -> GND      (tụ 470uF sát Vin-GND)
      LRC  -> GPIO7     BCLK -> GPIO15  DIN -> GPIO6
      SD, GAIN: để trống
      + / - : 2 dây loa
  NÚT: GPIO5 và GND

  ARDUINO IDE:
    Thư viện: ESP32-audioI2S (tác giả schreibfaul1)
    Board: ESP32S3 Dev Module
      Flash Size: 16MB
      Partition Scheme: 16M Flash (3MB APP/9.9MB FATFS)
      PSRAM: OPI PSRAM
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

// ====== PHIÊN BẢN & CẬP NHẬT TỰ ĐỘNG TỪ GITHUB ======
#define FW_VERSION 3                         // tăng số này mỗi lần sửa code
const char* GH_OWNER = "quyetnhangon";
const char* GH_REPO  = "bao-thuc-esp32";
String otaMsg = "Chưa kiểm tra";
bool otaCheckPending = false;
#include <sys/time.h>
#include <time.h>
#include "Audio.h"

// WiFi nhà KHÔNG cần sửa trong code: cài trên trang web.
// Chưa cài hoặc không vào được WiFi nhà -> mạch tự phát WiFi riêng:
const char* AP_NAME = "BaoThuc";
const char* AP_PASS = "12345678";   // mật khẩu WiFi riêng của mạch (ít nhất 8 ký tự)
DNSServer dns;
bool apMode = false;
String wifiSsid, wifiPass;

// Mật khẩu vào trang web (đổi được ngay trên trang web)
const char* WEB_USER = "admin";
const char* WEB_PASS_MACDINH = "12345678";
String webPass;

// Ngày nghỉ lễ, Tết: không báo thức
bool holidayOn = true;          // bật/tắt trên web
String extraDays = "";          // ngày nghỉ thêm do ba nhập (mỗi dòng 1 ngày hoặc 1 khoảng)

#define I2S_LRC    7
#define I2S_BCLK  15
#define I2S_DOUT   6
#define PIN_WALL   5   // nút: GPIO5 và GND
#ifdef RGB_BUILTIN
  #define PIN_LED RGB_BUILTIN
#else
  #define PIN_LED 48
#endif

const char* FILE_NHAC  = "/nhac.mp3";
const char* FILE_GIONG = "/giong.mp3";

const uint32_t VOICE_AFTER_MS = 180000;  // sau 3 phút chưa bấm -> giọng nhắc
const uint32_t AUTO_OFF_MS    = 900000;  // kêu tối đa 15 phút
const uint8_t  VOL_START      = 12;      // âm lượng bắt đầu (0-21)
const uint32_t VOL_STEP_MS    = 10000;   // tăng 1 nấc mỗi 10 giây

// ====== BIẾN ======
Audio audio;
WebServer server(80);
Preferences prefs;
File upFile;

struct Alarm { uint8_t on, h, m; };
Alarm alarms[7];          // 0=CN, 1=T2 ... 6=T7
uint8_t maxVol = 18;      // âm lượng tối đa (0-21)

bool ringing = false;
const char* curFile = nullptr;
uint8_t curVol = 0;
uint32_t ringStartMs = 0, lastVolStepMs = 0;
long lastFiredKey = -1;

const char* TEN_THU[7] = {"Chủ nhật","Thứ 2","Thứ 3","Thứ 4","Thứ 5","Thứ 6","Thứ 7"};

// ====== LƯU / ĐỌC CÀI ĐẶT ======
void loadSettings() {
  prefs.begin("baothuc", true);
  size_t n = prefs.getBytes("alarms", alarms, sizeof(alarms));
  maxVol = prefs.getUChar("vol", 18);
  wifiSsid = prefs.getString("ssid", "");
  wifiPass = prefs.getString("pass", "");
  webPass  = prefs.getString("wpass", WEB_PASS_MACDINH);
  holidayOn = prefs.getBool("hol", true);
  extraDays = prefs.getString("extra", "");
  prefs.end();
  if (n != sizeof(alarms)) {
    for (int i = 0; i < 7; i++) alarms[i] = { (uint8_t)(i != 0), 6, 0 };
  }
}

void saveSettings() {
  prefs.begin("baothuc", false);
  prefs.putBytes("alarms", alarms, sizeof(alarms));
  prefs.putUChar("vol", maxVol);
  prefs.putBool("hol", holidayOn);
  prefs.putString("extra", extraDays);
  prefs.end();
}

// ====== PHÁT NHẠC ======
void playFile(const char* path) {
  if (!FFat.exists(path)) path = FFat.exists(FILE_NHAC) ? FILE_NHAC : FILE_GIONG;
  if (!FFat.exists(path)) { Serial.println("Chua co file MP3!"); curFile = nullptr; return; }
  curFile = path;
  audio.connecttoFS(FFat, path);
}

void startRing() {
  ringing = true;
  ringStartMs = lastVolStepMs = millis();
  curVol = 21;                        // luôn kêu to hết cỡ (21 = mức cao nhất)
  audio.setVolume(curVol);
  playFile(FILE_NHAC);
  Serial.println("Bat dau keu");
}

void turnOff() {
  ringing = false;
  audio.stopSong();
  digitalWrite(PIN_LED, LOW);
  Serial.println("Tat chuong");
}

void updateRinging() {
  if (!ringing) return;
  uint32_t elapsed = millis() - ringStartMs;
  digitalWrite(PIN_LED, (millis() / 300) % 2);

  if (curFile == FILE_NHAC && elapsed > VOICE_AFTER_MS && FFat.exists(FILE_GIONG)) {
    audio.stopSong();
    curVol = 21;
    audio.setVolume(curVol);
    playFile(FILE_GIONG);
    Serial.println("Chuyen sang giong nhac");
  }
  if (elapsed < VOICE_AFTER_MS && millis() - lastVolStepMs > VOL_STEP_MS && curVol < maxVol) {
    lastVolStepMs = millis();                 // to dần
    audio.setVolume(++curVol);
  }
  if (curFile && !audio.isRunning()) playFile(curFile);   // hết bài -> phát lại
  if (elapsed > AUTO_OFF_MS) turnOff();
}

// ====== NÚT ======
void handleButton() {
  static uint32_t since = 0;
  static bool fired = false;
  if (digitalRead(PIN_WALL) == LOW) {
    if (since == 0) since = millis();
    if (!fired && millis() - since > 80) {
      fired = true;
      if (ringing) turnOff();
    }
  } else {
    since = 0;
    fired = false;
  }
}

// ====== LỊCH ÂM & NGÀY NGHỈ LỄ, TẾT VIỆT NAM ======
// Thuật toán đổi dương lịch -> âm lịch của Hồ Ngọc Đức, múi giờ +7 (lịch Việt Nam)
long jdFromDate(int dd, int mm, int yy) {
  int a = (14 - mm) / 12; int y = yy + 4800 - a; int m = mm + 12 * a - 3;
  return dd + (153 * m + 2) / 5 + 365L * y + y / 4 - y / 100 + y / 400 - 32045;
}
long newMoonDay(int k) {
  double T = k / 1236.85, T2 = T * T, T3 = T2 * T, dr = PI / 180;
  double J = 2415020.75933 + 29.53058868 * k + 0.0001178 * T2 - 0.000000155 * T3;
  J += 0.00033 * sin((166.56 + 132.87 * T - 0.009173 * T2) * dr);
  double M = 359.2242 + 29.10535608 * k - 0.0000333 * T2 - 0.00000347 * T3;
  double Mp = 306.0253 + 385.81691806 * k + 0.0107306 * T2 + 0.00001236 * T3;
  double F = 21.2964 + 390.67050646 * k - 0.0016528 * T2 - 0.00000239 * T3;
  double C = (0.1734 - 0.000393 * T) * sin(M * dr) + 0.0021 * sin(2 * dr * M);
  C = C - 0.4068 * sin(Mp * dr) + 0.0161 * sin(dr * 2 * Mp) - 0.0004 * sin(dr * 3 * Mp);
  C = C + 0.0104 * sin(dr * 2 * F) - 0.0051 * sin(dr * (M + Mp));
  C = C - 0.0074 * sin(dr * (M - Mp)) + 0.0004 * sin(dr * (2 * F + M));
  C = C - 0.0004 * sin(dr * (2 * F - M)) - 0.0006 * sin(dr * (2 * F + Mp));
  C = C + 0.0010 * sin(dr * (2 * F - Mp)) + 0.0005 * sin(dr * (2 * Mp + M));
  double dt = (T < -11) ? 0.001 + 0.000839 * T + 0.0002261 * T2 - 0.00000845 * T3 - 0.000000081 * T * T3
                        : -0.000278 + 0.000265 * T + 0.000262 * T2;
  return (long)floor(J + C - dt + 0.5 + 7.0 / 24);
}
int sunLongitude(long jdn) {
  double T = (jdn - 2451545.5 - 7.0 / 24) / 36525, T2 = T * T, dr = PI / 180;
  double M = 357.52910 + 35999.05030 * T - 0.0001559 * T2 - 0.00000048 * T * T2;
  double L0 = 280.46645 + 36000.76983 * T + 0.0003032 * T2;
  double DL = (1.914600 - 0.004817 * T - 0.000014 * T2) * sin(dr * M)
            + (0.019993 - 0.000101 * T) * sin(dr * 2 * M) + 0.000290 * sin(dr * 3 * M);
  double L = (L0 + DL) * dr;
  L = L - PI * 2 * floor(L / (PI * 2));
  return (int)(L / PI * 6);
}
long lunarMonth11(int yy) {
  long off = jdFromDate(31, 12, yy) - 2415021;
  int k = (int)floor(off / 29.530588853);
  long nm = newMoonDay(k);
  if (sunLongitude(nm) >= 9) nm = newMoonDay(k - 1);
  return nm;
}
int leapMonthOffset(long a11) {
  int k = (int)floor((a11 - 2415021.076998695) / 29.530588853 + 0.5);
  int last, i = 1, arc = sunLongitude(newMoonDay(k + i));
  do { last = arc; i++; arc = sunLongitude(newMoonDay(k + i)); } while (arc != last && i < 14);
  return i - 1;
}
// Trả về ngày, tháng âm lịch và cờ tháng nhuận
void solarToLunar(int dd, int mm, int yy, int &ld, int &lm, bool &leap) {
  long day = jdFromDate(dd, mm, yy);
  int k = (int)floor((day - 2415021.076998695) / 29.530588853);
  long ms = newMoonDay(k + 1);
  if (ms > day) ms = newMoonDay(k);
  long a11 = lunarMonth11(yy), b11 = a11;
  if (a11 >= ms) a11 = lunarMonth11(yy - 1); else b11 = lunarMonth11(yy + 1);
  ld = day - ms + 1;
  int diff = (int)((ms - a11) / 29);
  leap = false; lm = diff + 11;
  if (b11 - a11 > 365) {
    int lo = leapMonthOffset(a11);
    if (diff >= lo) { lm = diff + 10; if (diff == lo) leap = true; }
  }
  if (lm > 12) lm -= 12;
}

// Ngày nghỉ do ba nhập trên web: mỗi dòng "dd/mm/yyyy" hoặc "dd/mm/yyyy-dd/mm/yyyy"
long parseDMY(const String &s) {
  int d, m, y;
  if (sscanf(s.c_str(), "%d/%d/%d", &d, &m, &y) == 3 && y > 2000 && m >= 1 && m <= 12 && d >= 1 && d <= 31)
    return jdFromDate(d, m, y);
  return -1;
}
bool inExtraDays(long jdn) {
  int start = 0;
  while (start < (int)extraDays.length()) {
    int nl = extraDays.indexOf('\n', start);
    if (nl < 0) nl = extraDays.length();
    String line = extraDays.substring(start, nl); line.trim();
    start = nl + 1;
    if (!line.length()) continue;
    int dash = line.indexOf('-');
    long a = parseDMY(dash < 0 ? line : line.substring(0, dash));
    long b = dash < 0 ? a : parseDMY(line.substring(dash + 1));
    if (a > 0 && b > 0 && jdn >= a && jdn <= b) return true;
  }
  return false;
}

// Trả về tên ngày nghỉ, hoặc "" nếu là ngày thường
String holidayName(int d, int m, int y) {
  if (d == 1 && m == 1) return "Tết Dương lịch";
  if (d == 30 && m == 4) return "Giải phóng miền Nam";
  if (d == 1 && m == 5) return "Quốc tế Lao động";
  if (d == 2 && m == 9) return "Quốc khánh";
  if (d == 27 && m == 7 && y >= 2027) return "Ngày Thương binh, liệt sĩ";
  if (d == 24 && m == 11 && y >= 2026) return "Ngày Văn hóa Việt Nam";
  // Lịch nghỉ chính thức từng năm (nghỉ bù, ngày liền kề Quốc khánh)
  if (y == 2027 && ((d == 3 && m == 5) || (d == 3 && m == 9))) return "Nghỉ bù / liền kề";
  int ld, lm; bool leap;
  solarToLunar(d, m, y, ld, lm, leap);
  if (!leap && ((lm == 12 && ld >= 28) || (lm == 1 && ld <= 5))) return "Tết Nguyên đán";
  if (!leap && lm == 3 && ld == 10) return "Giỗ Tổ Hùng Vương";
  if (inExtraDays(jdFromDate(d, m, y))) return "Ngày nghỉ thêm";
  return "";
}

// Danh sách vài ngày nghỉ sắp tới để hiện trên web
String upcomingHolidays(int count) {
  struct tm t;
  if (!getLocalTime(&t, 0)) return "Chưa có giờ";
  time_t now = mktime(&t);
  String out;
  int found = 0;
  for (int i = 0; i < 400 && found < count; i++) {
    time_t x = now + (time_t)i * 86400;
    struct tm dt; localtime_r(&x, &dt);
    String n = holidayName(dt.tm_mday, dt.tm_mon + 1, dt.tm_year + 1900);
    if (n.length()) {
      char buf[16]; snprintf(buf, sizeof(buf), "%02d/%02d/%04d", dt.tm_mday, dt.tm_mon + 1, dt.tm_year + 1900);
      out += String(buf) + ": " + n + "<br>";
      found++;
    }
  }
  return out.length() ? out : "Không có";
}

// ====== KIỂM TRA GIỜ ======
void checkAlarm() {
  struct tm t;
  if (!getLocalTime(&t, 0)) return;
  long key = (long)t.tm_yday * 1440 + t.tm_hour * 60 + t.tm_min;
  Alarm& a = alarms[t.tm_wday];
  if (a.on && t.tm_hour == a.h && t.tm_min == a.m && key != lastFiredKey && !ringing) {
    lastFiredKey = key;
    if (holidayOn) {
      String n = holidayName(t.tm_mday, t.tm_mon + 1, t.tm_year + 1900);
      if (n.length()) { Serial.println("Hom nay nghi (" + n + "), khong bao thuc"); return; }
    }
    startRing();
  }
}

// ====== TRANG WEB ======
String two(int v) { return v < 10 ? "0" + String(v) : String(v); }

String htmlEsc(String s) {
  s.replace("&", "&amp;"); s.replace("<", "&lt;"); s.replace("'", "&#39;"); s.replace("\"", "&quot;");
  return s;
}

String fileInfo(const char* path) {
  if (!FFat.exists(path)) return "<span style='color:red'>chưa có</span>";
  File f = FFat.open(path);
  String s = String(f.size() / 1024) + " KB";
  f.close();
  return s;
}

void handleRoot() {
  struct tm t;
  String now = getLocalTime(&t, 0)
    ? String(TEN_THU[t.tm_wday]) + " " + two(t.tm_hour) + ":" + two(t.tm_min)
    : "Chưa lấy được giờ";

  String h = F("<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>Báo thức</title><style>"
    "body{font-family:sans-serif;max-width:420px;margin:auto;padding:12px}"
    "tr td{padding:6px}input[type=time]{font-size:18px}"
    "button{font-size:17px;padding:10px 14px;margin:6px 4px 0 0}"
    "fieldset{margin-top:14px;border-radius:8px}"
    "</style></head><body><h2>⏰ Báo thức cho con</h2>");
  h += "<p>Giờ máy: <b>" + now + "</b><br>Trạng thái: <b>" +
       String(ringing ? "ĐANG KÊU" : "Chờ") + "</b><br>WiFi: <b>" +
       (WiFi.status() == WL_CONNECTED ? htmlEsc(wifiSsid) : String("chưa kết nối")) + "</b></p>"
       "<button onclick=\"fetch('/settime',{method:'POST',headers:{'Content-Type':"
       "'application/x-www-form-urlencoded'},body:'t='+Math.floor(Date.now()/1000)})"
       ".then(()=>location.reload())\">Lấy giờ từ điện thoại</button>";

  h += "<form method='POST' action='/save'><table>";
  for (int i = 1; i <= 7; i++) {
    int d = i % 7;
    h += "<tr><td><label><input type='checkbox' name='on" + String(d) + "'" +
         (alarms[d].on ? " checked" : "") + "> " + TEN_THU[d] + "</label></td>"
         "<td><input type='time' name='t" + String(d) + "' value='" +
         two(alarms[d].h) + ":" + two(alarms[d].m) + "'></td></tr>";
  }
  h += "</table><p>Âm lượng: <b>to hết cỡ</b></p>"
       "<p><label><input type='checkbox' name='hol'" + String(holidayOn ? " checked" : "") +
       "> <b>Không báo vào ngày nghỉ lễ, Tết</b></label><br>"
       "<span style='font-size:13px'>Tự tính theo lịch Việt Nam: Tết Dương lịch, Tết Nguyên đán "
       "(28 tháng Chạp đến mùng 5), Giỗ Tổ, 30/4, 1/5, 27/7, 2/9, 24/11.</span></p>"
       "<p>Ngày nghỉ thêm (nghỉ bù, nghỉ hè, trường cho nghỉ...):<br>"
       "<textarea name='extra' rows='3' style='width:95%;font-size:16px' "
       "placeholder='Mỗi dòng 1 ngày hoặc 1 khoảng, ví dụ:&#10;03/05/2027&#10;01/06/2027-15/08/2027'>" +
       htmlEsc(extraDays) + "</textarea></p>"
       "<p style='font-size:13px'><b>Ngày nghỉ sắp tới:</b><br>" + upcomingHolidays(5) + "</p>"
       "<button type='submit'>Lưu</button></form>"
       "<form method='POST' action='/test' style='display:inline'><button>Thử chuông</button></form>"
       "<form method='POST' action='/off' style='display:inline'><button>Tắt</button></form>";

  // ---- Gõ chữ, loa đọc lên ----
  h += "<fieldset><legend>Nói qua loa</legend>"
       "<form method='POST' action='/speak'>"
       "<textarea id='tt' name='t' maxlength='200' rows='3' style='width:95%;font-size:17px' "
       "placeholder='Gõ câu muốn loa đọc...'></textarea><br>"
       "<button type='button' onclick=\"tt.value='Con ơi dậy đi học thôi'\">Dậy đi học</button>"
       "<button type='button' onclick=\"tt.value='Con xuống ăn cơm nhé'\">Ăn cơm</button>"
       "<button type='button' onclick=\"tt.value='Đến giờ đi ngủ rồi con'\">Đi ngủ</button>"
       "<p>Âm lượng: <select name='v' style='font-size:17px'>"
       "<option value='10'>Nhỏ</option><option value='15' selected>Vừa</option>"
       "<option value='21'>To</option></select> "
       "<button type='submit' style='background:#0a7cff;color:#fff;border:0;border-radius:8px'>Đọc</button></p>"
       "</form>";
  if (WiFi.status() != WL_CONNECTED)
    h += "<p style='color:red;font-size:13px'>Cần WiFi nhà có Internet mới đọc được.</p>";
  h += "</fieldset>";

  h += "<fieldset><legend>File âm thanh (MP3)</legend>"
       "<p>Nhạc báo thức: " + fileInfo(FILE_NHAC) + "</p>"
       "<form method='POST' action='/up1' enctype='multipart/form-data'>"
       "<input type='file' name='f' accept='.mp3,audio/mpeg'><button>Tải lên</button></form>"
       "<p>Giọng nhắc: " + fileInfo(FILE_GIONG) + "</p>"
       "<form method='POST' action='/up2' enctype='multipart/form-data'>"
       "<input type='file' name='f' accept='.mp3,audio/mpeg'><button>Tải lên</button></form>"
       "<p style='font-size:13px'>Còn trống: " + String((FFat.totalBytes() - FFat.usedBytes()) / 1024) +
       " KB</p></fieldset>";

  h += "<fieldset><legend>WiFi nhà</legend>"
       "<form method='POST' action='/wifi'>"
       "<p>Tên WiFi:<br><input name='s' value='" + htmlEsc(wifiSsid) + "' style='width:95%;font-size:16px'></p>"
       "<p>Mật khẩu:<br><input name='p' type='password' style='width:95%;font-size:16px'></p>"
       "<button>Lưu và khởi động lại</button></form>"
       "<p style='font-size:13px'>Không vào được WiFi nhà, mạch tự phát WiFi tên <b>" +
       String(AP_NAME) + "</b>, mật khẩu <b>" + String(AP_PASS) + "</b>.</p>"
       "</fieldset>"
       "<fieldset><legend>Cập nhật code</legend>"
       "<p>Phiên bản đang chạy: <b>v" + String(FW_VERSION) + "</b><br>"
       "<span style='font-size:13px'>Lần kiểm tra gần nhất: " + otaMsg + "</span></p>"
       "<form method='POST' action='/checkupdate'><button>Kiểm tra cập nhật ngay</button></form>"
       "<p style='font-size:13px'>Hoặc tải file .bin lên bằng tay:</p>"
       "<form method='POST' action='/update' enctype='multipart/form-data'>"
       "<input type='file' name='f' accept='.bin'><button>Cập nhật</button></form>"
       "<p style='font-size:13px'>Chọn file <b>bao_thuc_con.ino.bin</b>. Chờ khoảng 1 phút, mạch tự khởi động lại.</p>"
       "</fieldset>"
       "<fieldset><legend>Mật khẩu trang web</legend>"
       "<form method='POST' action='/webpass'>"
       "<p>Mật khẩu mới:<br><input name='p1' type='password' style='width:95%;font-size:16px'></p>"
       "<p>Nhập lại:<br><input name='p2' type='password' style='width:95%;font-size:16px'></p>"
       "<button>Đổi mật khẩu</button></form>"
       "<p style='font-size:13px'>Tên đăng nhập: <b>admin</b>. Quên mật khẩu: giữ nút trên hộp, "
       "bấm RST (hoặc rút cắm điện), giữ tiếp 3 giây → mật khẩu về <b>12345678</b>.</p>"
       "</fieldset></body></html>";
  server.send(200, "text/html; charset=utf-8", h);
}

void redirectHome() { server.sendHeader("Location", "/"); server.send(303); }

// ====== MẬT KHẨU TRANG WEB ======
// Khi mạch đang phát WiFi riêng BaoThuc thì không hỏi (WiFi đó đã có mật khẩu)
bool authOK() { return apMode || server.authenticate(WEB_USER, webPass.c_str()); }

bool needAuth() {
  if (authOK()) return false;
  server.requestAuthentication(BASIC_AUTH, "BaoThuc", "Sai mat khau");
  return true;
}

// ====== CẬP NHẬT TỰ ĐỘNG TỪ GITHUB ======
// GitHub tự biên dịch code thành file .bin và đăng lên mục Releases.
// Mạch đọc version.txt; nếu số lớn hơn FW_VERSION thì tải .bin về và tự cập nhật.

String ghUrl(const char* file) {
  return String("https://github.com/") + GH_OWNER + "/" + GH_REPO +
         "/releases/latest/download/" + file;
}

int fetchRemoteVersion() {
  WiFiClientSecure client;
  client.setInsecure();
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
  if (WiFi.status() != WL_CONNECTED) { otaMsg = "Không có Internet"; return; }
  if (ringing) { otaMsg = "Đang báo thức, để lần sau"; return; }
  int rv = fetchRemoteVersion();
  Serial.printf("Kiem tra cap nhat: may v%d, GitHub v%d\n", FW_VERSION, rv);
  if (rv < 0)            { otaMsg = "Không đọc được bản mới trên GitHub"; return; }
  if (rv <= FW_VERSION)  { otaMsg = "Đang là bản mới nhất"; return; }

  otaMsg = "Đang tải bản v" + String(rv) + "...";
  audio.stopSong();
  WiFiClientSecure client;
  client.setInsecure();
  httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  httpUpdate.rebootOnUpdate(true);           // xong thì tự khởi động lại
  t_httpUpdate_return r = httpUpdate.update(client, ghUrl("bao_thuc_con.ino.bin"));
  if (r == HTTP_UPDATE_FAILED) {
    otaMsg = "Lỗi cập nhật: " + httpUpdate.getLastErrorString();
    Serial.println(otaMsg);
  }
}

void handleCheckUpdate() {
  otaCheckPending = true;                    // làm trong loop() sau khi trả trang
  server.send(200, "text/html; charset=utf-8",
    "<meta charset='utf-8'><meta name='viewport' content='width=device-width'>"
    "<meta http-equiv='refresh' content='60;url=/'>"
    "<p style='font-family:sans-serif'>Đang kiểm tra bản mới trên GitHub...<br>"
    "Nếu có bản mới, mạch sẽ tự cập nhật và khởi động lại (khoảng 1 phút).<br>"
    "Trang sẽ tự quay về sau 60 giây.</p>");
}

void handleWebPass() {
  String p1 = server.arg("p1"), p2 = server.arg("p2");
  String msg;
  if (p1.length() < 4)      msg = "Mật khẩu phải có ít nhất 4 ký tự.";
  else if (p1 != p2)        msg = "Hai lần nhập không giống nhau.";
  else {
    webPass = p1;
    prefs.begin("baothuc", false);
    prefs.putString("wpass", webPass);
    prefs.end();
    msg = "Đã đổi mật khẩu. Trình duyệt sẽ hỏi lại mật khẩu mới.";
  }
  server.send(200, "text/html; charset=utf-8",
    "<meta charset='utf-8'><meta name='viewport' content='width=device-width'>"
    "<p style='font-family:sans-serif'>" + msg + "</p><p><a href='/'>Về trang chính</a></p>");
}

// Gõ chữ trên điện thoại -> loa đọc bằng giọng tiếng Việt (Google, cần Internet)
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

void handleSetTime() {               // lấy giờ từ trình duyệt điện thoại
  long epoch = server.arg("t").toInt();
  if (epoch > 1700000000) {
    struct timeval tv = { epoch, 0 };
    settimeofday(&tv, nullptr);
    Serial.println("Da lay gio tu dien thoai");
  }
  server.send(200, "text/plain", "OK");
}

// ====== CẬP NHẬT CODE QUA WEB (OTA) ======
bool otaAllowed = false;

void handleOtaUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    otaAllowed = authOK();                       // phải đăng nhập đúng mật khẩu
    if (!otaAllowed) { Serial.println("OTA: chua dang nhap"); return; }
    if (ringing) turnOff();
    Serial.println("OTA: bat dau cap nhat");
    Update.begin(UPDATE_SIZE_UNKNOWN);
  } else if (!otaAllowed) {
    return;
  } else if (up.status == UPLOAD_FILE_WRITE) {
    Update.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END) {
    Update.end(true);
    Serial.printf("OTA: xong %u byte\n", up.totalSize);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    Update.abort();
  }
}

void handleOtaDone() {
  bool ok = otaAllowed && !Update.hasError() && Update.isFinished();
  server.send(200, "text/html; charset=utf-8",
    String("<meta charset='utf-8'><meta name='viewport' content='width=device-width'>"
           "<p style='font-family:sans-serif'>") +
    (ok ? "Cập nhật xong. Mạch đang khởi động lại, chờ 30 giây rồi mở lại trang."
        : (otaAllowed ? "Lỗi cập nhật: kiểm tra đúng file .bin chưa." : "Sai mật khẩu.")) +
    "</p><p><a href='/'>Về trang chính</a></p>");
  if (ok) { delay(1500); ESP.restart(); }
}

void handleWifi() {
  prefs.begin("baothuc", false);
  prefs.putString("ssid", server.arg("s"));
  prefs.putString("pass", server.arg("p"));
  prefs.end();
  server.send(200, "text/html; charset=utf-8",
    "<meta charset='utf-8'><meta name='viewport' content='width=device-width'>"
    "<p style='font-family:sans-serif'>Đã lưu. Mạch đang khởi động lại...<br>"
    "Điện thoại chuyển về WiFi nhà rồi mở <b>http://baothuc.local</b></p>");
  delay(1500);
  ESP.restart();
}

void handleSave() {
  for (int d = 0; d < 7; d++) {
    alarms[d].on = server.hasArg("on" + String(d));
    String v = server.arg("t" + String(d));
    if (v.length() >= 5) { alarms[d].h = v.substring(0, 2).toInt(); alarms[d].m = v.substring(3, 5).toInt(); }
  }
  if (server.hasArg("vol")) maxVol = constrain(server.arg("vol").toInt(), 5, 21);
  holidayOn = server.hasArg("hol");
  extraDays = server.arg("extra");
  extraDays.replace("\r", "");
  if (extraDays.length() > 600) extraDays = extraDays.substring(0, 600);
  saveSettings();
  redirectHome();
}

bool uploadAllowed = false;

void handleUploadTo(const char* path) {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    uploadAllowed = authOK();
    if (!uploadAllowed) return;
  }
  if (!uploadAllowed) return;
  if (up.status == UPLOAD_FILE_START) {
    if (ringing) turnOff();
    upFile = FFat.open(path, FILE_WRITE);
    Serial.printf("Dang tai %s\n", path);
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (upFile) upFile.write(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END || up.status == UPLOAD_FILE_ABORTED) {
    if (upFile) upFile.close();
    Serial.printf("Xong, %u byte\n", up.totalSize);
  }
}

// ====== WIFI RIÊNG CỦA MẠCH ======
void startAP() {
  WiFi.mode(wifiSsid.length() ? WIFI_AP_STA : WIFI_AP);  // vẫn thử lại WiFi nhà nếu đã cài
  WiFi.softAP(AP_NAME, AP_PASS);
  dns.start(53, "*", WiFi.softAPIP());
  apMode = true;
  Serial.println("Phat WiFi rieng: " + String(AP_NAME) + "  -> mo http://192.168.4.1");
}

// ====== KHỞI ĐỘNG ======
void setup() {
  Serial.begin(115200);
  pinMode(PIN_WALL, INPUT_PULLUP);
  pinMode(PIN_LED, OUTPUT);
  loadSettings();

  // Giữ nút trên hộp lúc khởi động 3 giây -> mật khẩu trang web về mặc định
  uint32_t t0 = millis();
  while (digitalRead(PIN_WALL) == LOW && millis() - t0 < 3000) delay(10);
  if (millis() - t0 >= 3000) {
    webPass = WEB_PASS_MACDINH;
    prefs.begin("baothuc", false);
    prefs.putString("wpass", webPass);
    prefs.end();
    Serial.println("Da dat lai mat khau trang web ve 12345678");
  }

  if (!FFat.begin(true)) Serial.println("Loi bo nho FFat: kiem tra Partition Scheme");

  audio.setPinout(I2S_BCLK, I2S_LRC, I2S_DOUT);
  audio.setVolume(VOL_START);

  WiFi.setSleep(false);
  if (wifiSsid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
    Serial.print("Dang ket noi WiFi");
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) { delay(500); Serial.print("."); }
    Serial.println();
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("IP: " + WiFi.localIP().toString());
  } else {
    startAP();
  }

  configTzTime("ICT-7", "pool.ntp.org", "time.google.com");
  MDNS.begin("baothuc");

  // Mọi trang đều phải đăng nhập (trừ khi đang phát WiFi riêng BaoThuc)
  server.on("/",        []() { if (needAuth()) return; handleRoot(); });
  server.on("/save",    HTTP_POST, []() { if (needAuth()) return; handleSave(); });
  server.on("/test",    HTTP_POST, []() { if (needAuth()) return; startRing(); redirectHome(); });
  server.on("/off",     HTTP_POST, []() { if (needAuth()) return; turnOff(); redirectHome(); });
  server.on("/speak",   HTTP_POST, []() { if (needAuth()) return; handleSpeak(); });
  server.on("/settime", HTTP_POST, []() { if (needAuth()) return; handleSetTime(); });
  server.on("/wifi",    HTTP_POST, []() { if (needAuth()) return; handleWifi(); });
  server.on("/webpass", HTTP_POST, []() { if (needAuth()) return; handleWebPass(); });
  server.on("/checkupdate", HTTP_POST, []() { if (needAuth()) return; handleCheckUpdate(); });
  server.on("/update",  HTTP_POST, []() { if (needAuth()) return; handleOtaDone(); }, handleOtaUpload);
  server.on("/up1",     HTTP_POST, []() { if (needAuth()) return; redirectHome(); },
            []() { handleUploadTo(FILE_NHAC); });
  server.on("/up2",     HTTP_POST, []() { if (needAuth()) return; redirectHome(); },
            []() { handleUploadTo(FILE_GIONG); });
  server.onNotFound(redirectHome);   // điện thoại tự mở trang cài đặt khi nối WiFi BaoThuc
  server.begin();
}

void loop() {
  audio.loop();
  server.handleClient();
  handleButton();
  checkAlarm();
  updateRinging();

  if (apMode) dns.processNextRequest();

  // Cập nhật từ GitHub: chỉ khi bấm nút "Kiểm tra cập nhật ngay" trên web
  if (otaCheckPending) { otaCheckPending = false; checkOnlineUpdate(); }

  // đã cài WiFi nhà nhưng đang mất kết nối: thử lại mỗi 60s
  static uint32_t lastTry = 0;
  if (wifiSsid.length() && WiFi.status() != WL_CONNECTED && millis() - lastTry > 60000) {
    lastTry = millis();
    WiFi.begin(wifiSsid.c_str(), wifiPass.c_str());
  }
  // vào lại được WiFi nhà thì tắt WiFi riêng
  if (apMode && wifiSsid.length() && WiFi.status() == WL_CONNECTED) {
    dns.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    apMode = false;
    Serial.println("Da vao WiFi nha, IP: " + WiFi.localIP().toString());
  }
  struct tm t;
  if (!ringing) digitalWrite(PIN_LED, getLocalTime(&t, 0) ? LOW : (millis() / 1000) % 2);
}

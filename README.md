# Báo thức cho con — ESP32-S3

Mạch báo thức độc lập (không liên quan robot Baby): ESP32-S3 + MAX98357A + loa + 1 nút tắt.

## Cập nhật tự động
1. Sửa code trong `bao_thuc_con/bao_thuc_con.ino` và **tăng `FW_VERSION`**.
2. Đẩy lên nhánh `main` → GitHub Actions tự biên dịch và đăng bản mới lên **Releases**
   (file `bao_thuc_con.ino.bin` + `version.txt`).
3. Mạch tự kiểm tra lúc **9:00 sáng** mỗi ngày (dời 9:30 nếu trùng giờ báo),
   hoặc ba bấm **Kiểm tra cập nhật ngay** trên trang web.

## Tài khoản (từ v4)
- Ba: `admin`, mật khẩu tạm mặc định → bắt buộc đổi ở lần đăng nhập đầu.
- Con: `kienky`.
- Quên mật khẩu ba: giữ nút **BOOT** trên bo 5 giây.
- Mã ntfy và Ping URL healthchecks nhập trên trang của ba, **không** để trong code.

## Đấu dây
| MAX98357A | ESP32-S3 |
|---|---|
| DIN | GPIO6 |
| LRC | GPIO7 |
| BCLK | GPIO15 |
| Vin | 5V |
| GND | GND |
| SD, GAIN | để trống |

Nút nhấn nhả: GPIO5 và GND.

## Cài đặt biên dịch
Gói esp32 3.3.12, thư viện ESP32-audioI2S 3.4.7, board ESP32S3 Dev Module,
USB CDC On Boot Enabled, Flash 16MB, Partition 16M Flash (3MB APP/9.9MB FATFS), PSRAM OPI.

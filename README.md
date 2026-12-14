# irrigation-node

Hệ thống tưới cây tự động theo độ ẩm đất dùng ESP32 (đồ án nhúng, tên sản phẩm chưa đặt).

- Đo ẩm đất bằng 2 đầu dò điện dung qua ADS1115, đo nhiệt độ/độ ẩm không khí (SHT40) và ánh sáng (BH1750).
- Điều khiển bơm qua MOSFET (PWM khởi động mềm), đo dòng bơm bằng INA219 để phát hiện **chạy khô** và **kẹt bơm**.
- Tưới theo xung và ngấm (pulse & soak), có ngân sách nước theo ngày, khóa lỗi, chế độ cục bộ khi mất mạng.
- Ngưỡng thích nghi theo VPD và tự học độ lợi của bơm (lớp firmware).
- MQTT (telemetry, lệnh), OTA, log CSV trong bộ nhớ ESP32.

## Cấu trúc

```
lib/irr_core/     Lõi điều khiển bằng C thuần, thiết kế theo MISRA C:2012 (không phụ thuộc phần cứng)
platform/esp32/   Firmware Arduino/PlatformIO (C++), ngoài phạm vi MISRA
test/             Kiểm thử lõi trên máy tính
tools/misra/      Script kiểm tra MISRA bằng cppcheck
docs/misra/       Hồ sơ phạm vi và ngoại lệ MISRA
```

## Chạy kiểm thử lõi trên máy tính

```bash
make test      # kiểm thử đơn vị
make strict    # biên dịch với cảnh báo là lỗi
make misra     # cppcheck + MISRA addon (cần cài cppcheck)
```

## Nạp firmware

1. Sao chép `include/secrets.h.example` thành `include/secrets.h` và điền WiFi, MQTT, mật khẩu OTA. **Không commit file này.**
2. Mở bằng VS Code + PlatformIO, chọn môi trường `esp32dev`, bấm Upload.
3. Mở Serial Monitor (115200). Phải thấy dòng `# ADS=1 INA=1 SHT=1 BH1750=1`.

## Nối dây tóm tắt

| Khối | Nối |
|---|---|
| I2C | SDA = GPIO21, SCL = GPIO22 (ADS1115 0x48, INA219 0x40, SHT40 0x44, BH1750 0x23) |
| Đầu dò ẩm đất | ADS1115 A0, A1 (qua lọc RC 1 kΩ + 100 nF) |
| Bơm | GPIO26 -> 220 Ω -> cổng MOSFET logic-level (kèm 10 kΩ xuống GND); diode flyback song song bơm |
| Đo dòng bơm | INA219 VIN+ / VIN- nối tiếp đường dương của bơm |
| Phao mực nước (tuỳ chọn) | GPIO27 <-> GND, đặt `USE_LEVEL = true` |

Chỉ dùng bơm điện áp thấp (5-12 V) trên breadboard. Không đưa điện 220 V lên breadboard.

## Lệnh MQTT (topic `irr/<DEVICE_ID>/cmd`)

```json
{"cmd":"water"}                              // tưới thử một xung
{"cmd":"clear"}                              // xóa lỗi đã khóa (dry_run, stall)
{"cmd":"cal","ch":0,"point":"dry"}           // hiệu chuẩn đầu dò 0, điểm khô
{"cmd":"cal","ch":0,"point":"wet"}           // hiệu chuẩn đầu dò 0, điểm ướt
{"cmd":"cal_pump"}                           // đo dòng định mức (bơm phải ngâm trong nước)
{"cmd":"set","low":35,"high":60,"kvpd":3}    // chỉnh ngưỡng
```

Telemetry: `irr/<DEVICE_ID>/telemetry` (mỗi 10 giây), trạng thái: `irr/<DEVICE_ID>/status`.

## Trạng thái

Lõi C: biên dịch sạch với `-Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror`, kiểm thử đơn vị đạt,
cppcheck MISRA addon không còn vi phạm ngoài ngoại lệ DEV-001.
Firmware ESP32: chưa được kiểm chứng trên phần cứng. Xem `docs/misra/GEP.md` về giới hạn tuyên bố MISRA.

## Giấy phép

MIT (xem `LICENSE`). Dự án chỉ tham khảo ý tưởng từ OpenSprinkler (GPL), không sao chép mã nguồn.

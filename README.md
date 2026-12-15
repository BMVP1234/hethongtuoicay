

Hệ thống tưới cây tự động theo độ ẩm đất dùng ESP32 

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

## Nối dây 

| Khối | Nối |
|---|---|
| I2C | SDA = GPIO21, SCL = GPIO22 (ADS1115 0x48, INA219 0x40, SHT40 0x44, BH1750 0x23) |
| Đầu dò ẩm đất | ADS1115 A0, A1 (qua lọc RC 1 kΩ + 100 nF) |
| Bơm | GPIO26 -> 220 Ω -> cổng MOSFET logic-level (kèm 10 kΩ xuống GND); diode flyback song song bơm |
| Đo dòng bơm | INA219 VIN+ / VIN- nối tiếp đường dương của bơm |
| Phao mực nước (tuỳ chọn) | GPIO27 <-> GND, đặt `USE_LEVEL = true` |

Chỉ dùng bơm điện áp thấp (5-12 V) trên breadboard. Không đưa điện 220 V lên breadboard.

## Build firmware

Sao chép `include/secrets.h.example` thành `include/secrets.h`, điền cấu hình
thiết bị, rồi chạy `pio run -e esp32dev`. Có thể dùng cấu hình mẫu để kiểm tra build
trước khi nối phần cứng.

Trên Windows, nếu Xtensa GCC báo `CreateProcess: No such file or directory`
khi build từ đường dẫn dài, hãy dùng đường dẫn ngắn hơn cho checkout và
`PLATFORMIO_CORE_DIR`, chẳng hạn qua ổ đĩa ánh xạ bằng `subst`.

## Lệnh MQTT (topic `irr/<DEVICE_ID>/cmd`)

```json
{"cmd":"water"}                              // tưới thử một xung
{"cmd":"clear"}                              // xóa lỗi đã khóa (dry_run, stall)
{"cmd":"cal","ch":0,"point":"dry"}           // hiệu chuẩn đầu dò 0, điểm khô
{"cmd":"cal","ch":0,"point":"wet"}           // hiệu chuẩn đầu dò 0, điểm ướt
{"cmd":"cal_pump"}                           // đo dòng định mức trong một xung có bảo vệ
{"cmd":"set","low":35,"high":60,"kvpd":3}    // chỉnh ngưỡng
```

Telemetry gửi qua `irr/<DEVICE_ID>/telemetry` khoảng 10 giây một lần, giữa các xung
bơm. Trạng thái kết nối nằm ở `irr/<DEVICE_ID>/status`.

INA219 phải khởi tạo được thì firmware mới bật bơm. Khi hiệu chuẩn dòng, đặt bơm
trong nước và để bơm ở trạng thái chờ. Xung hiệu chuẩn áp dụng giới hạn dòng hiện
tại. Nếu hai đầu dò lệch hơn 25 điểm phần trăm, bộ điều khiển dừng tưới cho tới
khi số đo hợp lệ trở lại. Một đầu dò còn tốt vẫn có thể điều khiển tưới.

Firmware giữ ngân sách bơm trong NVS và trừ trước thời lượng mỗi xung. Khi chưa
có đồng hồ hợp lệ, thiết bị tiếp tục dùng số dư đã lưu. Lần đồng bộ giờ đầu tiên
gán ngân sách chưa có ngày cho ngày hiện tại. Sau đó, ngân sách được cấp lại khi
đồng hồ xác nhận đã sang ngày mới. Ngân sách còn dưới hai giây sẽ không bắt đầu
xung mới.

## Trạng thái

CI chạy kiểm thử lõi, biên dịch C với cảnh báo là lỗi, chạy cppcheck và build
firmware ESP32. Cần đo tín hiệu PWM trên bo thật để nghiệm thu thời gian tắt bơm
khi broker ngắt kết nối, phao đổi trạng thái hoặc thiết bị khởi động lại.

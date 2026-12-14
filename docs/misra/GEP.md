# MISRA - Phạm vi, chính sách và ngoại lệ

## Phạm vi
- Chuẩn áp dụng: MISRA C:2012 (C99), kiểm tra bằng cppcheck + addon `misra.py`.
- Trong phạm vi: `lib/irr_core/` (lõi điều khiển bằng C thuần, không phụ thuộc phần cứng).
- Ngoài phạm vi: `platform/` (C++/Arduino, dùng thư viện bên thứ ba có cấp phát động), `test/`.
- Tuyên bố: lõi được **thiết kế theo hướng dẫn MISRA C:2012** và kiểm tra bằng công cụ mã nguồn mở.
  Đây không phải tuyên bố tuân thủ chính thức theo MISRA Compliance.

## Chính sách
- Quy tắc Required: không vi phạm nếu không có ngoại lệ được ghi tại đây.
- Quy tắc Advisory: cố gắng tuân thủ; vi phạm phải có ghi chú.
- Biên dịch bằng gcc `-std=c99 -Wall -Wextra -Wpedantic -Wconversion -Wshadow -Werror`.

## Giới hạn công cụ
- Addon của cppcheck không kiểm hết các quy tắc MISRA và không thay thế công cụ thương mại.
- Văn bản quy tắc MISRA có bản quyền, không đưa vào repo (`tools/misra/misra_rules.txt` bị bỏ qua khi commit).

## Ngoại lệ
| ID | Quy tắc | Vị trí | Lý do | Biện pháp |
|----|---------|--------|-------|-----------|
| DEV-001 | 8.7 (Advisory) | `irr_init`, `irr_step`, `irr_new_day`, `irr_clear_fault` | Là API công khai, được gọi từ `platform/` và `test/`; cppcheck phân tích riêng thư viện nên báo nhầm | Không rủi ro: hàm cần liên kết ngoài. Hàm nội bộ đều khai báo `static` |

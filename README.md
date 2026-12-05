# Bot HEXUDON - Procon PTIT

Bot C++17 tham gia thi đấu Procon: tối ưu lộ trình Pareto theo năng lượng, mô phỏng (simulator) kiểm chứng nước đi, phân công toàn đội bằng Beam Search & Branch and Bound (B&B), hỗ trợ kết nối mạng WinHTTP/HTTPS Relay.

---

##  Hướng dẫn biên dịch và thi đấu

### 1. Cài đặt và cấu hình Token
Mở file [`.env`](.env) và điền token API do ban tổ chức cấp:
```env
HEXUDON_TOKEN=TOKEN_API_CUA_BAN
```

Thay `TOKEN_API_CUA_BAN` bằng token API thật của đội trước khi chạy bot.

### 2. Biên dịch bot
Cài [MSYS2](https://www.msys2.org/) và mở môi trường **UCRT64**. Trong cửa sổ UCRT64, cài trình biên dịch C++:
```bash
pacman -S mingw-w64-ucrt-x86_64-gcc
```
Thêm `C:\msys64\ucrt64\bin` vào `PATH` của PowerShell (nếu cài MSYS2 ở vị trí mặc định), rồi kiểm tra bằng `g++ --version`. Sau đó chạy lệnh biên dịch:
```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

Gói GCC ở trên đủ để biên dịch và chạy bot. Nếu muốn debug bằng breakpoint, cài thêm [GDB](https://packages.msys2.org/packages/mingw-w64-ucrt-x86_64-gdb) trong cửa sổ UCRT64:
```bash
pacman -S mingw-w64-ucrt-x86_64-gdb
```
`build.ps1` đã bật cờ `-g` để tạo thông tin debug.

### 3. Nối bot vào trận đấu
Sau khi tạo trận trên server PTIT, chạy lệnh sau để bot tự động vào trận:
```powershell
powershell -ExecutionPolicy Bypass -File .\run_ptit.ps1 -Match '<mã-trận>'
```

**Khi thi thật:** lấy địa chỉ HTTPS gốc do ban tổ chức công bố và truyền bằng `-Origin`:
```powershell
powershell -ExecutionPolicy Bypass -File .\run_ptit.ps1 -Match '<mã-trận>' -Origin 'https://<dia-chi-may-chu-thi>'
```

Mặc định bot thử WinHTTP trước; nếu WinHTTP của Windows gặp lỗi TLS phù hợp, bot chuyển sang Python relay. Dùng `-Transport relay` để bỏ bước thử WinHTTP và vào relay ngay:

```powershell
powershell -ExecutionPolicy Bypass -File .\run_ptit.ps1 -Match '<mã-trận>' -Transport relay
```

Bạn cũng có thể truyền token trực tiếp qua `-Token` thay vì sửa `.env`:

```powershell
powershell -ExecutionPolicy Bypass -File .\run_ptit.ps1 -Match '<mã-trận>' -Token 'TOKEN_API_CUA_BAN'
```

---

##  Cấu trúc thư mục

```text
HexaUdon/
├── include/              # Header khai báo các module C++
│   ├── io/               # Đọc/ghi và serialize JSON
│   ├── map/              # Bản đồ lục giác, chi phí di chuyển
│   ├── model/            # Model dữ liệu (Agent, Route, Score, Traffic...)
│   ├── solver/           # Thuật toán (FastPlanner, Router, RouteMaster, TeamPlanner...)
│   ├── transport/        # Giao tiếp HTTP client / WinHTTP
│   └── GameState.hpp     # Trạng thái ngày thi đấu
├── src/                  # Mã nguồn thực thi logic bot
│   ├── io/               # Triển khai bộ parse/serialize JSON
│   ├── map/              # Triển khai xử lý tọa độ, hướng đi, địa hình
│   ├── solver/           # Triển khai thuật toán và bộ mô phỏng
│   ├── transport/        # Triển khai WinHTTP và vòng đời trận đấu (HttpRunner)
│   └── main.cpp          # Điểm khởi đầu chương trình
├── third_party/          # Thư viện ngoài (nlohmann/json.hpp)
├── tools/                # Công cụ phụ trợ (https_relay.py, http_probe.cpp)
├── build/                # File thực thi và object nhị phân (HexaUdon.exe, http_probe.exe, .o)
├── telemetry/            # Nhật ký tự động từng trận đấu (setup, events, kết quả, nước đi)
├── .env                  # Cấu hình Token thi đấu PTIT
├── build.ps1             # Script biên dịch tự động siêu tốc
├── run_ptit.ps1          # Launcher tự động kết nối máy chủ thi đấu
└── README.md             # Hướng dẫn sử dụng
```

---

##  Nhật ký trận đấu (Telemetry)

Sau mỗi trận, bot tự động lưu log chi tiết vào thư mục `telemetry/<mã-trận>/`:
* `setup.json`: Cấu hình bản đồ, vị trí xe ban đầu và kho hàng.
* `result.json`: Điểm số và bảng xếp hạng chung cuộc từ server.
* `summary.json`: Tổng kết kết quả thi đấu và số ngày nộp thành công.
* `roles.json`: Đội hình xe tuần tra / tiếp tế được chọn.
* `registration.json`: Thời điểm nhận setup, `startsAt`, ngân sách chọn đội hình và kết quả assignment.
* `events.jsonl`: Các request GET/POST, thời điểm gửi/nhận, status, lỗi và phản hồi; không ghi Authorization header/token.
* `launch.json`: Đường dẫn tới log khởi động tương ứng trong `telemetry/_launches/`.
* `days/`: Trạng thái bản đồ và nước đi nộp lên server từng ngày.

> **Lưu ý:** Nếu chạy lại cùng một mã trận, log mới sẽ tự động lưu riêng vào `runs/<run-id>/` để không ghi đè dữ liệu cũ.

`telemetry/_launches/<mã-trận>-<id>/launcher.jsonl` ghi các bước khởi động và thăm dò mạng; `relay.jsonl` xuất hiện khi dùng HTTPS relay. Các thời điểm Unix trong log là giờ máy chạy bot.

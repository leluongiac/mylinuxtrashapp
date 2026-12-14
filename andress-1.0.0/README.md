# andress (Android + Compress)

Công cụ nén tệp tin `.apk` (Android Application Package) với **tỷ lệ nén cao nhất** cho định dạng APK cài đặt trực tiếp trên Android, sử dụng động cơ **C11 Optimal DP Deflate** chuẩn **Zopfli** kết hợp căn lề `zipalign` và ký lại chữ ký số **APK Signature Scheme v1 + v2**.

## Tính năng chính

- **Tỷ lệ nén tối đa, giải nén nhanh như ZIP**: Tạo luồng **RFC 1951 Deflate** hợp lệ 100% bằng quy hoạch động tìm đường đi bit ngắn nhất qua nhiều vòng lặp (*iterative entropy modeling*) và cây Huffman giới hạn 15-bit (*Package-Merge*). Android giải nén ở tốc độ gốc của `zlib`/`libziparchive`.
- **Ghi đè an toàn mặc định**: Chỉ cần truyền đúng một tham số tệp tin `.apk` đầu vào (`andress app.apk`). Quá trình nén ghi ra tệp tin tạm rồi mới thay thế nguyên tử (`os.replace`), đảm bảo tệp tin gốc không bị hỏng nếu có lỗi xảy ra. Hỗ trợ `-o <PATH>` để lưu sang tên mới.
- **Chế độ `--fullsucmanh`**: Tự động đo số nhân CPU và dung lượng RAM của máy để cấu hình mức nén có tỷ lệ nén cao nhất (`--mode ultra`, tối đa số luồng và số vòng lặp Zopfli DP phù hợp phần cứng).
- **Tối ưu ảnh PNG không mất dữ liệu**: Tự động nén lại khối `IDAT` của tệp tin `.png` bằng động cơ Deflate tối ưu.
- **Tự động `zipalign` & Ký lại APK (v1 + v2)**: Luôn giữ `resources.arsc` không nén (`STORED`) và căn lề 4-byte (4096-byte cho `.so` không nén), đồng thời ký lại JAR v1 (`META-INF/`) và `APK Sig Block 42` v2.
- **An toàn bộ nhớ tuyệt đối**: Động cơ C11 đã được kiểm chứng không cảnh báo với `-Werror` (`-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion`) và vượt qua kiểm thử **ASan** + **UBSan** (`-fsanitize=undefined -fsanitize=bounds-strict`).

## Yêu cầu hệ thống

- `python3` (3.10+)
- Thư viện Python `cryptography` (`python3-cryptography`)
- `gcc` (khuyên dùng để biên dịch động cơ C11; nếu thiếu sẽ tự lùi về `zlib -9`)

## Cài đặt trên mọi Linux distro

```sh
chmod +x install.sh uninstall.sh
./install.sh          # Cài vào ~/.local (không cần root) hoặc /usr/local (nếu chạy với sudo)
```

Cài đặt thư viện phụ thuộc (nếu thiếu):
- **Debian / Ubuntu**: `sudo apt update && sudo apt install -y python3 python3-cryptography gcc`
- **Fedora / RHEL**: `sudo dnf install -y python3 python3-cryptography gcc`
- **Arch / Manjaro**: `sudo pacman -S --needed python python-cryptography gcc`
- **openSUSE**: `sudo zypper install -y python3 python3-cryptography gcc`
- **Alpine Linux**: `sudo apk add python3 py3-cryptography gcc musl-dev`

## Cách sử dụng

```sh
# Nén và ghi đè trực tiếp tệp tin app.apk (chế độ safe mặc định)
andress app.apk

# Nén app.apk và lưu sang tệp tin mới app-compressed.apk
andress app.apk -o app-compressed.apk

# Tự động đo cấu hình máy (CPU/RAM) để nén với tỷ lệ cao nhất
andress app.apk --fullsucmanh

# Tùy chỉnh chế độ ultra, 30 vòng lặp Zopfli DP và 4 luồng
andress app.apk -o app-ultra.apk --mode ultra -i 30 -j 4

# Nén và ký lại bằng khóa/chứng chỉ PEM riêng
andress app.apk --key release.key.pem --cert release.cert.pem
```

### Tùy chọn dòng lệnh

| Tham số | Mô tả | Mặc định |
| :--- | :--- | :--- |
| `input_apk` | Đường dẫn tệp tin `.apk` đầu vào | *(Bắt buộc)* |
| `-o`, `--output <PATH>` | Đường dẫn tệp tin `.apk` đầu ra | Ghi đè `input_apk` |
| `--mode {safe,ultra}` | Chế độ nén an toàn hoặc tối đa | `safe` |
| `--fullsucmanh` | Tự động tối ưu theo CPU/RAM để đạt tỷ lệ nén cao nhất | Tắt |
| `-i`, `--iterations` | Số vòng lặp tối ưu Zopfli DP | `15` |
| `-j`, `--jobs` | Số luồng xử lý song song | Số CPU |
| `--key <PEM>` | Tệp tin khóa riêng RSA (`<PEM>`) | Tự tạo RSA-2048 |
| `--cert <PEM>` | Tệp tin chứng chỉ X.509 (`<PEM>`) | Tự tạo |
| `-v`, `--version` | Hiển thị phiên bản | — |

## Chạy Unit Test

```sh
python3 -m unittest -v test_andress.py
```

## Gỡ cài đặt

```sh
./uninstall.sh                 # Tự động gỡ từ ~/.local hoặc /usr/local
./uninstall.sh --purge-cache   # Xóa thêm bộ nhớ đệm ~/.cache/andress
```

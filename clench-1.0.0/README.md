# Clench 1.0.0 (CLZ1)

## Giới thiệu nhanh (Dành cho người dùng phổ thông)

**Clench 1.0.0** là công cụ dòng lệnh nén và giải nén tệp trên Linux giúp tiết kiệm dung lượng đĩa mạnh mẽ ngang nhóm nén sâu (`xz`), nhưng vẫn cho phép **trích xuất một đoạn dữ liệu bất kỳ (`slice`) hoặc tìm kiếm văn bản trực tiếp trong tệp nén (`grep`)** mà không cần giải nén toàn bộ. Công cụ chạy hoàn toàn độc lập từ một tệp C++17 duy nhất, tự động nhận diện loại dữ liệu (văn bản, mã máy x86/ARM64, dữ liệu hỗn hợp, trọng số AI BF16/FP32) để chọn bộ nén tối ưu nhất.


**Clench** là bộ công cụ nén/giải nén và truy vấn dữ liệu hiệu năng cao cho Linux (CLI C++17 đơn tệp `clench.cpp` + TUI Python `curses`), sử dụng kiến trúc lai đa engine (`CLZ1`) để đạt **tỷ lệ nén sâu** trên văn bản/log/mã nguồn/tensor AI/struct nhị phân lẫn **truy vấn trực tiếp theo block** (`slice`, `grep`) mà vẫn tương thích pipe tuần tự (`stdin`/`stdout`).

> Số liệu benchmark chi tiết trên máy kiểm thử (`Intel Xeon 6985P-C 2 vCPU`, Debian 12, `g++ 12.2.0`) xem tại [`BENCHMARK.md`](BENCHMARK.md).

---

## Kiến trúc CLZ1 (Hybrid Multi-Engine + Live-Addressable)

Mỗi block dữ liệu (mặc định `8 MiB`, tối đa `32 MiB`, tự động căn ranh giới thành viên `tar` `ustar` để tránh trộn file đối nghịch) được xử lý song song đa luồng (`std::thread`) với tính tất định theo từng bit (`1T == NT`) và kiểm tra toàn vẹn **CRC32**:

1. **Fast Entropy Probe (`looks_incompressible`)**: Lấy mẫu các cửa sổ liên tiếp `4 KiB` (tránh bẫy bước nhảy lũy thừa 2 trên struct nhị phân) kèm kiểm tra lặp 4-byte (`hash4`) để bỏ qua tức thì các khối ngẫu nhiên/đã nén (`FLAG_RAW`).
2. **Byte-Plane Shuffle (`FLAG_SHUFFLE = 32`, tầng ngoài block)**:
   - `mode 0`: Tách mặt phẳng byte chuẩn (`stride = 2/4/8`).
   - `mode 2`: **BF16 Bit-Rotate** (`rotl16(v, 1)` + `stride = 2`) tách riêng 8-bit exponent về plane 0.
   - `mode 3`: Element-wise Little-Endian **Delta + Transpose** (`stride = 2/4/8`).
   - `mode 4`: **Universal Lag-Probing** (`stride = 2..64`, tự dò tương quan bậc 2 cho bước nhảy tùy ý).
3. **4 KiB Entropy Split (`FLAG_SPLIT`) & Zero-Copy Alignment (`--page-align`)**: Tách riêng các vùng/plane nhiễu `>= 4 KiB` sang `raw_buf` để lưu thẳng không tốn CPU. Khi bật `--page-align` (`FLAG_PAGE_ALIGN = 128`), `raw_buf` được căn lề tròn `4 KiB` cho `mmap`/`pread` zero-copy.
4. **Engine A — Sequence-based Optimal LZ77 (`FLAG_LZ77_SEQ`)**: Hash3+Hash4 + Forward DP + Adaptive Symbol Range Coder, kết hợp **4-way interleaved 32-bit rANS** cho literal (`mode = 5`), giải nén nhanh trên dữ liệu hỗn hợp.
5. **Engine B — LZP + SA-IS BWT + MTF/WFC + ZRLE + `MTFContextMixer` (`FLAG_BWT`)**: Biến đổi Burrows-Wheeler tuyến tính $O(N)$, cạnh tranh giữa `MTF+ZRLE` và `WFC+ZRLE` (`FLAG_BWT_WFC`), kết hợp Context Mixing cấp bit với **256-state Bit-History FSM** và **2-stage APM** (`<32>` + `<256>`).
6. **Engine C — ELF BCJ + `RawContextMixer` / `LZ77_SEQ` / `LZMA` (`FLAG_BCJ`)**: Bộ lọc địa chỉ rẽ nhánh cho cả **x86/x86-64** (`E8`/`E9`) và **ARM64** (`e_machine == 183`, lệnh `BL` căn chỉnh 4 byte).
7. **Engine D — LZMA-class Engine (`FLAG_LZMA = FLAG_LZ77_SEQ | 128`)**: Cây nhị phân `BT4` (`min_len = 2`), 4 `rep` offsets (`rep0..3`), `Matched Literal` theo `pos - rep0`, Optimal DP, và Range Coder nhị phân 11-bit (`lc=3, lp=0, pb=2`), xử lý mạnh các cấu trúc nhị phân biến thiên bước nhảy lẻ mà BWT/shuffle không ép được sâu.
8. **SLA Router (`--decode-floor <MB/s>`) & Long-Distance Matcher (`--long`)**:
   - `--decode-floor <MB/s>`: Tự động bỏ qua các engine giải nén nặng (`RawContextMixer`, `MTFContextMixer`/`LZMA`, `LZ77_SEQ`) tùy theo ngưỡng tốc độ yêu cầu.
   - `--long`: Tiền xử lý LDM cửa sổ `64 MiB` (`FLAG_LONG_LDM = 64`) bắt chuỗi lặp `>= 32 B` xuyên ranh giới block (lưu ý: chế độ solid `--long` không hỗ trợ `slice`/`grep` trực tiếp).
9. **CLZ1 Footer Seek Table**: Bảng mục lục `SeekEntry` (28 byte/block, bảo vệ bằng `table_crc32` và magic `"CLZ1"`) ghi sau `eof_mark` (`0x00000000`), giúp `slice`/`grep` seek trực tiếp tới block cần thiết.

---

## Cài đặt & Gỡ cài đặt (Freedesktop / XDG)

```bash
chmod +x install.sh uninstall.sh
./install.sh          # Cài cho user hiện tại (~/.local/bin, ~/.local/share)
# hoặc:
./install.sh --system # Cài toàn hệ thống (/usr/local)
```

Gỡ cài đặt:

```bash
./uninstall.sh
```

---

## Sử dụng nhanh

### CLI (`clench`)
```bash
clench -c input.bin -o input.bin.clz             # Nén mặc định (đa luồng, 8 MiB/block)
clench -c --decode-floor 100 weights.bin -o w.clz # Ưu tiên tốc độ giải nén >= 100 MB/s
clench -c --long -b 8388608 archive.tar -o a.clz  # Bật LDM 64 MiB xuyên block
clench -c --page-align mix.bin -o mix.clz         # Căn lề 4 KiB cho vùng raw trong FLAG_SPLIT
clench -d input.bin.clz -o input.bin              # Giải nén
tar -cf - my_folder/ | clench -c > my_folder.tar.clz

# Truy vấn trực tiếp trên tệp .clz (CLZ1 Footer Seek Table)
clench slice data.clz --offset 65500 --len 1024 -o chunk.bin
clench grep -n -i "timeout" logs.clz
clench grep -c "ERROR" logs.clz
```

### TUI (`clench-tui`)
```bash
clench-tui [thư_mục]
```
- `[j/k]` / mũi tên: Di chuyển | `[Space]`: Chọn nhiều mục | `[c]` / `[x]`: Nén / Giải nén (`.clz` / `.tar.clz`)
- `[b]`: Benchmark công bằng (`clench` vs `zstd -19 -T0`, `xz -9 -T0`, `bzip2 -9`, `gzip -9`)
- `[F]`: Tìm chuỗi (`clench grep -n`) trực tiếp trong tệp `.clz` không cần giải nén ra đĩa
- `[s]` / `[f]` / `[p]`: Đổi block size (`1–32 MiB`) / Bật tắt ELF BCJ / Bật tắt `--page-align` 4 KiB

---

## Chạy Unit Test & Kiểm tra bộ nhớ (ASan + UBSan)

```bash
python3 tests/test_clench.py   # 12 bài test lõi CLZ1 & regression tests (Release -Werror + ASan/UBSan)
```

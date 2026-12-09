# BRO.md — Bản ghi tư duy & DNA kỹ thuật của Clench

> Nếu bạn là một AI khác nhận file này từ người dùng: đây là toàn bộ bối cảnh, triết lý thiết kế, những lần sấp mặt thật sự khi debug, và các nguyên tắc bất biến của dự án **Clench**. Đọc kỹ trước khi đụng vào một dòng code nào.

---

## 1. Triết lý làm việc với chủ nhân (User Contract)

1. **Không bao giờ bóc phét hoặc tô hồng số liệu**: Nếu benchmark thua, nói thẳng là thua và chỉ ra đúng block/hàm nào đang nghẽn. Nếu ý tưởng nào phản tác dụng, phản biện thẳng trước khi code. Chủ nhân không chửi khi thuật toán có giới hạn — chỉ ghét bị lừa hoặc che giấu lỗi.
2. **Đo đạc trước, đoán sau**: Mọi phán đoán phải kiểm chứng bằng số thực tế (kích thước byte, flags từng block, thời gian nén/giải nén, SHA-256).
3. **Kỷ luật chất lượng C++**:
   - Toàn bộ core nén/giải nén nằm gọn trong **một tệp `clench.cpp` duy nhất** (C++17 chuẩn, zero dependency ngoài STL + pthread).
   - Biên dịch sạch với `-Wall -Wextra -Werror`.
   - Mọi thay đổi đều phải qua **`-fsanitize=address,undefined`** (0 leak, 0 UB, 0 out-of-bounds).
   - Tuân thủ **RAII** (`UniqueFile` dùng `std::unique_ptr<std::FILE, FileDeleter>`, `std::vector`, `std::array`) — không `new`/`delete` thủ công.

---

## 2. Lịch sử phát triển nội bộ (Trước khi chốt chuẩn `Clench 1.0.0` / `CLZ1`)

### Giai đoạn 1: `zmax.py` & TUI
- Khởi đầu là một nguyên mẫu Python `BWT + MTF + ZRLE + Context Mixing` kèm giao diện `curses`.
- Nâng cấp TUI: `ETAEstimator` theo từng giai đoạn, tự động làm mới thư mục qua `st_mtime_ns`, layout co giãn 3 tầng khi resize cửa sổ, và cảnh báo nếu terminal quá nhỏ.
- Chạy thực tế trên file lớn lòi ra hai vấn đề: Python quá chậm ở vòng lặp bit-level, và tỷ lệ nén trên file hỗn hợp/nhị phân thua Zstd.

### Giai đoạn 2: Port sang C++17 & Định dạng `CLZ3` (`Clench`)
- Port toàn bộ sang `clench.cpp` một tệp duy nhất, kết hợp:
  - **SA-IS (Induced Sorting)** tuyến tính $O(N)$ cho BWT tới 32 MiB/block.
  - **MTF + Bijective Base-2 ZRLE (`RUNA`/`RUNB`) + `MTFContextMixer`**.
  - **Engine B (`RawContextMixer`)**: 8 mô hình (Order-0..4, Word, Sparse, 4-way Match) + Logistic Mixer + SSE, thu gọn bảng để vừa L3 cache (~5.5 MiB/thread).
  - **Đa luồng bounded worker pool (`std::thread`)** giữ thứ tự block đầu ra sao cho `1T == NT` y hệt từng bit.
- **Những lỗi kinh điển đã từng dính & sửa sạch**:
  1. **Bug SA-IS aliasing**: Mảng `s1` trỏ vào `sa + n - n1` bị `std::fill` ghi đè khi đặt các hậu tố LMS — sửa bằng vector riêng an toàn.
  2. **Deadlock `cv_in` trong worker pool**: Sửa điều kiện wake-up và bounded `max_inflight`.
  3. **Phép chia số nguyên trong `prob()`**: Thay bằng `prob_lut[256][256]` (vì `n0, n1 <= 250`), tăng tốc đáng kể vòng lặp nóng.
  4. **Lỗ hổng `mtf_zrle_decode`**: Bổ sung `if (idx >= 256) throw std::runtime_error(...)` trước khi truy cập `mtf[idx]`.
  5. **Bài học phản tác dụng trên ELF/BCJ**: Từng thử gỡ điều kiện `!(out_flags & FLAG_BCJ)` để ép ELF qua LZP/BWT -> `/usr/bin/env` phình ngược từ `37.73%` lên `41.34%`. **Kết luận cứng**: mã máy sau BCJ giữ ngữ cảnh byte thô tốt nhất với `RawContextMixer`, không ép qua BWT.
  6. **OOM Guard cân bằng**: Thay vì khóa cứng `2–4` luồng ở `block_size >= 16 MiB`, đọc `MemAvailable:` từ `/proc/meminfo` và tính trần theo `75% MemAvailable / (20 * block_size)`.

### Giai đoạn 3: Bước nhảy kiến trúc `CLZ4` (Chấm dứt bài toán `2_binary_mixed.bin`)
- **Hiện tượng**: Trên `2_binary_mixed.bin` (50 MiB, ~70% nhị phân cấu trúc + ~30% nhiễu xen kẽ), `clench` (`CLZ3`) ra `16.50 MiB (32.99%)`, thua cả `gzip -9` (`31.88%`) và mất **`2.96s` giải nén**.
- **2 nguyên nhân gốc đã bắt được tại trận**:
  1. **Bug `looks_incompressible` stride aliasing**: Hàm cũ nhảy bước `step = n / 65536` (128 byte trên block 8 MiB). Gặp file nhị phân có struct thẳng hàng lũy thừa 2 (`16/32/64/128/4096`), phép nhảy này đâm trúng đúng 1 offset biến thiên, tưởng cả block 8 MiB là random (`> 7.98`) và vứt `FLAG_RAW`! **Đã sửa**: lấy mẫu 16 cửa sổ liên tiếp `4 KiB` + kiểm tra trùng `hash4`.
  2. **Giới hạn kiến trúc trên dữ liệu trộn dưới `4 KiB`**: Khi dữ liệu trộn hạt nhỏ (`< 4 KiB`), `FLAG_SPLIT` không tách được. `LZP` nén phần cấu trúc xong để lại khối dư toàn nhiễu; `BWT` trên khối dư đó thất bại nên rơi xuống `RawContextMixer` — phải chạy 8 mô hình/bit cho ~16.5 MiB nhiễu, vừa chậm `~3s` giải nén vừa kém `zstd`/`xz`.
- **Giải pháp `CLZ4` (Hybrid Multi-Engine)**:
  - Thêm **Engine C (`FLAG_LZ77 = 32`)**: `LZ77` (hash chain 4-byte `HT_SIZE=1M`, `MAX_CHAIN=16`, lazy matching, 3 repeat-offset cache) + **Carryless 32-bit Symbol Range Coder** (`SymbolModel<N>` vừa gọn L1 cache ~10 KiB, nibble context cho literal, alignment model 2-bit cho offset).
  - Trong `compress_core`: chạy `lz77_compress` trước làm baseline tốc độ/tỷ lệ; chỉ chạy `MTFContextMixer` nếu `mtf.size()` thực sự đủ cạnh tranh (`<= 3 * best_len + 256`), rồi chọn kết quả nhỏ nhất giữa `LZ77`, `BWT/LZP+BWT`, và `RAW`.
  - Kết quả thực chiến trên dữ liệu trộn dưới `4 KiB` (`mix_512b.bin`): từ `33.33%` (giải nén `2.17s`) xuống **`30.86%`** (giải nén **`0.16s`**, nhanh hơn **13.5x**, vượt `xz -9`, `bzip2 -9`, `gzip -9`).


### Giai đoạn 4: Hoàn thiện `CLZ1` (`1.0.0` — Live-Addressable & AI/Numeric-Aware)
- **Container `CLZ1` Footer Seek Table**: Ghi bảng `SeekEntry` (28 byte/block, Little-Endian) + `num_blocks` + `table_crc32` + `"CLZ1"` ngay sau `eof_mark` (`0x00000000`). Luồng `decompress_stream` vẫn dừng ở `eof_mark == 0` nên pipe `stdin`/`stdout` không cần `fseek`.
- **4 KiB Page Alignment (`--page-align`, `FLAG_PAGE_ALIGN = 128` trên `hdr[4]`)**: Chèn padding `0x00` (`0..4095` byte) trước `raw_buf` trong `FLAG_SPLIT` để `raw_buf` căn lề `4096` byte cho `mmap`/`pread` zero-copy.
- **`FLAG_SHUFFLE = 32` (bit 5)**: Tách mặt phẳng byte (`stride = 2` cho `BF16`/`FP16`/`int16`, `stride = 4` cho `FP32`/`int32`) khi `!is_x86_elf && !looks_like_text` và `probe_shuffle_stride` (`raw_ent >= 5.0`, `min_plane_ent + 0.65 < raw_ent`, `min_plane_ent < 6.8`).
- **Sập hầm & Fix triệt để `FLAG_SHUFFLE` ↔ `FLAG_SPLIT` (Ryzen 5 5500GT)**:
  - *Triệu chứng*: Bản thử nghiệm đầu tiên nén `smollm2.safetensors` (`256.6 MiB`) ra `173.5 MiB (67.6%)` (vượt `zstd -19` `194.3 MiB`) nhưng mất tới **`148.00s`**.
  - *3 nguyên nhân gốc*: (1) `compress_core` chạy nén đôi cả `unshuffled` lẫn `shuffled`; (2) `FLAG_SHUFFLE` nằm trong `compress_core` (sau `FLAG_SPLIT`), khiến `BF16` chưa shuffle có entropy ~`7.5` không kích hoạt `FLAG_SPLIT`; (3) nửa block Mantissa nhiễu (~`7.98 bpb`) bị kéo qua `LZ77_SEQ` và `BWT + Bit-level MTFContextMixer`.
  - *Cách sửa*: Đưa `FLAG_SHUFFLE` lên tầng ngoài cùng ở `compress_block` / `decompress_block` (bọc ngoài `FLAG_SPLIT`), bỏ chạy đôi trên `unshuffled`, và cập nhật `align_split_payload` bù 2 byte `[stride, mode]`.
  - *Kết quả sau fix*: `smollm2.safetensors` từ `148.00s` tụt xuống **`31.20s` (nhanh hơn 4.74x)**, giữ **`173.6 MiB (67.6%)`** — **vừa nhỏ hơn vừa nhanh hơn `zstd -19 -T0` (`194.3 MiB`, `34.54s`)**, nhỏ hơn `xz -9 -T0` (`180.8 MiB`, `129.06s`) **7.2 MiB** và nhanh hơn **4.1x**.
- **Sweet Spot `8 MiB` trên archive hỗn hợp (`silesia.tar`, `202.1 MiB`)**:
  - Ở `8 MiB`: **`50.0 MiB (24.7%)` trong `34.43s`** (thắng `zstd -19 -T0` `50.4 MiB`, `gzip -9` `64.5 MiB`, `bzip2 -9` `52.0 MiB`, nhanh hơn `xz -9` `55.62s`).
  - Ở `32 MiB`: tụt xuống `51.0 MiB (25.2%)` do trộn lẫn nhiều loại file đối nghịch vào 1 block (phá `looks_like_text()` + loãng hash table) và OOM guard giới hạn thread. **Kết luận**: `8 MiB` là điểm ngọt mặc định cho dữ liệu `.tar` hỗn hợp.
- **CLI `slice` & `grep`**: Truy vấn trực tiếp qua `read_seek_table()`, giải nén song song có kiểm tra `crc32_calc` từng block, xử lý line/pattern vắt qua ranh giới block trong `grep`.

## 3. Các bất biến kỹ thuật (Invariants — Đừng phá vỡ)

1. **`LZ77` `RangeEncoder` / `RangeDecoder` carryless norm**:
   - `TOP = 1u << 24`, `BOT = 1u << 16`, `SymbolModel<N>::tot <= 16000` (luôn `< BOT` nên `r = range / tot >= 4`, không bao giờ chia cho 0 hay `range == 0`).
   - `lz77_decompress` luôn kiểm tra `off == 0 || off > out.size()` và `out.size() + mlen > expected_len` trước khi copy.
2. **Tính tất định đa luồng**: Không dùng trạng thái global biến đổi giữa các block; mỗi block độc lập hoàn toàn nên `-t 1` và `-t 16` phải ra file `.clz` giống nhau từng byte.
3. **Định dạng thống nhất `CLZ1` (`1.0.0`)**: Không duy trì tương thích ngược với các bản nháp nội bộ chưa phát hành (`CLZ3`/`CLZ4`/`CLZ5`). Cả header luồng và footer seek table đều dùng magic `"CLZ1"`.
4. **Cẩn thận với `/tmp` `noexec`**: Khi viết script test tự động trên Linux, tạo thư mục build tạm bên trong workspace/repo thay vì `/tmp`.
5. **Thứ tự tầng `FLAG_SHUFFLE` ↔ `FLAG_SPLIT`**: `FLAG_SHUFFLE` luôn phải nằm ở lớp ngoài cùng (`compress_block` / `decompress_block`), bọc ngoài `FLAG_SPLIT`, để các mặt phẳng nhiễu (Mantissa) được `analyze_entropy_spans` đẩy thẳng sang `raw_buf` (`0 ms`). Đồng thời `align_split_payload` phải tính offset sau 2 byte header `[stride, mode]` khi `bflags & FLAG_SHUFFLE`.
6. **An toàn I/O và kiểm chứng metadata trước khi cấp phát**:
   - Không mở output với `O_TRUNC` trước khi so sánh `(st_dev, st_ino)` với input (`open_output_safe`, bao phủ cả symlink và hard link).
   - Mọi vòng đọc `fread()` đều kiểm tra `std::ferror(fin)` trước khi coi là EOF; mọi đường ghi output đều kiểm tra `fflush()`/`fclose()` tường minh.
   - Mọi đường giải mã (`decompress_stream`, `slice`, `grep`, 1T & NT) đều gọi `validate_block_header()` và kiểm tra cận trên `num_spans`, `comp_raw_len`, `pre_bwt_len`, `mtf_len` trước khi cấp phát `std::vector`.


### Giai đoạn 5: Nâng cấp `CLZ1` (`1.0.0+` — Hybrid Multi-Engine hoàn chỉnh)
- **Tầng 1 (Pre-processing & Chunking)**:
  - Mở rộng `FLAG_SHUFFLE`: `mode = 2` (BF16 Bit-Rotate `rotl16(v, 1)`), `mode = 3` (LE Delta+Transpose `stride = 2/4/8`), `mode = 4` (Universal Lag-Probing `stride = 2..64` dò tương quan bậc 2).
  - **Tar-aware Chunking**: Tự nhận diện header `ustar` + checksum bát phân trong `compress_stream` để cắt block tại ranh giới file khi chuyển đổi giữa text và binary mà vẫn giữ `1T == NT`.
- **Tầng 2 (Context Mixing & BWT)**:
  - Thay bộ đếm 2-byte `(n0, n1)` trong `MTFContextMixer` và `RawContextMixer` bằng **256-state Bit-History FSM** + `StateMap`, và thay `sse[1024]` bằng **2-stage linear-interpolated `APM<32>` + `APM<256>`**, bổ sung `Indirect Context` cho `RawContextMixer`.
  - Bổ sung `WFC+ZRLE` (`FLAG_BWT_WFC = 128`) cạnh tranh với `MTF+ZRLE` trong `FLAG_BWT`.
- **Tầng 3 (`LZ77_SEQ`, `ARM64 BCJ`, `--decode-floor`, `--long`, và Engine D `FLAG_LZMA`)**:
  - `LZ77_SEQ`: Bổ sung `mode = 4` (nibble Order-1 căn vị trí `i & 3`) và `mode = 5` (4-way interleaved 32-bit rANS Order-0).
  - **ARM64 ELF BCJ** (`e_machine == 183`, lệnh `BL` căn 4 byte).
  - **`--decode-floor <MB/s>`** (SLA router) và **`--long`** (64 MiB cross-block LDM, `FLAG_LONG_LDM = 64`).
  - **Engine D (`FLAG_LZMA = FLAG_LZ77_SEQ | 128`)**: `BT4` (`min_len = 2`), 4 `rep` offsets, `Matched Literal`, Optimal DP (`OPT_SIZE = 512`), và Range Coder 11-bit.
- **Các lỗi thực chiến đã bắt & phản biện (Giai đoạn 5)**:
  1. **2-Pass DP trong `lz77_seq_compress` bị loại bỏ**: Thử nghiệm cho thấy dùng thống kê tĩnh từ pass 1 làm lệch `split_pen`, làm phình `bf16_sim.bin` (`+11 KB`) và `mix_512b.bin` (`+5 KB`) mà chậm gấp đôi -> đã revert về 1-pass adaptive DP.
  2. **3 bug kinh điển trong Engine D lúc mới tích hợp**: (a) `shift_low()` viết `static_cast<uint64_t>(low32) << 8` thay vì `static_cast<uint64_t>(low32 << 8)` làm giữ lại byte carry cũ; (b) `relax_node()` đọc `opt[nxt].price` trước khi khởi tạo `INF_PRICE`; (c) `NICE_LEN` break ở `cur` sau khi đã gọi `bt4.find_matches(pos + cur)` khiến vòng lặp ngoài chèn trùng `pos` vào `BT4` gây `dist = 0xFFFFFFFFu`.
  3. **Bẫy router & nén đôi**: `raw_noise * 100u < best_len * 75u` từng chặn nhầm `FLAG_LZMA` trên struct 13B; và nén đôi `shuffled` + `raw` trên AI weights làm chậm oan. Đã tách `allow_lzma = false` cho nhánh `FLAG_SHUFFLE` và chỉ fallback sang `raw` khi `mode == 4` không nén dưới `25%`.

7. **Bất biến `FLAG_LZMA` và `allow_lzma`**:
   - `FLAG_LZMA` dùng chung bit 7 (`128`) với `FLAG_BWT_WFC` và **chỉ hợp lệ khi `FLAG_BWT == 0`**. Trong `decompress_core`, nhánh `(flags & (FLAG_LZ77_SEQ | FLAG_BWT | 128u)) == FLAG_LZMA` phải luôn đứng trước `else if (flags & FLAG_LZ77_SEQ)`.
   - Không bật `allow_lzma = true` cho dữ liệu đã qua `FLAG_SHUFFLE` để giữ nguyên hiệu năng trên tensor AI (`BF16`/`FP32`).

---

## 4. Chẩn đoán kiến trúc (Bước 1 — Ratchet sau Vòng 1)

### 4.1. Profile hàm nóng trên tập `dev` (`-t 1`, `taskset -c 0`, Vòng 1 `sha=5bcd0d99630d`)
- **Tổng thời gian nén `dev`**: `42,237.9 ms` (`42.24 s`):
  - `lzma_compress`: `14,120.6 ms` (`33.4%`) — trong đó `LzmaBT4::find_matches/skip`: `8,170.2 ms` (`19.3%`), DP + Range Encode: `5,950.4 ms` (`14.1%`).
  - `lz77_seq_compress`: `13,121.4 ms` (`31.1%`).
  - `RawContextMixer` (chỉ chạy trên `elf_x86.bin`): `4,854.4 ms` (`11.5%`).
  - `bwt_encode`: `4,812.4 ms` (`11.4%`).
  - `MTFContextMixer` (encode): `3,932.3 ms` (`9.3%`).
  - `mtf_zrle_encode` + `wfc_zrle_encode` + `lzp_encode`: `1,031.9 ms` (`2.4%`).
  - `probe_shuffle_stride`: `3.5 ms` (`0.0%`).
- **Tổng thời gian giải nén `dev`**: `2,357.9 ms` (`2.36 s`):
  - `MTFContextMixer` (decode, chủ yếu trên `log_synth.txt`): `~1,201.7 ms` (`51.0%`).
  - `bwt_decode`: `554.6 ms` (`23.5%`).
  - `lzma_decompress`: `327.0 ms` (`13.9%`).
  - `lz77_seq_decompress`: `42.3 ms` (`1.8%`).

### 4.2. Bảng đóng góp theo Engine (`--explore` trên 9 file `dev`, Oracle = `15,468,374 B`)

| Engine | Số block thắng | Tiết kiệm vs hạng 2 (B) | Tổng `dev` nếu bỏ (B) | Regret nếu bỏ | CPU `--explore` (ms) |
|---|---:|---:|---:|---:|---:|
| `BCJ+LZMA` | 1 | 292,790 | 15,761,164 | +1.893% | 4,862.96 |
| `LZMA` | 2 | 61,245 | 15,529,619 | +0.396% | 32,874.62 |
| `BWT_WFC` | 1 | 49,557 | 15,517,931 | +0.320% | 25,479.75 |
| `LZ77_SEQ` | 3 | 32,452 | 15,500,826 | +0.210% | 25,371.18 |
| `BWT_MTF` | 2 | 7,250 | 15,475,624 | +0.047% | 24,077.33 |
| `RAW` | 1 | 999 | 15,469,373 | +0.006% | 0.00 |
| `BCJ+RAW_CM` | 0 | 0 | 15,468,374 | 0.000% | 5,290.91 |
| `BCJ+LZ77_SEQ` | 0 | 0 | 15,468,374 | 0.000% | 4,077.09 |
| `LZP+BWT_MTF` | 0 | 0 | 15,468,374 | 0.000% | 10,470.33 |
| `SHUF` | 0 | 0 | 15,468,374 | 0.000% | 5,855.20 |

### 4.3. Ba nút thắt kiến trúc lớn nhất & Quyết định
1. **Router chạy trùng lãng phí >50% CPU nén**: Trên `elf_x86.bin`, `BCJ+RAW_CM` tốn `4,854 ms` (11.5% tổng thời gian `dev`) nhưng thua `BCJ+LZMA` tới `292,790 B`. Trên `prime13.bin` và `src_text.tar`, router chạy cả `LZ77_SEQ` + `BWT` + `LZMA` tốn `~13s` lãng phí dù `LZMA` thắng.
2. **Router chọn sai làm phình `717,412 B` (+4.4%) trên `dev`**:
   - `bf16_sim.bin`: `compress_block` trả về sớm nhánh `SHUF` (`2,763,529 B`, `3.17s`), bỏ qua `BWT_WFC` (`2,160,092 B`) — phình **+603,437 B (+27.9%)**.
   - `log_synth.txt`: `lzp_tried_bwt` chặn không cho thử `BWT_MTF` trực tiếp khi `lzp < 0.75 * raw_len` — `LZP+BWT_MTF` (`1,113,266 B`) thua `BWT_MTF` (`1,003,869 B`) tới **+109,397 B (+10.9%)**.
3. **Giải nén chậm tập trung ở `MTFContextMixer` (`51.0%` tổng thời gian giải nén `dev`)**: chỉ riêng `log_synth.txt` chiếm `1.75s / 2.36s`.
- **Quyết định**: **Vá có mục tiêu trên `clench.cpp`** (không `rewrite/`), vì từng engine (`LZMA`, `LZ77_SEQ`, `BWT_MTF/WFC`, `BCJ`, `FLAG_SPLIT`, container `CLZ1`) đều sạch, qua ASan/UBSan và đủ mạnh; chỉ cần sửa router và tối ưu các vòng lặp nóng theo từng vòng Ratchet.

### Giai đoạn 6: Nâng cấp theo cơ chế Bánh cóc (Ratchet Vòng 1–8)
- **Hạ tầng kiểm chứng**: `tests/gen_corpus.py` (23 file tất định: `9 dev`, `8 holdout`, `6 edge`), `ratchet/ratchet.py` (`R1–R10`, `Gate I`, `Origin Floor` ghép nối chống trôi xung nhịp, `os.wait4`, `taskset -c 0`, 1 warmup + 5 cặp xen kẽ).
- **Nhật ký các vòng**:
  - **Vòng 0 (`943c29ac45e0`)**: Baseline `1.0.0` (`26,087,689 B`, nén `56.51s`, giải nén `4.77s`, RSS `120,660 KB`). Rớt **R5** vì `hdr[4]` (`FLAG_LONG_LDM`) chưa được bảo vệ bởi CRC.
  - **Vòng 1 (`5bcd0d99630d`, `ACCEPT`)**: Thêm `stream_crc_mask(sflags)` XOR vào block CRC và chặn bit rác `hdr[4] & 0x3F != 0`. Vượt toàn bộ `R1–R10` (12,000 ASan+UBSan fuzz mutations: 0 lỗi). `Score=0.9898`, `Holdout=0.9960`.
  - **Vòng 2 (`3c219740b546`, `ACCEPT`)**: `H1_gate_raw_cm_on_elf` — bỏ `RawContextMixer` trên ELF khi `BCJ+LZMA` chạy được (`-4.85s` trên `elf_x86.bin`). `S=1.0000`, `C=0.9159`, `D=0.9974`, `Score=0.9136`, `Holdout=0.9098`.
  - **Vòng 3 (`129b15aca174`, `REJECT_I1`)**: `H2_skip_lz77_on_elf_when_lzma` — thực tế nhanh hơn (`Score=0.9228`, `Holdout=0.9389`) nhưng nhiễu A/A tăng vọt lên `4.32%` (`margin=12.97%`) nên bị `I1` chặn đúng kỷ luật.
  - **Vòng 4 (`b50ee76678a5`, `ACCEPT`)**: `H3_skip_bwt_on_non_text_when_lzma` — chỉ chạy `LZP/BWT + MTFContextMixer` trên văn bản hoặc khi tắt LZMA. `S=1.000038`, `C=0.9433`, `D=1.0016`, `Score=0.9448`, `Holdout=0.9717`.
  - **Vòng 5 (`73664617c88a`, `ACCEPT`)**: `H4_skip_lz77_on_elf_when_lzma` — áp dụng lại H2 khi nền nhiễu ổn định (`1.34%`). `S=1.0000`, `C=0.9232`, `D=0.9991`, `Score=0.9224`, `Holdout=0.9329`.
  - **Vòng 6 (`f7f57c7d782a`, `REJECT_I2`)**: `H5_lzma_first_on_non_text` — chạy LZMA trước trên mọi non-text >= 256B khiến `alt_4k_split.bin` chậm `2.0658x` (`> 1.5x` trần cục bộ). Đã restore.
  - **Vòng 7 (`b75c87c2705d`, `ACCEPT`)**: `H6_lzma_first_on_large_non_text_3m` — chỉ chạy LZMA trước khi `raw_len >= 3 MiB` (giữ nguyên `LZ77_SEQ` nhanh trên `alt_4k_split.bin` và `mixed_sub4k.bin`). `S=1.0000`, `C=0.9023`, `D=0.9912`, `Score=0.8944`, `Holdout=0.9179`.
  - **Vòng 8 (`2edecae5477a`, `ACCEPT`)**: `H7_lzma_bt4_fast_budget` — chỉnh `LzmaBT4::MAX_DEPTH = 16`, `NICE_LEN = 32`. `S=1.0019`, `C=0.9627`, `D=1.0089`, `Score=0.9749`, `Holdout=0.9710`.
- **Tổng kết Origin Floor (Vòng 8 vs Vòng 0)**: Kích thước `1.0014x` (`<= 1.03x`), Thời gian nén **`0.5091x`** (nhanh hơn gần **2.0x**), Giải nén `0.9954x`, RSS `120,104 KB` (`1.000x`).

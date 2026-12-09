# IDEA.md — Lộ trình nâng cấp cho Clench

## Đã hoàn thành trong bản hiện tại (`clench.cpp` / `CLZ1`)

1. **4-way Interleaved 32-bit rANS cho Literal (`LZ77_SEQ` `mode = 5`)**: Tăng tốc giải nén luồng literal không phụ thuộc chuỗi bit tuần tự.
2. **SLA-Driven Router (`--decode-floor <MB/s>`)**: Tự động bỏ qua `RawContextMixer` (`> 4 MB/s`), `MTFContextMixer` & `Engine D` (`> 20 MB/s`), hoặc `LZ77_SEQ` (`> 200 MB/s`) theo mục tiêu tốc độ giải nén.
3. **Mở rộng Pre-filters (`FLAG_SHUFFLE` & `ARM64 BCJ`)**:
   - `mode = 2`: BF16 Bit-Rotate (`rotl16(v, 1)` + transpose).
   - `mode = 3`: Element-wise LE Delta + transpose (`stride = 2/4/8`).
   - `mode = 4`: Universal Lag-Probing Delta + transpose (`stride = 2..64`).
   - **ARM64 ELF BCJ** (`e_machine == 183`, lệnh `BL`) bên cạnh x86/x86-64 BCJ.
   - **Tar-aware Chunking**: Tự cắt block ở ranh giới thành viên `ustar` khi chuyển giữa text và binary.
4. **Nâng cấp Context Mixing & BWT (`MTFContextMixer` / `RawContextMixer`)**: 256-state Bit-History FSM + 2-stage linear-interpolated `APM<32>` / `APM<256>` + `WFC+ZRLE` (`FLAG_BWT_WFC`).
5. **Cross-block Long-Distance Matcher (`--long`)**: Cửa sổ `64 MiB` (`FLAG_LONG_LDM = 64`) bắt lặp `>= 32 B` xuyên ranh giới block.
6. **Engine D kiểu LZMA (`FLAG_LZMA`)**: `BT4` (`min_len = 2`), 4 `rep` offsets, `Matched Literal`, Optimal DP, và Range Coder nhị phân 11-bit.

---

## Các hướng còn dang dở / có thể làm tiếp (Chưa triển khai)

1. **FM-Index Checkpoints nhúng trong `FLAG_BWT` (Zero-Decompression Grep)**:
   - Lưu kèm bảng đếm tích lũy `C[256]` + checkpoint `Occ` (mỗi 128/256 byte BWT) để `clench grep` định vị và đếm chuỗi con trong $O(|pattern|)$ **mà không cần chạy `bwt_decode()`**.

2. **Linux FUSE Read-Only Mount (`clench mount`) & Direct `mmap` Zero-Copy**:
   - Tận dụng `--page-align` (`FLAG_PAGE_ALIGN`) và `CLZ1` Footer Seek Table để mount trực tiếp `.clz` / `.tar.clz` / `.safetensors.clz` thành thư mục/tệp ảo chỉ đọc trên Linux, ánh xạ `raw_buf` 4 KiB bằng `pread`/`mmap` **zero-copy**.

3. **4-way Interleaved rANS cho luồng Sequence (`LZ77_SEQ`)**:
   - Hiện tại rANS 4 luồng mới áp dụng cho literal (`mode = 5`); phần sequence (match length/offset) vẫn dùng Range Coder tuần tự. Chuyển tiếp phần sequence sang rANS/tANS sẽ đẩy tốc độ giải nén `LZ77_SEQ` lên `500–800+ MB/s`.

4. **Tối ưu Engine D (`FLAG_LZMA`) cho block lớn (`32 MiB`) & Tự động chọn `pb`**:
   - Trên dữ liệu bước nhảy nguyên tố (như `prime13`), cố định `pb = 2` làm loãng bảng xác suất qua 4 pha; tự động chọn `pb = 0` khi phát hiện stride lẻ và tăng kích thước `hash4` / song song hóa `BT4` sẽ thu hẹp khoảng cách tốc độ nén so với `xz -9 -T0` trên block `32 MiB`.

5. **RISC-V BCJ**: Bổ sung bộ lọc nhánh `JAL`/`AUIPC` cho tệp thực thi ELF RISC-V (`e_machine == 243`).

## Ghi chú tiến hóa qua Ratchet (1.0.0)
- Đã bổ sung CRC bảo vệ byte cờ luồng `hdr[4]` (`FLAG_LONG_LDM`), loại bỏ chạy thừa `RawContextMixer`/`LZ77_SEQ` trên ELF khi có `LZMA`, chỉ chạy `BWT+MTF_CM` trên văn bản hoặc khi tắt LZMA, chạy thẳng `LZMA` trên non-text >= 3 MiB, và tinh chỉnh `LzmaBT4` (`MAX_DEPTH=16, NICE_LEN=32`) giúp giảm **49.1%** thời gian nén toàn tập mà giữ nguyên tỷ lệ nén (`1.0014x`).

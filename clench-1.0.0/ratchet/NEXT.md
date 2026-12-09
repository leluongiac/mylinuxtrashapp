# NEXT.md — Backlog Tối Ưu Tiếp Theo Cho Clench 1.0.0

Sau Vòng 10 (`sha=74fabe6df7e2`, `H9_skip_bwt_on_shuf_nontext`), trên tập mở rộng (21 file, `136,026,157 B`), Clench 1.0.0 đạt **0.4476x** thời gian nén gốc (`38.32s`), kích thước **1.0039x** (`34,415,272 B`), giải nén **1.0289x** (`4.52s`), và RSS đỉnh giảm còn **95,816 KB** (`0.798x` so với Vòng 9). Trên tensor BF16 thật `model.safetensors` (`11,786,064 B`, 57 tensor), nén 1T giảm từ `7.58s` xuống `4.41s` (`7,788,987 B`, 66.09%).

Các hướng tối ưu tiếp theo đã có số liệu định hướng:

1. **Nén tách riêng 2 plane BF16 (`p0` exponent dùng `LZ77_SEQ` / `LZMA`, `p1` mantissa+sign dùng `rANS` Order-0)**:
   - Đo thực nghiệm trên `model.safetensors` thật: `p0` (`H0=2.56`) nén riêng bằng `LZ77_SEQ` đạt `1,895,107 B` (`2.37s`); `p1` (`H0=7.70`) dùng `LZ77_SEQ` đạt `5,727,721 B` (`2.14s`), còn Order-0 entropy lý thuyết của `p1` là `~5,672,620 B` (`rANS` ~`0.1s`). Tổng tách riêng chỉ ~`7,568 KB` (~-220 KB so với gộp 1 block `7,788,987 B`).
   - Hướng thử: bổ sung sub-mode cho `FLAG_SHUFFLE` (ví dụ nén độc lập từng plane hoặc entropy-only `rANS` cho plane `H0 >= 7.2`), đòi hỏi cập nhật encoder/decoder tương ứng.
2. **Tăng tốc giải nén `MTFContextMixer` (chiếm phần lớn thời gian giải nén `log_synth.txt`, `h_numeric.csv`, `h_access_log.jsonl`)**:
   - Giảm độ sâu mô hình hoặc tối ưu `t3` (`2 MiB`) để giảm L3 cache miss khi giải nén.
3. **Giảm kích thước `h_usr_include.tar` / `h_real_source.tar` / `src_text.tar`**:
   - Vòng 6–8 đã đánh đổi +1.2%–1.7% kích thước trên các tập mã nguồn lớn để tăng tốc nén ~2x nhờ `LZMA`-first và `BT4 fast budget`; có thể tinh chỉnh ngưỡng `BT4` cho các khối `.tar` mã nguồn có độ lặp cao.
4. **Giảm kích thước `log_synth.txt` (-109 KB)**:
   - Tinh chỉnh thêm ngưỡng `LZP` probe trên từng khối text khi `LZP` rút ngắn ở mức trung gian (`55%–75%`).

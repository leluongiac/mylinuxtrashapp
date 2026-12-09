# BENCHMARK.md — Kết quả đo kiểm Clench 1.0.0 (`CLZ1`)

- **Môi trường đo**:
  - Bảng 1–2 (17 file + `zstd 1.6.0 -19 -T1`): `Intel(R) Xeon(R) Platinum 8481C` (2 vCPU), RAM `7.8 GiB`, `g++ 12.2.0` (`-O3 -std=c++17 -pthread -Wall -Wextra -Werror`), chạy đơn luồng ghim nhân (`taskset -c 0 ... -t 1`).
  - Bảng 3 (Vòng 10 trên tập mở rộng 21 file + tensor BF16 thật): `Intel(R) Xeon(R) 6985P-C` (2 vCPU), RAM `7.8 GiB`, `g++ 12.2.0`, chạy đơn luồng ghim nhân (`taskset -c 0 ... -t 1`), trung vị 5 cặp xen kẽ.

## 1. Tổng hợp Tập cơ sở (`dev + holdout`, 17 file, tổng gốc `77,028,250 B`)

| Phiên bản / Công cụ | Kích thước nén (B) | Tỷ lệ | Thời gian nén (s) | Thời gian giải nén (s) | Peak RSS (KB) |
|---|---:|---:|---:|---:|---:|
| **Clench 1.0.0 Vòng 0 (Gốc)** | 26,087,689 | 33.87% | 56.51 | 4.77 | 120,660 |
| **Clench 1.0.0 Vòng 8** | **26,125,301** | **33.92%** | **27.92** (`0.5091x`) | **4.50** (`0.9954x`) | **120,104** |
| `zstd 1.6.0 -19 -T1` | 27,490,154 | 35.69% | 36.25 | 0.24 | 95,112 |
| `xz -9 -T1` | 25,762,892 | 33.45% | — | — | — |
| `bzip2 -9` | 26,950,966 | 34.99% | — | — | — |
| `gzip -9` | 30,978,799 | 40.22% | — | — | — |

> Nhận xét: Sau Vòng 8, **Clench 1.0.0 vừa nén nhỏ hơn `zstd -19 -T1` tới 1,364,853 B (-4.96%) vừa nén nhanh hơn `23.0%` (`27.92s` vs `36.25s`)**, đồng thời vượt `bzip2 -9` và `gzip -9` về kích thước. `zstd -19` giữ lợi thế giải nén nhanh (`0.24s` vs `4.50s`).

## 2. Chi tiết từng file (Clench Vòng 8 vs `zstd 1.6.0 -19 -T1`, 1T `taskset -c 0`)

| Tập | File | Gốc (B) | Clench V8 (B) | Clench Nén / Giải (s) | `zstd -19` (B) | `zstd -19` Nén / Giải (s) |
|---|---|---:|---:|---:|---:|---:|
| `dev` | `log_synth.txt` | 10,394,956 | **1,113,266** (10.71%) | 1.93 / 1.46 | 1,421,048 (13.67%) | 7.89 / 0.02 |
| `dev` | `src_text.tar` | 7,157,760 | **1,238,152** (17.30%) | 4.05 / 0.10 | 1,253,339 (17.51%) | 2.90 / 0.02 |
| `dev` | `elf_x86.bin` | 6,809,944 | **1,976,322** (29.02%) | 3.85 / 0.16 | 2,200,777 (32.32%) | 2.55 / 0.03 |
| `dev` | `mixed_sub4k.bin` | 1,052,672 | 535,379 (50.86%) | 0.56 / 0.01 | **535,272** (50.85%) | 0.10 / 0.01 |
| `dev` | `alt_4k_split.bin` | 4,194,304 | **2,105,079** (50.19%) | 0.40 / 0.02 | 2,106,001 (50.21%) | 0.33 / 0.01 |
| `dev` | `prime13.bin` | 3,900,000 | **1,475,239** (37.83%) | 4.35 / 0.13 | 1,904,436 (48.83%) | 1.83 / 0.02 |
| `dev` | `cyclic_text.txt` | 4,080,000 | 3,488 (0.09%) | 0.05 / 0.03 | **608** (0.01%) | 0.04 / 0.01 |
| `dev` | `bf16_sim.bin` | 4,194,304 | 2,763,529 (65.89%) | 2.50 / 0.06 | **2,589,522** (61.74%) | 3.42 / 0.02 |
| `dev` | `random.bin` | 5,000,000 | **5,000,066** (100.00%) | 0.04 / 0.02 | 5,000,130 (100.00%) | 0.86 / 0.01 |
| `holdout` | `h_access_log.jsonl` | 5,539,581 | **502,540** (9.07%) | 0.81 / 0.60 | 590,820 (10.67%) | 4.44 / 0.01 |
| `holdout` | `h_numeric.csv` | 3,445,626 | **734,860** (21.33%) | 1.63 / 1.12 | 979,394 (28.42%) | 2.56 / 0.01 |
| `holdout` | `h_sql_dump.sql` | 3,718,397 | **393,897** (10.59%) | 0.63 / 0.47 | 528,118 (14.20%) | 3.37 / 0.01 |
| `holdout` | `h_src_text.tar` | 5,703,680 | **831,676** (14.58%) | 2.34 / 0.07 | 855,016 (14.99%) | 1.66 / 0.02 |
| `holdout` | `h_elf_other.bin` | 3,808,560 | **956,916** (25.13%) | 1.67 / 0.08 | 1,043,097 (27.39%) | 1.19 / 0.01 |
| `holdout` | `h_bf16_dist2.bin` | 4,194,304 | 2,860,880 (68.21%) | 2.82 / 0.10 | **2,849,277** (67.93%) | 2.55 / 0.02 |
| `holdout` | `h_precompressed.gz` | 834,162 | 633,946 (76.00%) | 0.26 / 0.05 | **633,217** (75.91%) | 0.09 / 0.01 |
| `holdout` | `h_random.bin` | 3,000,000 | **3,000,066** (100.00%) | 0.02 / 0.01 | 3,000,082 (100.00%) | 0.48 / 0.01 |
| `edge` | `edge_8m1.bin` | 8,388,609 | 178 (0.00%) | 0.05 / 0.05 | — | — |

## 3. Kết quả Vòng 10 (`sha=74fabe6df7e2`) trên Tập Holdout Mở Rộng & Tensor BF16 Thật

Sau Vòng 9 (`H8_lzp_sample_probe_55`) và Vòng 10 (`H9_skip_bwt_on_shuf_nontext`):

- **Toàn tập 21 file (`dev + holdout mở rộng + edge`, `136,026,157 B`)**:
  - Tổng kích thước nén: `34,415,272 B` (`25.30%`, `1.0039x` so với Vòng 0)
  - Tổng thời gian nén 1T: `38.32s` (`0.4476x` so với Vòng 0)
  - Tổng thời gian giải nén 1T: `4.52s` (`1.0289x` so với Vòng 0)
  - Peak RSS: `95,816 KB` (`0.798x` so với Vòng 9 `120,096 KB`)
- **Các file mới bổ sung vào `holdout/` (Vòng 10)**:
  - `h_tinystories_int8.onnx` (`12,444,818 B`): `2,590,185 B` (`20.81%`), nén `3.192s`, giải `0.160s`
  - `h_real_source.tar` (`9,594,880 B`): `1,833,025 B` (`19.10%`), nén `3.247s`, giải `0.116s`
  - `h_usr_include.tar` (`28,569,600 B`): `3,866,583 B` (`13.53%`), nén `10.257s`, giải `0.246s`
- **Tensor BF16 thật `model.safetensors` (`11,786,064 B`, 57 tensor BF16)**:
  - Vòng 9: `7,788,987 B` (`66.09%`, `5.287 bpb`), nén 1T `7.58s`
  - Vòng 10: `7,788,987 B` (`66.09%`, `5.287 bpb`), nén 1T **`4.41s`** (`-41.8%`)

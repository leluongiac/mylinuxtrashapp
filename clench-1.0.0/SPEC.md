# SPEC.md — Đặc tả nâng cấp Clench (VẪN LÀ 1.0.0)

> **Dành cho Agent.** Đọc `BRO.md` trước (nó là bộ nhớ và là tinh thần của dự án), rồi đọc file này. Hai file không mâu thuẫn ở tinh thần; ở chỗ nào file này nói khác `BRO.md` về một **bất biến kỹ thuật cụ thể** (định dạng `CLZ1`, "một tệp duy nhất"), thì **file này thắng** — chủ nhân đã cho phép rõ ràng (mục 1).
>
> Số dòng nhắc tới là của bản gốc, chỉ để định vị. `grep` tên hàm, đừng tin số dòng.

---

## 0. Ba luật tối thượng

1. **Chạy được.** Một công cụ nén mà nén xong giải nén ra khác gốc, hay sập khi gặp file hỏng, thì mọi thứ khác vô nghĩa. Đây là điều kiện đầu tiên, không thương lượng.
2. **Lần sau KHÔNG BAO GIỜ tệ hơn lần trước — và phải cố làm tốt hơn.** Cơ chế bảo đảm là **bánh cóc** (mục 3): chỉ có một "nhà vô địch" (champion) được tin cậy; chỉ khi một phiên bản mới **thắng nhà vô địch trên bảng điểm cố định, qua mọi cổng**, nó mới được thay thế. Không thắng thì bị bỏ, nhà vô địch giữ nguyên. Nên chất lượng chỉ có thể đi lên hoặc đứng yên, không bao giờ đi xuống.
3. **KHÔNG tăng phiên bản. KHÔNG cần tương thích ngược.** Dự án **chưa từng phát hành**. Mọi chỗ ghi `1.0.0` giữ nguyên là `1.0.0`; tên tarball vẫn `clench-1.0.0.tar.gz`. Không có `1.1.0`, `1.0.1`, `v2`, "build 7" hiển thị ra cho người dùng. Định dạng file `.clz` được **tự do đổi, kể cả đổi hẳn magic**; file nén bằng bản trước không cần giải nén được bằng bản sau.

> **Nói thẳng một điều về luật 2:** bánh cóc đảm bảo *không bao giờ tệ đi* (cái này chắc chắn, vì nó là cơ chế chứ không phải lời hứa). Nó **không thể đảm bảo luôn tìm được cải tiến** — có lần chạy sẽ không tìm ra gì. Khi đó kết quả đúng là: *nhà vô địch không đổi + báo cáo trung thực những gì đã thử và vì sao thua*. Không được "tạo ra cải tiến giả" để có cái nộp.

---

## 1. Tự do và ràng buộc

### Được phép (chủ nhân đã đồng ý)
- **Đập bỏ xây lại** từ đầu, nếu số đo chứng minh kiến trúc hiện tại là lực cản. Tách `clench.cpp` thành nhiều file, đổi ngôn ngữ phụ, đổi hẳn định dạng, bỏ engine, viết engine mới đều được.
- Bỏ mọi code/test chỉ phục vụ tương thích ngược (đọc được `CLZ1` cũ, golden file...).
- Xoá bất kỳ thành phần nào mà bảng đóng góp (bước 1) cho thấy nó **không đáng tiền** (tốn thời gian nén mà không làm file nhỏ đi đáng kể).

### Nhưng: tự do này luôn đi qua bánh cóc
Bản xây lại **không** được thay nhà vô địch cho tới khi nó qua mọi cổng ở mục 3. Trong lúc đó nhà vô địch (bản đang chạy được) vẫn là thứ duy nhất được coi là "sản phẩm". Nên đập bỏ xây lại **không có rủi ro**: tệ nhất là bản mới thua và bị bỏ.
**Chỉ đập vì số đo, không đập vì khẩu vị.** Lý do phải viết ra bằng số trong `BRO.md` (mục "Chẩn đoán kiến trúc").

### Giữ nguyên tinh thần `BRO.md` (đây là thứ đưa dự án tới đây)
1. **Không bóc phét, không tô hồng.** Thua thì ghi thua, chỉ rõ chỗ nghẽn. Thí nghiệm thất bại **phải được ghi lại** (để lần sau không lặp lại), không được lẳng lặng bỏ đi.
2. **Đo trước, đoán sau.** Không viết dòng tối ưu nào trước khi có số đo chỉ ra chỗ nghẽn. Mọi "giả thuyết" (**H#**) là thứ để **kiểm chứng hoặc bác bỏ**, không phải thứ để làm theo.
3. **Kỷ luật code:** `-Wall -Wextra -Werror` sạch, ASan+UBSan sạch, RAII (không `new`/`delete` thủ công), I/O an toàn (kiểm tra `ferror`/`fflush`/`fclose`, ghi file an toàn), kiểm tra header trước khi cấp phát.
4. **Mỗi khối dữ liệu độc lập, kết quả không phụ thuộc số luồng:** `-t 1` và `-t N` ra file giống hệt từng byte. (Giữ lại vì bánh cóc cần kích thước tất định để so sánh công bằng.)
5. **Không dùng `/tmp` để build/chạy test tự động** (có thể `noexec`). Dùng thư mục con trong repo.
6. **Không tự thêm tính năng ngoài phạm vi.** Ý tưởng hay nằm ngoài → ghi vào `IDEA.md`, không làm.

---

## 2. Hiện trạng đã đo — bằng chứng, không phải mệnh lệnh

**Môi trường đo:** Ubuntu 24.04, `g++ 13.3.0`, **1 lõi CPU**, binary build bằng `-O2` (còn `install.sh` dùng `-O3`), mỗi số đo 1–2 lần. **Đây là gợi ý hướng đi, không phải baseline chính thức** — baseline chính thức do bước 0 tạo ra.

| Tập dữ liệu | Kích thước | `clench` mặc định | nén / giải | `xz -9 -T1` | `gzip -9` |
|---|---:|---:|---:|---:|---:|
| Mã nguồn (đầu `tar /usr/include`) | 12.000.000 | 1.196.428 (9,97%) | ~12,7–13,8 s / 0,1 s | 1.134.052 (9,45%) / 4,4 s | 1.742.693 / 0,7 s |
| Log tổng hợp (seed cố định) | 10.394.956 | 1.113.266 (10,71%) | ~2,2–2,8 s / **1,7–1,9 s** | 1.314.360 (12,64%) / 7,3 s | 1.714.130 / 1,2 s |
| ELF `/usr/bin/python3.12` | 8.020.928 | 2.075.245 (25,87%) | ~13,4–16,2 s / 0,2 s | 2.117.544 (26,40%) / 3,3 s | 2.824.502 / 1,4 s |

Với `--decode-floor 100`: log → 1.691.463 B (16,3%), nén **8,0 s**, giải 0,20 s; mã nguồn → 1.367.462 B (11,4%), nén 3,8 s, giải 0,18 s. Với `--decode-floor 5` kết quả **giống hệt mặc định** ở cả hai tập.

Những gì **đã chạy đúng** (để biết điểm xuất phát): biên dịch sạch; 12/12 test của repo qua; round-trip đúng SHA-256 trên cả 3 tập; `-t 1` = `-t 2` byte-identical; `grep -c` và `slice` đúng; file bị cắt cụt và file bị lật 1 byte đều bị từ chối (exit 1); 5.000.000 B ngẫu nhiên → 5.000.066 B.

### Các phát hiện (F#)
- **F1 — Nén chậm vì "thử hết rồi chọn nhỏ nhất"** (`compress_core`). Đường ELF (BCJ, khi `decode_floor ≤ 4`) chạy `lz77_seq_compress` **và** `RawContextMixer` (mã hoá bit-level cả block) **và** `lzma_compress`. Đường không-text chạy `lz77_seq_compress` → LZP+BWT+`MTFContextMixer` → `lzma_compress` (Engine D). Mỗi nhánh chỉ bị chặn bởi vài ngưỡng cứng; **không có bước dự đoán rẻ** để biết engine nào có cơ hội thắng trước khi chạy nó.
- **F2 — Log giải nén ~6 MB/s.** Block text đi vào LZP+BWT+`MTFContextMixer` (mô hình trộn bit-level); giải nén phải chạy mô hình đó cho từng bit. Đổi lại log nhỏ hơn `xz` ~15%.
- **F3 — `--decode-floor 100` trên log vừa chậm hơn vừa to hơn mặc định** (nén 8,0 s vs 2,3 s; 16,3% vs 10,7%). Nghĩa là `lz77_seq_compress` (Forward DP) trên text kiểu log chạy ~1,3 MB/s — chậm hơn cả đường BWT+CM. Đáng nghi.
- **F4 — `--decode-floor` là ngưỡng định tuyến, không phải cam kết tốc độ.** Với floor 100 đo thô chỉ ~50–65 MB/s (sai số do khởi động process, CRC). `README` ghi "≥ 100 MB/s" dễ bị hiểu thành lời hứa.
- **F5 — Không có cách nhìn bên trong.** `-v` chỉ in tổng; không biết block nào dùng engine nào, thắng/thua bao nhiêu.
- **F6 — Benchmark/test phụ thuộc máy, không tái lập.** `BENCHMARK.md` dùng `/usr/bin/python3.11` (máy này chỉ có 3.12); 6 tập dữ liệu "chuẩn" **không có generator trong repo** (chỉ `prime13` có trong `tests/test_clench.py`); test 4 phụ thuộc `/usr/bin/env`; không có số `zstd` do chính repo đo (sandbox thiếu `zstd`; số `zstd` trong `BRO.md` từ máy khác).
- **F7 — Thiếu `LICENSE`.** `README` dày thuật ngữ, người mới khó vào.
- **F8 — `clench_tui.py` (~1064 dòng) chưa được audit.** Đừng giả định nó đúng.

---

## 3. BÁNH CÓC — trái tim của đặc tả

Mục tiêu duy nhất của mục này: **biến "lần sau tốt hơn lần trước" từ một mong muốn thành một thứ máy móc kiểm tra được.** Mọi công việc ở mục 4 đều phải đi qua nó.

### 3.1 Nhà vô địch (champion)
- Thư mục `ratchet/champion/` chứa: ảnh chụp mã nguồn (`src.tar`), SHA-256 của nó, binary đã build, `results.json` (toàn bộ số đo theo mục 3.3), `machine.json` (CPU, số lõi, RAM, trình biên dịch, cờ biên dịch).
- **Vòng 0:** nhà vô địch đầu tiên = **tarball gốc 1.0.0 build nguyên trạng** bằng đúng lệnh của `install.sh`. Dù nó chậm hay có lỗi, nó là điểm xuất phát được đo chính thức.
- Nhà vô địch **chỉ** được thay bởi `ratchet/ratchet.py promote`, và chỉ khi mọi cổng ở 3.4–3.6 qua. **Không ai được sửa tay thư mục này.**
- Cây làm việc của bạn **luôn = nhà vô địch + đúng MỘT thay đổi** (xem 3.8). Thất bại → khôi phục từ `src.tar`.

### 3.2 Bảng điểm (khoá cứng)
`ratchet/scoreboard.json` và corpus **không được sửa trong cùng vòng với một tối ưu** (chống dời cột mốc). Muốn đổi bảng điểm: tách thành một vòng riêng, nêu lý do, **chủ nhân duyệt**, rồi **đo lại nhà vô địch** trước khi so sánh tiếp.

Với mỗi file f (≥ 64 KiB) trong corpus, so ứng viên với nhà vô địch:
- `s_f` = kích thước nén ứng viên / nhà vô địch
- `c_f` = thời gian nén (CPU 1 luồng) ứng viên / nhà vô địch
- `d_f` = thời gian giải nén (CPU 1 luồng) ứng viên / nhà vô địch

Ba trục: **S = trung bình nhân(s_f)**, **C = trung bình nhân(c_f)**, **D = trung bình nhân(d_f)**.

**Điểm = S^wS · C^wC · D^wD**, mặc định `wS = 2, wC = 1, wD = 1` (kích thước quan trọng gấp đôi mỗi loại tốc độ; chủ nhân có thể đổi — mục 7, Q1). **Điểm < 1 là tốt hơn nhà vô địch.**
Bỏ khỏi trục thời gian những file mà nhà vô địch chạy < 0,05 s (nhiễu quá lớn); vẫn tính ở trục kích thước. File < 64 KiB chỉ dùng cho cổng R (đúng/sai), không vào điểm.

### 3.3 Giao thức đo (để con số đáng tin)
- **Tất định:** corpus sinh từ seed cố định. Kích thước nén là tất định → so sánh chính xác, không cần biên nhiễu.
- **Thời gian:** đo **CPU time (user+sys) của tiến trình con**, **ép 1 luồng** (`-t 1`), ghim 1 lõi (`taskset -c N` nếu có), **xen kẽ** nhà vô địch và ứng viên (A,B,A,B,…) để triệt trôi hiệu năng máy; bỏ cặp đầu (làm nóng cache); **≥ 5 cặp**, lấy **trung vị**. Giải nén ghi ra `/dev/null` (loại trừ ổ đĩa).
- **Hiệu chuẩn nhiễu (A/A):** mỗi lần chạy bánh cóc, đo thêm nhà vô địch **với chính nó** → `nhiễu`. **Biên bắt buộc = max(1%, 3 × nhiễu)**. Ứng viên chỉ được nhận nếu Điểm ≤ 1 − biên. Nghĩa là cải thiện nhỏ hơn mức nhiễu **không được tính**.
- **Đổi máy:** nếu `machine.json` hiện tại khác máy đã đo nhà vô địch → **đo lại nhà vô địch trước**. Cấm so số giữa các máy.
- Ngoài ra chạy thêm 1 lượt nhiều luồng chỉ để **kiểm tra không có gì hỏng** (R3), không vào điểm.
- Ghi đỉnh RSS bộ nhớ mỗi lần chạy.

### 3.4 Cổng R — "CHẠY ĐƯỢC" (rớt một cổng = loại ngay, không cần chấm điểm)
- **R1 Build sạch từ thư mục trống** bằng đúng lệnh ghi trong README (`install.sh` hoặc `g++ ...`), `-Wall -Wextra -Werror`. Nếu có `clang++`, build thử và báo kết quả.
- **R2 Round-trip đúng** bằng **công cụ ngoài** (`sha256sum`/`cmp` — không chỉ dựa CRC nội bộ) trên **toàn bộ corpus (dev + holdout + edge)**, ở các cấu hình: mặc định, `-t 1`, `-t` nhiều luồng (nếu có ≥ 2 lõi), và **mỗi cờ công khai ít nhất một lần**.
- **R3 Tất định:** cùng input + cùng cờ → cùng output từng byte, **bất kể số luồng**, và qua 2 lần chạy liên tiếp.
- **R4 Sanitizer sạch:** toàn bộ test chạy dưới ASan+UBSan, 0 lỗi.
- **R5 Chịu file hỏng:** fuzz đột biến file nén **do chính bản này tạo ra** (seed cố định, **≥ 2000 đột biến mỗi loại engine/định dạng block**): lật bit/byte, cắt cụt, ghi đè 4–16 byte bằng giá trị biên (`0`, `0xFF`, `0x7FFFFFFF`, `0xFFFFFFFF`), hoán đoạn, nối rác. Chạy giải nén (và `grep`/`slice` nếu còn) dưới ASan+UBSan với giới hạn bộ nhớ và timeout. **Không crash, không treo, không cấp phát vô hạn, không báo thành công mà ra dữ liệu sai** (mã thoát ≠ 0, hoặc bị kiểm tra toàn vẹn bắt).
- **R6 Giữ đủ tính năng:** những gì nhà vô địch đang có (nén/giải nén, pipe stdin/stdout, `grep`, `slice`, `--long`, TUI, `install.sh`/`uninstall.sh`) vẫn chạy. `grep`/`slice` phải cho **kết quả khớp** công cụ chuẩn (`grep`, `tail -c | head -c`) trên dữ liệu gốc. TUI: smoke test khởi động & thoát. `install.sh`: chạy trên thư mục đích tạm, không đụng hệ thống. **Muốn bỏ một tính năng → hỏi chủ nhân**; "tốt hơn" không được đến từ việc xoá tính năng.
- **R7 Test không bị nới:** số assertion và phạm vi test **không giảm**. Sửa test chỉ để theo một thay đổi cố ý (ví dụ đổi magic) và phải ghi rõ trong báo cáo; không xoá/làm yếu một kiểm tra để cho qua.
- **R8 Không phình dữ liệu không nén được:** đầu ra ≤ đầu vào + 128 B + 0,01%.
- **R9 Không có phiên bản mới:** `grep` toàn repo (mã, README, TUI, `install.sh`, tarball) xác nhận mọi chuỗi phiên bản đều là `1.0.0`; không xuất hiện chuỗi `1.1`, `1.0.1`, `v2`, "build N" ra phía người dùng.
- **R10 Không gian lận:** xem 3.7.

### 3.5 Cổng I — "TỐT HƠN" (chỉ chấm khi R qua hết)
1. **Điểm ≤ 1 − biên** (3.2–3.3), tính trên **corpus dev + holdout gộp**; **và** Điểm riêng trên **holdout một mình cũng ≤ 1** (không được thắng nhờ học thuộc dev).
2. **Chống thua nặng cục bộ:** không file nào có `s_f > 1,03`; không file nào (đã đủ điều kiện thời gian) có `c_f > 1,5` hoặc `d_f > 1,5`.
3. **Bộ nhớ:** đỉnh RSS ≤ 1,25 × nhà vô địch (ở 1 luồng).

### 3.6 Sàn gốc — chống "trôi dần" (mỗi vòng chỉ tệ 1% thì 50 vòng là hỏng)
Bánh cóc so với nhà vô địch hiện tại có thể cho phép đánh đổi nhỏ lặp đi lặp lại. Vì vậy **mọi ứng viên còn phải so với baseline gốc (vòng 0)**, trên cùng corpus:
- tổng kích thước ≤ **1,03 ×** baseline gốc;
- thời gian nén ≤ **1,0 ×** baseline gốc (không bao giờ chậm hơn bản gốc);
- thời gian giải nén ≤ **1,5 ×** baseline gốc.
Chủ nhân có thể nới bằng lời (Q1). Nếu không, đây là sàn cứng.

### 3.7 Chống gian lận và chống học thuộc
- **Cấm** trong chương trình nén: nhận diện file theo tên/kích thước/hash/nội dung corpus; mã đặc biệt cho một tệp cụ thể; đọc `corpus_manifest.json`; tắt hoặc bỏ qua kiểm tra toàn vẹn; đo lại/báo cáo thời gian bằng cách khác với giao thức 3.3. Rà soát bằng `grep` mỗi vòng.
- **Holdout:** corpus có hai nửa. **Dev** (bạn được xem, được phân tích khi tối ưu). **Holdout** (sinh bằng *seed khác* và *dạng dữ liệu khác một phần*: log kiểu access log/JSON-lines, CSV số, SQL dump, mã nguồn từ thư mục khác, một ELF khác, tensor BF16 phân phối khác, một file đã nén sẵn, dữ liệu ngẫu nhiên). Bạn **không được** nhìn từng file holdout để tinh chỉnh; chỉ nhận **điểm gộp** từ bánh cóc. Nếu một thay đổi thắng dev nhưng thua holdout → coi là học thuộc, **loại**.
- File hệ thống dùng trong corpus phải ghi SHA-256 vào manifest; bánh cóc **từ chối chạy** nếu SHA-256 lệch (tránh so sánh trên dữ liệu khác nhau). Máy khác → xem "Đổi máy" ở 3.3.

### 3.8 Quy tắc vòng lặp
1. **Một vòng = một giả thuyết = một thay đổi.** Không gộp nhiều thay đổi (không truy được cái nào thắng/thua). Ngoại lệ: **bản xây lại** (3.9) được phép nhiều bước nội bộ, nhưng chỉ được nộp khi cả khối qua cổng.
2. Thứ tự: nêu giả thuyết + tiêu chí bác bỏ → đo → sửa → chạy `ratchet.py check` → **ACCEPT** (promote) hoặc **REJECT** (khôi phục).
3. Mọi vòng, thắng hay thua, đều **ghi vào `ratchet/history.tsv`** (append-only, không sửa dòng cũ): `iter · thời điểm · sha256 nguồn · giả thuyết · S · C · D · Điểm · kết luận (ACCEPT / REJECT_R# / REJECT_I# / REJECT_FLOOR) · ghi chú`.
4. `history.tsv` là bằng chứng: cột "Điểm" của các dòng ACCEPT liên tiếp **phải** đi xuống (so với nhà vô địch ngay trước). Dòng nào vi phạm → lỗi quy trình, dừng và báo.
5. **Nếu nhà vô địch gốc rớt cổng R** (có thể xảy ra, ví dụ R5 hoặc R9), **sửa cổng R là ưu tiên số 1**; bản sửa được nhận nếu qua R và Điểm không tệ hơn biên (không đòi "tốt hơn").
6. Dừng khi: hết giả thuyết có triển vọng, hoặc **3 vòng liên tiếp REJECT_I** sau khi đã làm hết backlog ưu tiên cao. Lúc dừng, báo cáo thẳng "không còn cải tiến nào qua được cổng" kèm danh sách đã thử.

### 3.9 Chính sách "đập bỏ xây lại"
- Xây ở thư mục riêng `rewrite/`, **không** động vào nhà vô địch. Có thể mất nhiều phiên làm việc.
- Chỉ được nộp (`ratchet.py check`) khi tự chạy được qua toàn bộ R trên máy bạn.
- Bản xây lại thắng thì thay nhà vô địch, **mã cũ bị xoá khỏi cây làm việc** (không giữ "cho chắc" — `ratchet/champion/src.tar` đã lưu).
- Bản xây lại thua: **giữ lại** trong `rewrite/` kèm ghi chú vì sao thua (cho lần sau), nhà vô địch không đổi.

---

## 4. Lộ trình công việc

### Bước 0 — Dựng bánh cóc (làm ĐẦU TIÊN, trước khi động vào thuật toán)
1. **`tests/gen_corpus.py` + `tests/corpus_manifest.json`:** sinh corpus tất định vào `tests/corpus/dev/` và `tests/corpus/holdout/` (thư mục corpus **không** nằm trong tarball; tarball chỉ có generator + manifest ghi kích thước & SHA-256 từng file). Dev tối thiểu:

   | Tên | Mô tả |
   |---|---|
   | `log_synth` | Log 150.000 dòng, đúng đoạn mã bên dưới. Kỳ vọng 10.394.956 B, SHA-256 `2ab2eac6bd930cf1e81a5f7f7eac7f02a116e0b5cf7a77d9f6b094c86fe79699` (Python 3.12; nếu khác, ghi vào manifest, **không** sửa generator cho khớp). |
   | `src_text` | `tar` một thư mục cố định có sẵn trên mọi máy Linux (ghi SHA-256; nếu không tái lập giữa máy thì ghi rõ "chỉ so tương đối trên cùng máy"). |
   | `elf_x86` | Một ELF x86-64 có sẵn; ghi SHA-256 thực tế, **không** hard-code `python3.11`. |
   | `mixed_sub4k`, `alt_4k_split`, `prime13`, `cyclic_text`, `bf16_sim` | Tái tạo theo mô tả trong `BENCHMARK.md` (generator gốc không có trong repo — bạn viết lại; số mới sẽ khác số cũ một chút, **nói thẳng điều đó**). |
   | `random` | 5 MB ngẫu nhiên **từ seed** (không dùng `os.urandom`). |
   | `edge_*` | 0 B, 1 B, 3 B, 4095 B, 4096 B, 8 MiB+1. |

   Holdout: xem 3.7. Cùng nguyên tắc: seed cố định hoặc SHA-256 trong manifest.

   ```python
   import random
   random.seed(1)
   lines = []
   for i in range(150000):
       lines.append(
           f"2026-12-08 10:{i//3600%60:02d}:{i%60:02d} INFO "
           f"user={random.randint(1,5000)} "
           f"action={random.choice(['login','view','buy','logout'])} "
           f"ip=10.0.{random.randint(0,255)}.{random.randint(0,255)} "
           f"ms={random.randint(1,900)}\n")
   open('log_synth.txt', 'w').write(''.join(lines))
   ```
2. **`ratchet/ratchet.py`** với các lệnh: `init` (dựng nhà vô địch vòng 0 từ tarball gốc), `check` (chạy R + I + sàn gốc cho cây làm việc, in báo cáo, **không** thay đổi gì), `promote` (chỉ chạy được khi `check` vừa ACCEPT, thay nhà vô địch, ghi `history.tsv`), `restore` (khôi phục cây làm việc về nhà vô địch).
3. **Công cụ nhìn bên trong** (để các vòng sau có dữ liệu): cấp chi tiết `-vv` khi nén (mỗi block một dòng TSV: `idx raw_len comp_len engine ms`); lệnh `clench info FILE.clz` chỉ đọc bảng seek/footer và in danh sách block + engine (không giải nén); cờ dev `--explore` nén mỗi block bằng **mọi** engine hợp lệ, **bỏ qua mọi ngưỡng chặn**, in kích thước + thời gian từng engine. (Nếu bạn xây lại kiến trúc, giữ ba khả năng này dưới dạng nào đó — chúng là mắt của bánh cóc.)
4. So sánh tham khảo: `xz -9 -T1`, `gzip -9`, `bzip2 -9`, và `zstd -19 -T1` **nếu cài được** (nếu không, cột `zstd` ghi "chưa đo"; **tuyệt đối không chép số từ máy khác**). Cột này **không** vào điểm; chỉ để báo cáo.
5. **Cổng ra bước 0:** `ratchet.py init` chạy trọn, `history.tsv` có dòng vòng 0, nhà vô địch gốc đã được kiểm R1–R10. **Báo cáo bảng baseline chính thức** (O3, trung vị ≥ 5 cặp). Chưa có thì **không được sang bước 1**.

### Bước 1 — Chẩn đoán kiến trúc (bằng số, không bằng cảm giác)
Viết mục **"Chẩn đoán kiến trúc"** vào `BRO.md`, trả lời bằng số:
1. **Profile** (`perf`/`gprof`/timer thủ công): với mỗi loại dữ liệu, bao nhiêu % thời gian nén nằm ở `lz77_seq_compress`, `bwt_encode`, `mtf/wfc_zrle_encode`, `MTFContextMixer`, `RawContextMixer`, `lzma_compress` (tách `LzmaBT4::find_matches`, DP, bảng giá).
2. **Bảng đóng góp (chạy `--explore`):** với từng engine X, **tiết kiệm bao nhiêu byte** (so với kết quả tốt nhất không có X) và **tốn bao nhiêu giây**. Tính "regret khi bỏ X" = (tổng kích thước nếu không bao giờ thử X) / (tổng kích thước hiện tại) − 1.
3. **Kết luận có số:** engine nào "đáng tiền", engine nào là gánh nặng (tốn nhiều giây, tiết kiệm ít byte) → ứng viên bị xoá; và **có cần xây lại không** (ví dụ: nếu bộ định tuyến "thử hết" là gốc rễ và không sửa được bằng vá, hay vá là đủ). Ghi quyết định + lý do.

### Bước 2 — Vòng cải tiến (backlog xếp theo ưu tiên; đều là giả thuyết, đều phải qua bánh cóc)
- **H1.** Trên ELF, `RawContextMixer` (bit-level cả block) hiếm khi thắng `lzma_compress`/`lz77_seq_compress`; bỏ hoặc chỉ chạy khi có dấu hiệu thắng sẽ tiết kiệm nhiều thời gian mà ít mất kích thước. *Bác bỏ nếu* regret(bỏ nó, ELF) > 1% hoặc Điểm không đạt biên.
- **H2.** `lzma_compress` (BT4, `OPT_SIZE = 512`) chiếm phần lớn thời gian nén dữ liệu nhị phân; giảm độ sâu tìm kiếm / `nice_len` / `OPT_SIZE` giữ được phần lớn tỷ lệ nén. *Bác bỏ nếu* profile chỉ ra chỗ nghẽn khác.
- **H3.** `lz77_seq_compress` (Forward DP) chậm bất thường trên text lặp cao (F3, ~1,3 MB/s) vì một lý do cụ thể (số candidate quá nhiều, thiếu cắt sớm khi gặp match dài, ...). Sửa được thì cả `--decode-floor` lẫn đường text hưởng lợi. *Bác bỏ nếu* profile cho thấy DP đang làm việc hợp lý.
- **H4.** Một **bộ dự đoán rẻ** (nén thử mẫu 256 KiB–1 MiB bằng engine nhanh, hoặc entropy bậc thấp) đủ để quyết định có chạy engine nặng hay không, với regret nhỏ. *Bác bỏ nếu* regret > 1% tổng.
- **H5.** Bỏ các engine "gánh nặng" xác định ở bước 1 (đơn giản hoá code đồng thời cải thiện điểm).
- **H6.** Tốc độ giải nén BWT+CM của log (F2): có hướng nào (tách mô hình, bảng tra, dự đoán nhánh...) tăng đáng kể MB/s mà **không** làm to file? Nếu cần engine mới thì chỉ nên vào vòng này sau khi các vòng trên đã xong.
- **H7 (nếu `--decode-floor` còn):** đo MB/s giải nén thật của từng engine; nếu con số người dùng truyền vào không phản ánh thực tế (F4), hoặc làm nó thành cam kết kiểm chứng được, hoặc đổi mô tả thành "gợi ý định tuyến" và nêu rõ ngưỡng nào tắt engine nào. **Không được hứa tốc độ mà test không kiểm được.**

Backlog là điểm xuất phát; được thêm giả thuyết mới nếu số đo gợi ý. Giả thuyết bị bác bỏ **phải ghi vào `BRO.md`** kèm số.

### Bước 3 — Dọn dẹp và bàn giao (xem mục 5)
Chỉ làm khi nhà vô địch đã ổn định (hoặc khi đã dừng theo 3.8.6). Phần tài liệu không cần qua bánh cóc nhưng **không được làm hỏng R1/R6/R9**.

---

## 5. Tài liệu và bàn giao cho "lần sau"

Lần sau (có thể là bạn trong phiên khác, hoặc một Agent khác) bắt đầu từ các file này, nên chúng phải đủ để không phải làm lại từ đầu và không lặp lại sai lầm:

1. **`BRO.md` — thêm Giai đoạn 6**, đúng văn phong cũ: mục "Chẩn đoán kiến trúc" (bước 1); mỗi giả thuyết: kết quả/số đo/**giữ hay bỏ**; **mọi thí nghiệm thất bại**, kể cả bản xây lại thua; **bất biến mới** (ví dụ: "mọi thay đổi phải qua `ratchet.py`", "không sửa bảng điểm trong cùng vòng với một tối ưu", "không đổi phiên bản"); và **cập nhật/xoá** bất biến cũ nay không còn đúng (định dạng `CLZ1`, một tệp duy nhất — ghi rõ chủ nhân đã cho phép bỏ).
2. **`ratchet/NEXT.md`:** (a) nhà vô địch hiện tại + Điểm lũy kế so với baseline gốc, (b) giả thuyết đã thử và kết quả, (c) **danh sách việc ưu tiên tiếp theo** có lý do, (d) lệnh để chạy lại mọi thứ từ máy sạch.
3. **`ratchet/history.tsv`:** nhật ký không sửa của mọi vòng.
4. **`BENCHMARK.md`:** viết lại theo kết quả bánh cóc. Ghi máy, cờ biên dịch, số lần chạy, trung vị, nhiễu A/A. **Thể hiện cả cột thua.** Bảng `zstd` chỉ có khi đo được trên máy đo. Ghi rõ sáu tập cũ đã được **tái tạo**, không so tuyệt đối với số cũ.
5. **`README.md`:** thêm đoạn mở đầu **ngôn ngữ bình dân** (3–6 câu, không thuật ngữ): Clench là gì, khi nào nên dùng, khi nào không (ví dụ chậm hơn ở mức nén sâu, giải nén log chậm hơn loại khác nếu còn đúng), có `grep`/`slice` trong file nén. Phần kỹ thuật giữ bên dưới. Cập nhật mọi con số cho **khớp thực tế** (số test, thông số).
6. **`LICENSE`: KHÔNG tự chọn.** Để placeholder + ghi chú, hỏi chủ nhân (Q2).
7. **`IDEA.md`:** chuyển mục đã làm sang "Đã hoàn thành"; thêm ý tưởng mới nhưng chưa làm.
8. **Đóng gói:** `clench-1.0.0.tar.gz` (đúng tên cũ) gồm mã nguồn, tests, `gen_corpus.py`, `corpus_manifest.json`, `ratchet/` (script + `history.tsv` + `NEXT.md` + `scoreboard.json`; **không** nhét binary hay corpus lớn). `ratchet/champion/` chứa `src.tar` của bản hiện tại để lần sau `init` lại được.

### Mẫu báo cáo cuối mỗi vòng / mỗi phiên (bắt buộc)
```
VÒNG: #   Giả thuyết: H#   Kết luận: ACCEPT / REJECT_R# / REJECT_I# / REJECT_FLOOR
Đã đổi: ...
Số đo (trung vị ≥5 cặp xen kẽ, máy: ..., cờ: ..., nhiễu A/A: ...%):
  | trục | nhà vô địch | ứng viên | tỷ lệ |   (S, C, D, Điểm, đỉnh RSS)
  | holdout riêng | Điểm: ... |
Sàn gốc: kích thước ≤1,03× ? thời gian nén ≤1,0× ? giải nén ≤1,5× ? (có số)
Cổng R1–R10: từng cổng ĐẠT/KHÔNG + lệnh đã chạy
Giả thuyết: xác nhận / bác bỏ (số liệu)
Thất bại/đã loại: ...
Rủi ro còn lại / việc dang dở: ...
Câu hỏi cho chủ nhân: ...
```
Không có số đo thì không có kết luận. Cấm các cụm "nhanh hơn đáng kể", "tốt hơn rõ rệt" mà không kèm con số.

---

## 6. Tóm tắt luồng

```
Bước 0: dựng bánh cóc + corpus + công cụ nhìn bên trong ── init: nhà vô địch = 1.0.0 gốc
   │
Bước 1: chẩn đoán bằng số (profile, bảng đóng góp) ── quyết định: vá hay xây lại?
   │
Bước 2: mỗi vòng  [giả thuyết → 1 thay đổi → check]
                         ├─ qua R + I + sàn gốc → promote → nhà vô địch mới (Điểm ↓)
                         └─ không qua            → restore → ghi history + BRO.md
   │            (xây lại: làm ở rewrite/, chỉ nộp cả khối)
Bước 3: tài liệu + NEXT.md + đóng gói clench-1.0.0.tar.gz
```

Bất biến của cả quy trình: **Điểm của nhà vô địch chỉ đi xuống hoặc đứng yên.** Nếu bạn thấy mình đang "tạm bỏ qua một cổng để làm tiếp" — dừng lại, báo cáo, hỏi.

---

## 7. Quyết định cần chủ nhân chốt (Agent không tự quyết)

- **Q1 — Trọng số bảng điểm & sàn gốc.** Mặc định `wS=2, wC=1, wD=1`; sàn gốc: kích thước ≤ 1,03×, nén ≤ 1,0×, giải nén ≤ 1,5× baseline. Muốn ưu tiên khác (ví dụ chỉ cần nén nhanh, chấp nhận file to hơn 5%; hoặc tuyệt đối không cho file to hơn) thì đổi **trước** vòng 0.
- **Q2 — License.** MIT / Apache-2.0 / GPL / khác? Agent không chọn thay.
- **Q3 — Cột `zstd`.** Nếu sandbox không cài được, chấp nhận không có số `zstd` hay chủ nhân tự đo trên máy mình?
- **Q4 — Xoá tính năng.** Nếu số đo cho thấy một tính năng (ví dụ `slice`/`grep` trong file nén, hay `--long`) cản trở nặng việc cải thiện, Agent **báo cáo số liệu và hỏi**, không tự xoá.

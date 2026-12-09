#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
cd "$ROOT_DIR"

TMP_DIR="$ROOT_DIR/tests/tmp_verify"
rm -rf "$TMP_DIR"
mkdir -p "$TMP_DIR"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "[1/3] Compiling clench_test with -O3 -std=c++17 -Wall -Wextra -fsanitize=address,undefined..."
g++ -O3 -std=c++17 -Wall -Wextra -fsanitize=address,undefined clench.cpp -o "$TMP_DIR/clench_test" -pthread
BIN="$TMP_DIR/clench_test"

check_roundtrip() {
    local name="$1"
    local infile="$2"
    shift 2
    local extra_args=("$@")

    local clz="$TMP_DIR/${name}.clz"
    local out="$TMP_DIR/${name}.out"
    "$BIN" -c "${extra_args[@]}" "$infile" -o "$clz"
    "$BIN" -d "$clz" -o "$out"

    local s1 s2
    s1=$(sha256sum "$infile" | awk '{print $1}')
    s2=$(sha256sum "$out" | awk '{print $1}')
    if [[ "$s1" != "$s2" ]]; then
        echo "FAIL [$name]: sha256 mismatch ($s1 != $s2)"
        exit 1
    fi
    echo "PASS [$name]: round-trip sha256=$s1 ($(stat -c%s "$infile") -> $(stat -c%s "$clz") bytes)"
}

echo "[2/3] Running Phase 1 tests (Edge Cases, Pipe, Mixed+Split+PageAlign, 1T==NT)..."

# 1. Edge cases: 0, 1, 3, 4095, 4096, 8 MiB + 1 (using -b 65536 for fast multi-block + 8 MiB + 1)
: > "$TMP_DIR/edge_0.bin"
printf 'A' > "$TMP_DIR/edge_1.bin"
printf 'XYZ' > "$TMP_DIR/edge_3.bin"
python3 - << EOF
import os
open("$TMP_DIR/edge_4095.bin", "wb").write(b"ABCD" * 1023 + b"123")
open("$TMP_DIR/edge_4096.bin", "wb").write(os.urandom(4096))
open("$TMP_DIR/edge_8m1.bin", "wb").write((b"hello clench CLZ1 world!\n" * 350000)[:8*1024*1024 + 1])
EOF

for f in edge_0 edge_1 edge_3 edge_4095 edge_4096 edge_8m1; do
    check_roundtrip "$f" "$TMP_DIR/${f}.bin"
done

# 1T == NT determinism check
"$BIN" -c -t 1 "$TMP_DIR/edge_8m1.bin" -o "$TMP_DIR/edge_8m1_1t.clz"
"$BIN" -c -t 4 "$TMP_DIR/edge_8m1.bin" -o "$TMP_DIR/edge_8m1_4t.clz"
if ! cmp -s "$TMP_DIR/edge_8m1_1t.clz" "$TMP_DIR/edge_8m1_4t.clz"; then
    echo "FAIL [1T==4T]: compressed outputs differ!"
    exit 1
fi
echo "PASS [1T==4T]: deterministic output verified"

# Verify CLZ1 footer magic exists
python3 - << EOF
data = open("$TMP_DIR/edge_8m1_4t.clz", "rb").read()
assert data[-4:] == b"CLZ1", f"Expected CLZ1 footer magic, got {data[-4:]}"
assert data[:5] == b"CLZ1\x00", f"Expected CLZ1\\x00 header, got {data[:5]}"
print("PASS [CLZ1 footer]: magic & header verified")
EOF

# 2. Pipe streaming
python3 - << EOF
import os
with open("$TMP_DIR/pipe_in.bin", "wb") as f:
    f.write(b"The quick brown fox jumps over the lazy dog.\n" * 4000)
    f.write(os.urandom(32768))
    f.write(b"log line 1234567890\n" * 4000)
EOF
cat "$TMP_DIR/pipe_in.bin" | "$BIN" -c | "$BIN" -d > "$TMP_DIR/pipe_out.bin"
cmp -s "$TMP_DIR/pipe_in.bin" "$TMP_DIR/pipe_out.bin" || { echo "FAIL [pipe]"; exit 1; }
echo "PASS [pipe]: stdin/stdout streaming round-trip"

# 3. Mixed + Split + --page-align (4 MiB text + 4 MiB urandom + 4 MiB ELF-like/binary)
python3 - << EOF
import os
with open("$TMP_DIR/mixed_split.bin", "wb") as f:
    f.write((b"INFO 2026-12-07T21:41:25Z clench-clz5 mixed split test line\n" * 80000)[:4*1024*1024])
    f.write(os.urandom(4*1024*1024))
    with open("/bin/ls", "rb") as elf:
        elf_data = elf.read()
    rep = (elf_data * ((4*1024*1024 // len(elf_data)) + 1))[:4*1024*1024]
    f.write(rep)
EOF
check_roundtrip "mixed_split_default" "$TMP_DIR/mixed_split.bin" -b 16777216
check_roundtrip "mixed_split_align" "$TMP_DIR/mixed_split.bin" -b 16777216 --page-align

# Verify --page-align header bit & 4096 alignment of raw_buf in FLAG_SPLIT
python3 - << EOF
import struct
data = open("$TMP_DIR/mixed_split_align.clz", "rb").read()
assert data[4] == 128, f"Expected hdr[4]==128, got {data[4]}"
pos = 5
found_split = False
while True:
    raw_len = struct.unpack_from("<I", data, pos)[0]
    pos += 4
    if raw_len == 0:
        break
    bflags, comp_len, crc = struct.unpack_from("<BII", data, pos)
    pos += 9
    if bflags & 16: # FLAG_SPLIT
        found_split = True
        p = pos
        num_spans = struct.unpack_from("<I", data, p)[0]
        p += 4
        raw_total = 0
        for _ in range(num_spans):
            is_raw = data[p]
            slen = struct.unpack_from("<I", data, p + 1)[0]
            if is_raw:
                raw_total += slen
            p += 5
        sub_flags, comp_raw_len, comp_pay_len = struct.unpack_from("<BII", data, p)
        p += 9 + comp_pay_len
        pad_len = (pos + comp_len) - p - raw_total
        assert 0 <= pad_len < 4096, f"Bad pad_len={pad_len}"
        raw_buf_off = p + pad_len
        assert raw_buf_off % 4096 == 0, f"raw_buf not 4096-aligned: {raw_buf_off}"
        print(f"PASS [page-align]: FLAG_SPLIT raw_buf_off={raw_buf_off} (mod 4096 == 0, pad={pad_len})")
    pos += comp_len
assert found_split, "Expected at least one FLAG_SPLIT block"
EOF


echo "[Phase 2] Running AI Tensor Shuffle (BF16 & FP32) tests..."
python3 - << EOF
import os, struct, random
rng = random.Random(42)

# 16 MiB simulated BF16 (2 bytes LE: byte0 = random mantissa, byte1 = concentrated exponent 0x3E..0x41)
n_bf16 = 8 * 1024 * 1024  # 16 MiB
exp_bytes = bytes(rng.choices([0x3E, 0x3F, 0x40, 0x41, 0xBF, 0xC0], weights=[10, 35, 35, 10, 5, 5], k=n_bf16))
man_bytes = os.urandom(n_bf16)
bf16 = bytearray(n_bf16 * 2)
bf16[0::2] = man_bytes
bf16[1::2] = exp_bytes
open("$TMP_DIR/tensor_bf16.bin", "wb").write(bf16)

# 16 MiB simulated FP32 (4 bytes LE: byte0,1,2 = random mantissa, byte3 = concentrated exponent)
n_fp32 = 4 * 1024 * 1024  # 16 MiB
exp32 = bytes(rng.choices([0x3E, 0x3F, 0x40, 0x41], weights=[15, 40, 35, 10], k=n_fp32))
m0 = os.urandom(n_fp32)
m1 = os.urandom(n_fp32)
m2 = os.urandom(n_fp32)
fp32 = bytearray(n_fp32 * 4)
fp32[0::4] = m0
fp32[1::4] = m1
fp32[2::4] = m2
fp32[3::4] = exp32
open("$TMP_DIR/tensor_fp32.bin", "wb").write(fp32)
EOF

check_roundtrip "tensor_bf16" "$TMP_DIR/tensor_bf16.bin"
check_roundtrip "tensor_fp32" "$TMP_DIR/tensor_fp32.bin"

python3 - << EOF
import struct, shutil, subprocess
for name in ("tensor_bf16", "tensor_fp32"):
    data = open(f"$TMP_DIR/{name}.clz", "rb").read()
    pos = 5
    has_shuffle = False
    while True:
        raw_len = struct.unpack_from("<I", data, pos)[0]
        pos += 4
        if raw_len == 0:
            break
        bflags, comp_len, crc = struct.unpack_from("<BII", data, pos)
        pos += 9
        if bflags & 32:
            has_shuffle = True
        pos += comp_len
    assert has_shuffle, f"{name}: expected FLAG_SHUFFLE (32) to be set!"
    clz_sz = len(data)
    if shutil.which("zstd"):
        zst_path = f"$TMP_DIR/{name}.zst"
        subprocess.run(["zstd", "-19", "-q", "-f", f"$TMP_DIR/{name}.bin", "-o", zst_path], check=True)
        zst_sz = len(open(zst_path, "rb").read())
        print(f"PASS [{name}]: FLAG_SHUFFLE active, clench={clz_sz} B vs zstd-19={zst_sz} B")
        assert clz_sz < zst_sz, f"{name}: expected clench ({clz_sz}) < zstd-19 ({zst_sz})"
    else:
        print(f"PASS [{name}]: FLAG_SHUFFLE active, clench={clz_sz} B")
EOF


echo "[Phase 3] Running clench slice & clench grep tests..."
# Create a multi-block text+log file (~260 KiB, compressed with -b 65536 -> 5 blocks)
# Specifically place a pattern spanning across the 65536-byte block boundary!
python3 - << EOF
lines = []
total = 0
target_line = b"BOUNDARY_MATCH_TOKEN_XYZ_987654321\n"
# Fill up to ~65520 bytes
i = 0
while total < 65518:
    ln = f"line_{i:05d} alpha beta gamma delta\n".encode()
    lines.append(ln)
    total += len(ln)
    i += 1
# Next line crosses the 65536-byte boundary!
lines.append(b"CROSS_" + target_line)
total += 6 + len(target_line)
# Add more lines across 200 KiB with mixed case
for j in range(4000):
    if j == 1500:
        lines.append(b"CaseInsensitive_needle_HERE\n")
    elif j == 3000:
        lines.append(b"another NEEDLE_here_too\n")
    else:
        lines.append(f"log_entry_{j:05d} status=OK latency=12ms\n".encode())
data = b"".join(lines)
open("$TMP_DIR/query_src.txt", "wb").write(data)
EOF

"$BIN" -c -b 65536 "$TMP_DIR/query_src.txt" -o "$TMP_DIR/query_src.clz"
SRC_SZ=$(stat -c%s "$TMP_DIR/query_src.txt")

# 5. clench slice: start (0, 500), middle (70000, 1234), end (SRC_SZ-300, 300), cross-boundary (65500, 100)
for spec in "start:0:500" "mid:70000:1234" "end:$((SRC_SZ - 300)):300" "cross:65500:100"; do
    IFS=: read -r label off len <<< "$spec"
    "$BIN" slice "$TMP_DIR/query_src.clz" --offset "$off" --len "$len" -o "$TMP_DIR/slice_${label}.out"
    dd if="$TMP_DIR/query_src.txt" of="$TMP_DIR/slice_${label}.ref" bs=1 skip="$off" count="$len" status=none
    cmp -s "$TMP_DIR/slice_${label}.out" "$TMP_DIR/slice_${label}.ref" || { echo "FAIL [slice $label]"; exit 1; }
    echo "PASS [slice $label]: offset=$off len=$len matches dd"
done

# 6. clench grep: exact, cross-boundary, -n, -c, -i
"$BIN" grep "BOUNDARY_MATCH_TOKEN" "$TMP_DIR/query_src.clz" > "$TMP_DIR/grep_cross.out"
grep "BOUNDARY_MATCH_TOKEN" "$TMP_DIR/query_src.txt" > "$TMP_DIR/grep_cross.ref"
cmp -s "$TMP_DIR/grep_cross.out" "$TMP_DIR/grep_cross.ref" || { echo "FAIL [grep cross-boundary]"; exit 1; }
echo "PASS [grep cross-boundary]: matches grep"

"$BIN" grep -n "status=OK" "$TMP_DIR/query_src.clz" > "$TMP_DIR/grep_n.out"
grep -n "status=OK" "$TMP_DIR/query_src.txt" > "$TMP_DIR/grep_n.ref"
cmp -s "$TMP_DIR/grep_n.out" "$TMP_DIR/grep_n.ref" || { echo "FAIL [grep -n]"; exit 1; }
echo "PASS [grep -n]: line numbers match grep -n"

"$BIN" grep -i -c "needle_here" "$TMP_DIR/query_src.clz" > "$TMP_DIR/grep_ic.out"
grep -i -c "needle_here" "$TMP_DIR/query_src.txt" > "$TMP_DIR/grep_ic.ref"
cmp -s "$TMP_DIR/grep_ic.out" "$TMP_DIR/grep_ic.ref" || { echo "FAIL [grep -i -c]"; exit 1; }
echo "PASS [grep -i -c]: count matches grep -i -c ($(cat "$TMP_DIR/grep_ic.out"))"

echo "[3/3] Running Corrupt Guard tests..."
cp "$TMP_DIR/edge_8m1_4t.clz" "$TMP_DIR/corrupt_payload.clz"
python3 - << EOF
b = bytearray(open("$TMP_DIR/corrupt_payload.clz", "rb").read())
b[30] ^= 0x01
open("$TMP_DIR/corrupt_payload.clz", "wb").write(b)
EOF
if "$BIN" -d "$TMP_DIR/corrupt_payload.clz" -o "$TMP_DIR/corrupt_out.bin" 2>/dev/null; then
    echo "FAIL [corrupt_payload]: expected non-zero exit code"
    exit 1
fi
echo "PASS [corrupt_payload]: rejected corrupted payload"

cp "$TMP_DIR/query_src.clz" "$TMP_DIR/corrupt_footer.clz"
python3 - << EOF
b = bytearray(open("$TMP_DIR/corrupt_footer.clz", "rb").read())
# Flip 1 bit inside the SeekEntry table (20 bytes before EOF, i.e. inside entries before 16-byte tail)
b[-20] ^= 0x01
open("$TMP_DIR/corrupt_footer.clz", "wb").write(b)
EOF
if "$BIN" slice "$TMP_DIR/corrupt_footer.clz" --offset 0 --len 10 -o "$TMP_DIR/corrupt_slice.out" 2>/dev/null; then
    echo "FAIL [corrupt_footer]: expected non-zero exit code"
    exit 1
fi
echo "PASS [corrupt_footer]: rejected corrupted Footer Seek Table"

echo "ALL PHASE 1, 2, 3 TESTS PASSED!"

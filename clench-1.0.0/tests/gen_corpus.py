#!/usr/bin/env python3
"""Deterministic corpus generator for Clench 1.0.0 Ratchet (dev, holdout, edge)."""

import gzip
import hashlib
import json
import os
import random
import shutil
import struct
import subprocess
import sys


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def make_tar(out_path: str, paths: list[str]) -> None:
    cmd = [
        "tar",
        "--sort=name",
        "--mtime=@0",
        "--owner=0",
        "--group=0",
        "--numeric-owner",
        "-cf",
        out_path,
    ] + paths
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def gen_dev(dev_dir: str) -> list[dict]:
    os.makedirs(dev_dir, exist_ok=True)
    entries = []

    # 1. log_synth.txt (exact SPEC 4.1 code)
    p = os.path.join(dev_dir, "log_synth.txt")
    random.seed(1)
    lines = []
    for i in range(150000):
        lines.append(
            f"2026-12-08 10:{i//3600%60:02d}:{i%60:02d} INFO "
            f"user={random.randint(1,5000)} "
            f"action={random.choice(['login','view','buy','logout'])} "
            f"ip=10.0.{random.randint(0,255)}.{random.randint(0,255)} "
            f"ms={random.randint(1,900)}\n"
        )
    with open(p, "w", encoding="utf-8") as f:
        f.write("".join(lines))
    entries.append({"split": "dev", "name": "log_synth.txt", "note": "SPEC 4.1 exact"})

    # 2. src_text.tar
    p = os.path.join(dev_dir, "src_text.tar")
    make_tar(p, ["/usr/include/linux", "/usr/include/openssl"])
    entries.append({"split": "dev", "name": "src_text.tar", "note": "system-dependent /usr/include/{linux,openssl}; same-machine relative only"})

    # 3. elf_x86.bin
    p = os.path.join(dev_dir, "elf_x86.bin")
    shutil.copyfile("/usr/bin/python3.11", p)
    entries.append({"split": "dev", "name": "elf_x86.bin", "note": "copy of /usr/bin/python3.11"})

    # 4. mixed_sub4k.bin (1,052,672 B = 2056 * 512 B, 50% struct / 50% random)
    p = os.path.join(dev_dir, "mixed_sub4k.bin")
    rng = random.Random(101)
    buf = bytearray()
    for i in range(2056):
        if i % 2 == 0:
            buf.extend(struct.pack("<IIII", i, i * 3, 0x12345678, i & 0xFF) * 32)
        else:
            buf.extend(rng.randbytes(512))
    with open(p, "wb") as f:
        f.write(buf)
    entries.append({"split": "dev", "name": "mixed_sub4k.bin", "note": "recreated Sub-4KiB Mixed (1052672 B)"})

    # 5. alt_4k_split.bin (4,194,304 B = 1024 * 4096 B, alternating 4KiB struct / 4KiB random)
    p = os.path.join(dev_dir, "alt_4k_split.bin")
    rng = random.Random(102)
    buf = bytearray()
    for i in range(1024):
        if i % 2 == 0:
            buf.extend(struct.pack("<IIII", i, i * 5, 0xCAFEBABE, i & 0xFF) * 256)
        else:
            buf.extend(rng.randbytes(4096))
    with open(p, "wb") as f:
        f.write(buf)
    entries.append({"split": "dev", "name": "alt_4k_split.bin", "note": "recreated 4KiB Alternating Split (4194304 B)"})

    # 6. prime13.bin (3,900,000 B = 300,000 * 13 B)
    p = os.path.join(dev_dir, "prime13.bin")
    buf = bytearray()
    seed = 0x98765432
    for i in range(300000):
        seed = (seed * 1664525 + 1013904223) & 0xFFFFFFFF
        tag = (seed >> 26) & 63
        buf += struct.pack("<BBH", 0x7E, tag, (tag * 137) & 0xFFFF)
        buf += struct.pack("<IB", (i * 5 + (tag & 3)) & 0xFFFFFFFF, (i >> 8) & 0xFF)
        buf += struct.pack("<HH", (seed >> 16) & 0x03FF, ((seed >> 8) & 0x00FF) ^ (tag << 1))
    with open(p, "wb") as f:
        f.write(buf)
    entries.append({"split": "dev", "name": "prime13.bin", "note": "300000x 13B struct from test_clench.py"})

    # 7. cyclic_text.txt (4,080,000 B)
    p = os.path.join(dev_dir, "cyclic_text.txt")
    base = b"Clench cyclic rotated text line with repeating structure 0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ!\n"
    n_base = len(base)
    chunks = []
    total = 0
    idx = 0
    while total < 4080000:
        rot = idx % n_base
        line = base[rot:] + base[:rot]
        chunks.append(line)
        total += len(line)
        idx += 1
    data = b"".join(chunks)[:4080000]
    with open(p, "wb") as f:
        f.write(data)
    entries.append({"split": "dev", "name": "cyclic_text.txt", "note": "recreated Cyclic Rotated Text (4080000 B)"})

    # 8. bf16_sim.bin (4,194,304 B = 2,097,152 uint16 BF16 weights)
    p = os.path.join(dev_dir, "bf16_sim.bin")
    rng = random.Random(103)
    # Generate realistic BF16 weights: sign (1 bit) + exponent (8 bits around 124..129) + mantissa (7 bits)
    exps = [123, 124, 125, 125, 126, 126, 126, 127, 127, 128]
    raw_rand = rng.randbytes(2097152)
    buf = bytearray(4194304)
    for i in range(2097152):
        r = raw_rand[i]
        sign = (r >> 7) & 1
        exp = exps[r % len(exps)]
        mant = r & 0x7F
        val = (sign << 15) | (exp << 7) | mant
        buf[2 * i] = val & 0xFF
        buf[2 * i + 1] = (val >> 8) & 0xFF
    with open(p, "wb") as f:
        f.write(buf)
    entries.append({"split": "dev", "name": "bf16_sim.bin", "note": "recreated BF16 AI Tensor Sim (4194304 B)"})

    # 9. random.bin (5,000,000 B)
    p = os.path.join(dev_dir, "random.bin")
    rng = random.Random(202601)
    with open(p, "wb") as f:
        f.write(rng.randbytes(5000000))
    entries.append({"split": "dev", "name": "random.bin", "note": "5MB seeded random"})

    return entries


def gen_holdout(holdout_dir: str) -> list[dict]:
    os.makedirs(holdout_dir, exist_ok=True)
    entries = []

    # 1. h_access_log.jsonl
    p = os.path.join(holdout_dir, "h_access_log.jsonl")
    rng = random.Random(9001)
    methods = ["GET", "POST", "PUT", "DELETE"]
    paths = ["/api/v1/items", "/api/v1/auth", "/health", "/static/app.js", "/api/v1/orders"]
    statuses = [200, 200, 200, 201, 304, 400, 404, 500]
    lines = []
    for i in range(45000):
        obj = {
            "ts": f"2026-11-{1 + (i % 28):02d}T{i // 3600 % 24:02d}:{i // 60 % 60:02d}:{i % 60:02d}Z",
            "method": rng.choice(methods),
            "path": rng.choice(paths),
            "status": rng.choice(statuses),
            "lat_ms": rng.randint(1, 1500),
            "bytes": rng.randint(64, 65536),
            "uid": f"u_{rng.randint(1000, 9999)}",
        }
        lines.append(json.dumps(obj, separators=(",", ":")) + "\n")
    with open(p, "w", encoding="utf-8") as f:
        f.write("".join(lines))
    entries.append({"split": "holdout", "name": "h_access_log.jsonl", "note": "JSON-lines access log"})

    # 2. h_numeric.csv
    p = os.path.join(holdout_dir, "h_numeric.csv")
    rng = random.Random(9002)
    lines = ["id,ts,sensor_a,sensor_b,sensor_c,flag\n"]
    for i in range(85000):
        a = round(20.0 + (i % 100) * 0.05 + rng.uniform(-0.5, 0.5), 4)
        b = round(1013.25 + rng.uniform(-5.0, 5.0), 3)
        c = rng.randint(0, 10000)
        fl = i % 4
        lines.append(f"{i},{1700000000 + i * 5},{a},{b},{c},{fl}\n")
    with open(p, "w", encoding="utf-8") as f:
        f.write("".join(lines))
    entries.append({"split": "holdout", "name": "h_numeric.csv", "note": "Numeric sensor CSV"})

    # 3. h_sql_dump.sql
    p = os.path.join(holdout_dir, "h_sql_dump.sql")
    rng = random.Random(9003)
    lines = ["CREATE TABLE events (id INT, user_id INT, kind VARCHAR(16), amount INT, note TEXT);\n"]
    kinds = ["click", "view", "purchase", "refund", "signup"]
    for i in range(55000):
        uid = rng.randint(1, 20000)
        kind = rng.choice(kinds)
        amt = rng.randint(0, 5000)
        lines.append(f"INSERT INTO events VALUES ({i}, {uid}, '{kind}', {amt}, 'evt_{i % 500}');\n")
    with open(p, "w", encoding="utf-8") as f:
        f.write("".join(lines))
    entries.append({"split": "holdout", "name": "h_sql_dump.sql", "note": "SQL INSERT dump"})

    # 4. h_src_text.tar
    p = os.path.join(holdout_dir, "h_src_text.tar")
    make_tar(p, [
        "/usr/lib/python3.11/encodings",
        "/usr/lib/python3.11/asyncio",
        "/usr/lib/python3.11/email",
        "/usr/lib/python3.11/distutils",
    ])
    entries.append({"split": "holdout", "name": "h_src_text.tar", "note": "system-dependent /usr/lib/python3.11 subdirs"})

    # 5. h_elf_other.bin
    p = os.path.join(holdout_dir, "h_elf_other.bin")
    shutil.copyfile("/usr/bin/perl", p)
    entries.append({"split": "holdout", "name": "h_elf_other.bin", "note": "copy of /usr/bin/perl"})

    # 6. h_bf16_dist2.bin (4,194,304 B)
    p = os.path.join(holdout_dir, "h_bf16_dist2.bin")
    rng = random.Random(9004)
    exps = [120, 121, 122, 124, 126, 128, 129, 130]
    raw_rand = rng.randbytes(2097152)
    buf = bytearray(4194304)
    for i in range(2097152):
        r = raw_rand[i]
        sign = (r >> 7) & 1
        exp = exps[(r + (i & 3)) % len(exps)]
        mant = (r ^ (i & 0x3F)) & 0x7F
        val = (sign << 15) | (exp << 7) | mant
        buf[2 * i] = val & 0xFF
        buf[2 * i + 1] = (val >> 8) & 0xFF
    with open(p, "wb") as f:
        f.write(buf)
    entries.append({"split": "holdout", "name": "h_bf16_dist2.bin", "note": "BF16 alternate distribution"})

    # 7. h_precompressed.gz (~2 MiB)
    p = os.path.join(holdout_dir, "h_precompressed.gz")
    rng = random.Random(9006)
    raw_payload = bytearray()
    for i in range(8000):
        raw_payload.extend(f"row={i},val={rng.randint(0, 1000000)},hash={rng.getrandbits(64):016x}\n".encode())
    # Repeat slightly so gzip output is substantial (~2 MB)
    gz_bytes = gzip.compress(bytes(raw_payload) * 6, compresslevel=6, mtime=0)
    with open(p, "wb") as f:
        f.write(gz_bytes)
    entries.append({"split": "holdout", "name": "h_precompressed.gz", "note": "Pre-compressed gzip archive"})

    # 8. h_random.bin (3,000,000 B)
    p = os.path.join(holdout_dir, "h_random.bin")
    rng = random.Random(9005)
    with open(p, "wb") as f:
        f.write(rng.randbytes(3000000))
    entries.append({"split": "holdout", "name": "h_random.bin", "note": "3MB seeded random"})

    return entries


def gen_edge(edge_dir: str) -> list[dict]:
    os.makedirs(edge_dir, exist_ok=True)
    rng = random.Random(777)
    specs = [
        ("edge_0.bin", b""),
        ("edge_1.bin", b"X"),
        ("edge_3.bin", b"ABC"),
        ("edge_4095.bin", (b"Edge4095" * 512)[:4095]),
        ("edge_4096.bin", (b"Edge4096" * 512)[:4096]),
        ("edge_8m1.bin", (b"ClenchEdge8MiBPlusOne_0123456789\n" * 262144)[:8388608] + b"!"),
    ]
    entries = []
    for name, data in specs:
        p = os.path.join(edge_dir, name)
        with open(p, "wb") as f:
            f.write(data)
        entries.append({"split": "edge", "name": name, "note": f"edge case {len(data)} B"})
    _ = rng
    return entries


def main() -> int:
    tests_dir = os.path.dirname(os.path.abspath(__file__))
    corpus_dir = os.path.join(tests_dir, "corpus")
    dev_dir = os.path.join(corpus_dir, "dev")
    holdout_dir = os.path.join(corpus_dir, "holdout")
    edge_dir = os.path.join(corpus_dir, "edge")

    entries = []
    entries.extend(gen_dev(dev_dir))
    entries.extend(gen_holdout(holdout_dir))
    entries.extend(gen_edge(edge_dir))

    manifest = {"version": "1.0.0", "files": []}
    for e in entries:
        fpath = os.path.join(corpus_dir, e["split"], e["name"])
        manifest["files"].append({
            "split": e["split"],
            "name": e["name"],
            "relpath": os.path.join(e["split"], e["name"]),
            "size": os.path.getsize(fpath),
            "sha256": sha256_file(fpath),
            "note": e["note"],
        })

    manifest_path = os.path.join(tests_dir, "corpus_manifest.json")
    with open(manifest_path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2)
    print(f"Generated {len(manifest['files'])} corpus files -> {manifest_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())

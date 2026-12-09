#!/usr/bin/env python3
"""Differentiated accuracy test suite for Clench TUI ETAEstimator (target >= 95%)."""

import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from clench_tui import ETAEstimator  # noqa: E402


def eval_trace(name: str, samples: list[tuple[float, int, int, str]], total_t: float) -> float:
    est = ETAEstimator(t0=0.0)
    errors = []
    for t, done, total, stage in samples:
        frac, elapsed, eta = est.update(done, total, stage, now=t)
        if 0.10 <= frac <= 0.98 and eta >= 0.0:
            rem_true = max(0.0, total_t - t)
            errors.append(abs(eta - rem_true) / max(total_t, 1e-6))
    assert errors, f"{name}: no valid ETA samples collected"
    acc = (1.0 - sum(errors) / len(errors)) * 100.0
    max_err = max(errors) * 100.0
    print(f"  [{name:30s}] samples={len(errors):3d} | mean_acc={acc:6.2f}% | max_err={max_err:5.2f}%")
    return acc


def gen_constant_trace(n_blocks=25, dt=0.2):
    total = n_blocks * 4_000_000
    samples = [(0.0, 0, total, "Compressing")]
    t = 0.0
    for i in range(1, n_blocks + 1):
        t += dt
        samples.append((t, i * 4_000_000, total, "Compressing (8T)"))
    return samples, t


def gen_bursty_mt_trace():
    total = 32 * 4_000_000
    samples = [(0.0, 0, total, "Compressing")]
    t = 0.60
    for i in range(1, 9):
        t += 0.005
        samples.append((t, i * 4_000_000, total, "Compressing (8T)"))
    for i in range(9, 33):
        t += 0.12
        samples.append((t, i * 4_000_000, total, "Compressing (8T)"))
    return samples, t


def gen_jitter_trace(n_blocks=40):
    rng = random.Random(123)
    total = n_blocks * 4_000_000
    samples = [(0.0, 0, total, "Streaming tar -> clench")]
    t = 0.0
    for i in range(1, n_blocks + 1):
        t += 0.20 * rng.uniform(0.75, 1.25)
        samples.append((t, i * 4_000_000, total, "Compressing (8T)"))
    return samples, t


def run_clench_on_file(bin_path: str, src_path: str, out_path: str, block_size: int = 4_194_304):
    total = os.path.getsize(src_path)
    t0 = time.monotonic()
    samples = [(0.0, 0, total, "Compressing")]
    proc = subprocess.Popen(
        [bin_path, "-c", "-p", "-b", str(block_size), src_path, "-o", out_path],
        stderr=subprocess.PIPE,
        stdout=subprocess.DEVNULL,
        text=True,
        bufsize=1,
    )
    assert proc.stderr is not None
    for raw in proc.stderr:
        s = raw.strip()
        if s.startswith("CLENCH_PROG "):
            parts = s.split(" ", 3)
            if len(parts) == 4:
                now = time.monotonic() - t0
                samples.append((now, int(parts[1]), int(parts[2]) or total, parts[3]))
    rc = proc.wait()
    assert rc == 0, f"clench failed with {rc}"
    return samples, samples[-1][0]


def main() -> int:
    cxx = shutil.which("g++") or shutil.which("clang++")
    assert cxx, "No C++ compiler found"
    work = tempfile.mkdtemp(prefix="_eta_test_", dir=ROOT)
    try:
        bin_path = os.path.join(work, "clench")
        subprocess.run(
            [cxx, "-O3", "-std=c++17", "-pthread", os.path.join(ROOT, "clench.cpp"), "-o", bin_path],
            check=True,
            capture_output=True,
        )

        # Build interleaved heterogeneous 24 MiB file (2 MiB chunks rotating text/mixed/noise)
        hetero_path = os.path.join(work, "interleaved_24m.bin")
        rng = random.Random(42)
        line = b'{"ts":"2026-12-06T23:00:00Z","lvl":"INFO","msg":"clench eta benchmark"}\n'
        txt_chunk = (line * (2 * 1024 * 1024 // len(line) + 1))[: 2 * 1024 * 1024]
        mix = bytearray()
        for i in range(4096):
            if i % 10 < 7:
                mix.extend(struct.pack("<IIII", i, i * 3, 0x12345678, i & 0xFF) * 32)
            else:
                mix.extend(rng.randbytes(512))
        mix_chunk = bytes(mix[: 2 * 1024 * 1024])
        with open(hetero_path, "wb") as f:
            for _ in range(4):
                f.write(txt_chunk)
                f.write(mix_chunk)
                f.write(os.urandom(2 * 1024 * 1024))

        cases = [
            ("1. Constant steady", *gen_constant_trace()),
            ("2. Bursty MT startup", *gen_bursty_mt_trace()),
            ("3. Jittery (+/-25% var)", *gen_jitter_trace()),
            ("4. Real clench interleaved", *run_clench_on_file(bin_path, hetero_path, hetero_path + ".clz", 2_097_152)),
        ]

        uploads_dir = os.path.join(os.path.dirname(os.path.dirname(ROOT)), "user_uploaded_files", "ttl=63d", "user_uploaded")
        for idx, zname, inner in [(5, "1_text_logs.zip", "1_text_logs.jsonl"), (6, "2_binary_mixed.zip", "2_binary_mixed.bin")]:
            zpath = os.path.join(uploads_dir, zname)
            if os.path.exists(zpath):
                with zipfile.ZipFile(zpath, "r") as zf:
                    zf.extract(inner, work)
                fpath = os.path.join(work, inner)
                cases.append((f"{idx}. Real {inner}", *run_clench_on_file(bin_path, fpath, fpath + ".clz", 4_194_304)))

        print("Running ETAEstimator differentiated accuracy suite (target >= 95.00%):")
        accs = [eval_trace(name, samp, tot_t) for name, samp, tot_t in cases]
        overall = sum(accs) / len(accs)
        print(f"\nOverall mean ETA accuracy: {overall:.2f}%")
        if overall < 95.0 or min(accs) < 92.0:
            print("FAIL: ETA accuracy below target!")
            return 1
        print("PASS: ETAEstimator accuracy >= 95%!")
        return 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())

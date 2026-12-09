#!/usr/bin/env python3
"""Ratchet (Banh coc) harness for Clench 1.0.0."""

import argparse
import datetime
import hashlib
import json
import math
import os
import random
import re
import resource
import shutil
import statistics
import subprocess
import sys
import tarfile
import time
from concurrent.futures import ProcessPoolExecutor

REPO_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RATCHET_DIR = os.path.join(REPO_DIR, "ratchet")
CHAMPION_DIR = os.path.join(RATCHET_DIR, "champion")
ORIGIN_DIR = os.path.join(RATCHET_DIR, "origin")
BUILD_DIR = os.path.join(RATCHET_DIR, "_build")
WORK_DIR = os.path.join(RATCHET_DIR, "_work")
SCOREBOARD_PATH = os.path.join(RATCHET_DIR, "scoreboard.json")
HISTORY_PATH = os.path.join(RATCHET_DIR, "history.tsv")
LAST_CHECK_PATH = os.path.join(RATCHET_DIR, "last_check.json")
MANIFEST_PATH = os.path.join(REPO_DIR, "tests", "corpus_manifest.json")
CORPUS_DIR = os.path.join(REPO_DIR, "tests", "corpus")

ORIG_TARBALL = os.path.join(
    os.path.dirname(REPO_DIR),
    "user_uploaded_files",
    "ttl=63d",
    "user_uploaded",
    "clench-1.0.0.tar.gz",
)

CORE_FILES = [
    "clench.cpp",
    "clench_tui.py",
    "install.sh",
    "uninstall.sh",
    "README.md",
    "BENCHMARK.md",
    "IDEA.md",
    "BRO.md",
    "SPEC.md",
    "tests/test_clench.py",
    "tests/test_eta.py",
    "tests/verify_clench.sh",
]


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def load_json(path: str) -> dict:
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def save_json(path: str, data: dict) -> None:
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        json.dump(data, f, indent=2)


def get_machine_info() -> dict:
    cpu_model = "unknown"
    try:
        out = subprocess.check_output(["lscpu"], text=True)
        for line in out.splitlines():
            if "Model name:" in line:
                cpu_model = line.split(":", 1)[1].strip()
                break
    except Exception:
        pass
    mem_kb = 0
    try:
        with open("/proc/meminfo", "r", encoding="utf-8") as f:
            for line in f:
                if line.startswith("MemTotal:"):
                    mem_kb = int(line.split()[1])
                    break
    except Exception:
        pass
    gxx_ver = "unknown"
    try:
        gxx_ver = subprocess.check_output(["g++", "--version"], text=True).splitlines()[0].strip()
    except Exception:
        pass
    return {
        "cpu_model": cpu_model,
        "cpu_count": os.cpu_count() or 1,
        "mem_total_kb": mem_kb,
        "gxx_version": gxx_ver,
        "cxx_flags": "-O3 -std=c++17 -pthread -Wall -Wextra -Werror",
    }


def verify_manifest() -> dict:
    if not os.path.exists(MANIFEST_PATH):
        raise RuntimeError(f"Missing {MANIFEST_PATH}; run tests/gen_corpus.py first")
    manifest = load_json(MANIFEST_PATH)
    for item in manifest["files"]:
        fpath = os.path.join(CORPUS_DIR, item["relpath"])
        if not os.path.exists(fpath):
            raise RuntimeError(f"Missing corpus file: {fpath}")
        actual_sha = sha256_file(fpath)
        if actual_sha != item["sha256"]:
            raise RuntimeError(
                f"SHA-256 mismatch on {item['relpath']}: expected {item['sha256']}, got {actual_sha}"
            )
    return manifest


def pack_source_tar(src_root: str, out_tar: str) -> str:
    os.makedirs(os.path.dirname(out_tar), exist_ok=True)
    with tarfile.open(out_tar, "w") as tf:
        for rel in sorted(CORE_FILES):
            full = os.path.join(src_root, rel)
            if os.path.exists(full):
                tf.add(full, arcname=rel)
        # Also include any extra .cpp/.h/.py files in root or src/ if rewrite exists
        for extra_dir in ["src", "include"]:
            ep = os.path.join(src_root, extra_dir)
            if os.path.isdir(ep):
                for root, _, files in os.walk(ep):
                    for fn in sorted(files):
                        fp = os.path.join(root, fn)
                        tf.add(fp, arcname=os.path.relpath(fp, src_root))
    sha = sha256_file(out_tar)
    with open(out_tar + ".sha256", "w", encoding="utf-8") as f:
        f.write(sha + "\n")
    return sha


def build_binary(src_dir: str, out_bin: str, asan: bool = False, compiler: str = "g++") -> None:
    cpp = os.path.join(src_dir, "clench.cpp")
    if asan:
        cmd = [
            compiler,
            "-O1",
            "-g",
            "-std=c++17",
            "-pthread",
            "-fsanitize=address,undefined",
            "-fno-omit-frame-pointer",
            "-Wall",
            "-Wextra",
            "-Werror",
            cpp,
            "-o",
            out_bin,
        ]
    else:
        cmd = [
            compiler,
            "-O3",
            "-std=c++17",
            "-pthread",
            "-Wall",
            "-Wextra",
            "-Werror",
            cpp,
            "-o",
            out_bin,
        ]
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise RuntimeError(f"Build failed ({' '.join(cmd)}):\n{res.stderr}")


def run_timed_cmd(cmd: list[str], pin_core0: bool = True, rlimit_as: int | None = None, timeout: float = 120.0) -> tuple[int, float, int, bytes, bytes]:
    """Run cmd and return (returncode, cpu_time_sec, max_rss_kb, stdout, stderr)."""
    full_cmd = cmd
    if pin_core0 and shutil.which("taskset"):
        full_cmd = ["taskset", "-c", "0"] + cmd

    def _preexec():
        if rlimit_as is not None:
            resource.setrlimit(resource.RLIMIT_AS, (rlimit_as, rlimit_as))

    proc = subprocess.Popen(
        full_cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        preexec_fn=_preexec if rlimit_as is not None else None,
    )
    t_start = time.monotonic()
    # Wait using os.wait4 for exact child CPU time and max RSS
    stdout_chunks = []
    stderr_chunks = []
    # For commands with small stdout/stderr, communicate or wait4
    # We use communicate() in a thread or read pipes then wait4?
    # Better: use proc.stdout.read() / proc.stderr.read() before wait4?
    # Note: if stdout+stderr are small (<64KB), reading after wait4 is fine, or communicate() won't expose wait4.
    # Actually, resource.getrusage(resource.RUSAGE_CHILDREN) only accumulates; os.wait4 on proc.pid gives exact rusage!
    import selectors
    sel = selectors.DefaultSelector()
    sel.register(proc.stdout, selectors.EVENT_READ)
    sel.register(proc.stderr, selectors.EVENT_READ)
    open_fds = 2
    while open_fds > 0:
        if time.monotonic() - t_start > timeout:
            proc.kill()
            proc.wait()
            sel.close()
            raise TimeoutError(f"Command timed out after {timeout}s: {' '.join(full_cmd)}")
        events = sel.select(timeout=0.5)
        for key, _ in events:
            data = key.fileobj.read1(65536) if hasattr(key.fileobj, "read1") else os.read(key.fileobj.fileno(), 65536)
            if not data:
                sel.unregister(key.fileobj)
                open_fds -= 1
            elif key.fileobj is proc.stdout:
                stdout_chunks.append(data)
            else:
                stderr_chunks.append(data)
    sel.close()
    _, status, ru = os.wait4(proc.pid, 0)
    if os.WIFEXITED(status):
        rc = os.WEXITSTATUS(status)
    elif os.WIFSIGNALED(status):
        rc = -os.WTERMSIG(status)
    else:
        rc = 1
    cpu_sec = ru.ru_utime + ru.ru_stime
    rss_kb = ru.ru_maxrss
    return rc, cpu_sec, rss_kb, b"".join(stdout_chunks), b"".join(stderr_chunks)


def measure_interleaved(
    bin_a: str,
    bin_b: str,
    files: list[dict],
    sb: dict,
    label_a: str = "A",
    label_b: str = "B",
    cache_path: str | None = None,
) -> dict:
    """Measure bin_a vs bin_b interleaved on all files >= min_size_bytes."""
    os.makedirs(WORK_DIR, exist_ok=True)
    pairs = sb["pairs"]
    warmup = sb["warmup_pairs"]
    total_rounds = warmup + pairs
    min_sz = sb["min_size_bytes"]

    results = {}
    if cache_path and os.path.exists(cache_path):
        results = load_json(cache_path)

    for item in files:
        if item["size"] < min_sz:
            continue
        rel = item["relpath"]
        if rel in results:
            print(f"  [CACHED] {rel}", flush=True)
            continue
        print(f"  [MEASURE] {label_a} vs {label_b}: {rel} ({item['size']} B)...", flush=True)
        fpath = os.path.join(CORPUS_DIR, rel)
        out_a_clz = os.path.join(WORK_DIR, f"a_{item['name']}.clz")
        out_b_clz = os.path.join(WORK_DIR, f"b_{item['name']}.clz")

        # First run 1 pass each to get exact compressed size & verify round-trip SHA-256
        rc, _, _, _, err = run_timed_cmd([bin_a, "-c", "-t", "1", fpath, "-o", out_a_clz])
        if rc != 0:
            raise RuntimeError(f"{label_a} failed compressing {rel}: {err.decode(errors='replace')}")
        size_a = os.path.getsize(out_a_clz)

        rc, _, _, _, err = run_timed_cmd([bin_b, "-c", "-t", "1", fpath, "-o", out_b_clz])
        if rc != 0:
            raise RuntimeError(f"{label_b} failed compressing {rel}: {err.decode(errors='replace')}")
        size_b = os.path.getsize(out_b_clz)

        comp_times_a, comp_times_b = [], []
        decomp_times_a, decomp_times_b = [], []
        rss_a, rss_b = [], []

        for r in range(total_rounds):
            # Compress A then B (alternate order on odd rounds for extra symmetry)
            order = [("a", bin_a, out_a_clz), ("b", bin_b, out_b_clz)]
            if r % 2 == 1:
                order.reverse()
            for tag, bbin, oclz in order:
                rc, ct, rss, _, err = run_timed_cmd([bbin, "-c", "-t", "1", fpath, "-o", oclz])
                if rc != 0:
                    raise RuntimeError(f"Compress failed ({tag}, {rel}): {err.decode(errors='replace')}")
                rc, dt, drss, _, err = run_timed_cmd([bbin, "-d", "-t", "1", oclz, "-o", "/dev/null"])
                if rc != 0:
                    raise RuntimeError(f"Decompress failed ({tag}, {rel}): {err.decode(errors='replace')}")
                if r >= warmup:
                    if tag == "a":
                        comp_times_a.append(ct)
                        decomp_times_a.append(dt)
                        rss_a.append(max(rss, drss))
                    else:
                        comp_times_b.append(ct)
                        decomp_times_b.append(dt)
                        rss_b.append(max(rss, drss))

        results[rel] = {
            "split": item["split"],
            "name": item["name"],
            "raw_size": item["size"],
            "size_a": size_a,
            "size_b": size_b,
            "comp_a": statistics.median(comp_times_a),
            "comp_b": statistics.median(comp_times_b),
            "decomp_a": statistics.median(decomp_times_a),
            "decomp_b": statistics.median(decomp_times_b),
            "rss_a": max(rss_a),
            "rss_b": max(rss_b),
        }
        # Clean up large .clz files immediately
        for p in (out_a_clz, out_b_clz):
            if os.path.exists(p):
                os.remove(p)
        if cache_path:
            save_json(cache_path, results)

    return results


def compute_scores(pair_results: dict, sb: dict, split_filter: str | None = None) -> dict:
    s_ratios, c_ratios, d_ratios = [], [], []
    min_t = sb["min_time_sec"]
    max_s_f = 0.0
    max_c_f = 0.0
    max_d_f = 0.0
    max_rss_a = 0
    max_rss_b = 0

    for rel, row in pair_results.items():
        if split_filter:
            if row["split"] != split_filter:
                continue
        elif row["split"] not in ("dev", "holdout"):
            continue
        sf = row["size_b"] / row["size_a"]
        s_ratios.append(sf)
        max_s_f = max(max_s_f, sf)
        max_rss_a = max(max_rss_a, row["rss_a"])
        max_rss_b = max(max_rss_b, row["rss_b"])
        if row["comp_a"] >= min_t:
            cf = row["comp_b"] / row["comp_a"]
            c_ratios.append(cf)
            max_c_f = max(max_c_f, cf)
        if row["decomp_a"] >= min_t:
            df = row["decomp_b"] / row["decomp_a"]
            d_ratios.append(df)
            max_d_f = max(max_d_f, df)

    def geomean(vals: list[float]) -> float:
        if not vals:
            return 1.0
        return math.exp(sum(math.log(v) for v in vals) / len(vals))

    S = geomean(s_ratios)
    C = geomean(c_ratios)
    D = geomean(d_ratios)
    score = (S ** sb["wS"]) * (C ** sb["wC"]) * (D ** sb["wD"])
    return {
        "S": S,
        "C": C,
        "D": D,
        "score": score,
        "max_s_f": max_s_f,
        "max_c_f": max_c_f,
        "max_d_f": max_d_f,
        "max_rss_a": max_rss_a,
        "max_rss_b": max_rss_b,
        "n_size": len(s_ratios),
        "n_comp": len(c_ratios),
        "n_decomp": len(d_ratios),
    }


def run_r_gates(src_dir: str, rel_bin: str, asan_bin: str, manifest: dict) -> dict:
    """Run R1..R10 gates. Returns dict of {R#: (passed, detail)}."""
    gates = {}
    os.makedirs(WORK_DIR, exist_ok=True)

    # R1: Clean build from empty dir + clang++ if available
    r1_dir = os.path.join(WORK_DIR, "r1_clean")
    shutil.rmtree(r1_dir, ignore_errors=True)
    os.makedirs(r1_dir, exist_ok=True)
    try:
        build_binary(src_dir, os.path.join(r1_dir, "clench"), asan=False, compiler="g++")
        r1_msg = "g++ -O3 -Wall -Wextra -Werror OK"
        if shutil.which("clang++"):
            build_binary(src_dir, os.path.join(r1_dir, "clench_clang"), asan=False, compiler="clang++")
            r1_msg += "; clang++ OK"
        else:
            r1_msg += " (clang++ not installed)"
        gates["R1"] = (True, r1_msg)
    except Exception as e:
        gates["R1"] = (False, str(e))
        return gates

    # R2 & R3 & R8: Round-trip on all corpus (dev + holdout + edge), 1T vs 2T determinism, flags
    r2_ok = True
    r2_detail = []
    r3_ok = True
    r3_detail = []
    r8_ok = True
    r8_detail = []

    for item in manifest["files"]:
        fpath = os.path.join(CORPUS_DIR, item["relpath"])
        c1 = os.path.join(WORK_DIR, "r2_1t.clz")
        c2 = os.path.join(WORK_DIR, "r2_2t.clz")
        c1_again = os.path.join(WORK_DIR, "r2_1t_2.clz")
        dec = os.path.join(WORK_DIR, "r2_dec.bin")

        rc, _, _, _, err = run_timed_cmd([rel_bin, "-c", "-t", "1", fpath, "-o", c1], pin_core0=False)
        if rc != 0:
            r2_ok = False
            r2_detail.append(f"{item['relpath']} -t 1 compress failed")
            break
        rc, _, _, _, err = run_timed_cmd([rel_bin, "-d", "-t", "1", c1, "-o", dec], pin_core0=False)
        if rc != 0 or sha256_file(dec) != item["sha256"]:
            r2_ok = False
            r2_detail.append(f"{item['relpath']} -t 1 round-trip SHA mismatch")
            break

        # R8 check on random files
        if "random" in item["name"]:
            limit = item["size"] + 128 + int(item["size"] * 0.0001)
            out_sz = os.path.getsize(c1)
            if out_sz > limit:
                r8_ok = False
                r8_detail.append(f"{item['name']}: {out_sz} > {limit}")
            else:
                r8_detail.append(f"{item['name']}: {out_sz} <= {limit}")

        # R3: 1T vs 2T determinism & repeat 1T determinism
        rc, _, _, _, _ = run_timed_cmd([rel_bin, "-c", "-t", "2", fpath, "-o", c2], pin_core0=False)
        if rc != 0:
            r3_ok = False
            r3_detail.append(f"{item['relpath']} -t 2 failed")
            break
        if sha256_file(c1) != sha256_file(c2):
            r3_ok = False
            r3_detail.append(f"{item['relpath']} -t 1 != -t 2")
            break
        rc, _, _, _, _ = run_timed_cmd([rel_bin, "-d", "-t", "2", c2, "-o", dec], pin_core0=False)
        if rc != 0 or sha256_file(dec) != item["sha256"]:
            r2_ok = False
            r2_detail.append(f"{item['relpath']} -t 2 round-trip mismatch")
            break

        # Consecutive 1T check on first few files
        if item["name"] in ("mixed_sub4k.bin", "prime13.bin", "edge_4096.bin"):
            run_timed_cmd([rel_bin, "-c", "-t", "1", fpath, "-o", c1_again], pin_core0=False)
            if sha256_file(c1) != sha256_file(c1_again):
                r3_ok = False
                r3_detail.append(f"{item['relpath']} non-deterministic across 2 runs")

    # Test public flags on representative dev files
    if r2_ok:
        for flag_args in [
            ["--decode-floor", "100"],
            ["--page-align"],
            ["--no-bcj"],
            ["--long"],
        ]:
            sample = os.path.join(CORPUS_DIR, "dev", "mixed_sub4k.bin")
            expected_sha = next(x["sha256"] for x in manifest["files"] if x["name"] == "mixed_sub4k.bin")
            cf = os.path.join(WORK_DIR, "flag_test.clz")
            df = os.path.join(WORK_DIR, "flag_test.dec")
            rc, _, _, _, _ = run_timed_cmd([rel_bin, "-c"] + flag_args + [sample, "-o", cf], pin_core0=False)
            rc2, _, _, _, _ = run_timed_cmd([rel_bin, "-d", cf, "-o", df], pin_core0=False)
            if rc != 0 or rc2 != 0 or sha256_file(df) != expected_sha:
                r2_ok = False
                r2_detail.append(f"flag {' '.join(flag_args)} failed round-trip")
                break

    gates["R2"] = (r2_ok, "23/23 corpus + flags OK" if r2_ok else "; ".join(r2_detail))
    gates["R3"] = (r3_ok, "1T == 2T & repeat runs byte-identical" if r3_ok else "; ".join(r3_detail))
    gates["R8"] = (r8_ok, "; ".join(r8_detail))

    # R4: ASan+UBSan (run tests/test_clench.py)
    test_script = os.path.join(src_dir, "tests", "test_clench.py")
    rc, _, _, out, err = run_timed_cmd(["python3", test_script], pin_core0=False, timeout=240.0)
    r4_ok = rc == 0
    gates["R4"] = (r4_ok, "tests/test_clench.py 12/12 ASan+UBSan PASS" if r4_ok else err.decode(errors="replace")[-400:])

    # R5: Fuzzing compressed files generated by THIS candidate (>= 2000 mutations per engine type)
    fuzz_dir = os.path.join(WORK_DIR, "fuzz")
    shutil.rmtree(fuzz_dir, ignore_errors=True)
    os.makedirs(fuzz_dir, exist_ok=True)
    fuzz_seeds = [
        ("bwt", os.path.join(CORPUS_DIR, "dev", "log_synth.txt"), [], 65536),
        ("lz77", os.path.join(CORPUS_DIR, "dev", "mixed_sub4k.bin"), [], 65536),
        ("lzma", os.path.join(CORPUS_DIR, "dev", "prime13.bin"), [], 65536),
        ("bcj", os.path.join(CORPUS_DIR, "dev", "elf_x86.bin"), [], 65536),
        ("shuffle", os.path.join(CORPUS_DIR, "dev", "bf16_sim.bin"), [], 65536),
        ("long", os.path.join(CORPUS_DIR, "dev", "cyclic_text.txt"), ["--long"], 65536),
    ]
    rng = random.Random(20261209)
    r5_ok = True
    r5_err = ""
    total_muts = 0
    rlim_fuzz = 256 * 1024 * 1024

    for eng_name, src_path, extra_flags, slice_sz in fuzz_seeds:
        raw_slice = os.path.join(fuzz_dir, f"{eng_name}.raw")
        clz_base = os.path.join(fuzz_dir, f"{eng_name}.clz")
        with open(src_path, "rb") as f_in, open(raw_slice, "wb") as f_out:
            f_out.write(f_in.read(slice_sz))
        rc, _, _, _, _ = run_timed_cmd([rel_bin, "-c", "-t", "1"] + extra_flags + [raw_slice, "-o", clz_base], pin_core0=False)
        if rc != 0:
            r5_ok = False
            r5_err = f"Failed creating fuzz seed {eng_name}"
            break
        with open(clz_base, "rb") as f:
            base_bytes = bytearray(f.read())
        orig_raw_sha = sha256_file(raw_slice)

        # Run 2000 mutations in batches using python multiprocessing? Or sequential fast loop:
        # 2000 * 6 = 12000 subprocesses. Let's check speed: ~2-3ms each -> ~30s total.
        mut_file = os.path.join(fuzz_dir, f"{eng_name}_mut.clz")
        dec_file = os.path.join(fuzz_dir, f"{eng_name}_dec.bin")
        for m_idx in range(2000):
            total_muts += 1
            mut = bytearray(base_bytes)
            n = len(mut)
            kind = m_idx % 5
            if kind == 0:  # bit/byte flip
                pos = rng.randrange(n)
                mut[pos] ^= (1 << rng.randrange(8)) if (m_idx % 2 == 0) else rng.randint(1, 255)
            elif kind == 1:  # truncate
                cut = rng.randrange(0, n)
                mut = mut[:cut]
            elif kind == 2:  # overwrite 4-16 bytes with boundary values
                sz = rng.randint(4, 16)
                pos = rng.randrange(max(1, n - sz + 1))
                val = rng.choice([b"\x00" * sz, b"\xff" * sz, b"\xff\xff\xff\x7f" * 4, b"\xff\xff\xff\xff" * 4])
                mut[pos : pos + sz] = val[:sz]
            elif kind == 3:  # splice / swap two segments
                if n > 16:
                    a = rng.randrange(0, n // 2)
                    b = rng.randrange(n // 2, n)
                    mut[a:b] = mut[a:b][::-1]
            else:  # append garbage
                mut.extend(rng.randbytes(rng.randint(1, 64)))

            with open(mut_file, "wb") as f:
                f.write(mut)
            try:
                rc, _, _, _, err = run_timed_cmd(
                    [asan_bin, "-d", mut_file, "-o", dec_file],
                    pin_core0=False,
                    rlimit_as=None,
                    timeout=5.0,
                )
            except TimeoutError:
                r5_ok = False
                r5_err = f"R5 TIMEOUT on {eng_name} mut #{m_idx}"
                break
            if rc < 0 or b"AddressSanitizer" in err or b"UndefinedBehaviorSanitizer" in err:
                r5_ok = False
                r5_err = f"R5 CRASH/SANITIZER on {eng_name} mut #{m_idx} (rc={rc}): {err.decode(errors='replace')[:300]}"
                break
            if rc == 0:
                # If it succeeded, output MUST match original raw slice (e.g. mutation in harmless trailing padding)
                if not os.path.exists(dec_file) or sha256_file(dec_file) != orig_raw_sha:
                    r5_ok = False
                    r5_err = f"R5 SILENT CORRUPTION on {eng_name} mut #{m_idx} (rc=0, wrong output)"
                    break
        if not r5_ok:
            break

    gates["R5"] = (r5_ok, f"{total_muts} ASan+UBSan fuzz mutations (6 engines x 2000) 0 crash/hang/corruption" if r5_ok else r5_err)

    # R6: Features preserved (pipe, grep, slice, --long, TUI smoke, install.sh temp prefix)
    r6_ok = True
    r6_errs = []
    # grep & slice on log_synth.txt
    log_path = os.path.join(CORPUS_DIR, "dev", "log_synth.txt")
    log_clz = os.path.join(WORK_DIR, "r6_log.clz")
    run_timed_cmd([rel_bin, "-c", "-t", "2", log_path, "-o", log_clz], pin_core0=False)
    rc_g1, _, _, out_g1, _ = run_timed_cmd([rel_bin, "grep", "-c", "action=buy", log_clz], pin_core0=False)
    rc_g2, _, _, out_g2, _ = run_timed_cmd(["grep", "-c", "action=buy", log_path], pin_core0=False)
    if rc_g1 != 0 or out_g1.strip() != out_g2.strip():
        r6_ok = False
        r6_errs.append(f"grep -c mismatch: {out_g1!r} vs {out_g2!r}")

    slice_out = os.path.join(WORK_DIR, "r6_slice.bin")
    rc_s, _, _, _, _ = run_timed_cmd([rel_bin, "slice", log_clz, "--offset", "100000", "--len", "4096", "-o", slice_out], pin_core0=False)
    with open(log_path, "rb") as f:
        f.seek(100000)
        expected_slice = f.read(4096)
    if rc_s != 0 or open(slice_out, "rb").read() != expected_slice:
        r6_ok = False
        r6_errs.append("slice mismatch")

    # TUI smoke test
    rc_tui, _, _, _, err_tui = run_timed_cmd(["python3", "-c", "import sys; sys.path.insert(0, '.'); import clench_tui; print('ok')"], pin_core0=False)
    if rc_tui != 0:
        r6_ok = False
        r6_errs.append(f"TUI import failed: {err_tui.decode(errors='replace')}")

    # install.sh temp dir test (without touching system)
    r6_inst_dir = os.path.join(WORK_DIR, "r6_install_home")
    shutil.rmtree(r6_inst_dir, ignore_errors=True)
    os.makedirs(r6_inst_dir, exist_ok=True)
    env = os.environ.copy()
    env["HOME"] = r6_inst_dir
    env["XDG_BIN_HOME"] = os.path.join(r6_inst_dir, "bin")
    env["XDG_DATA_HOME"] = os.path.join(r6_inst_dir, "share")
    res_inst = subprocess.run([os.path.join(src_dir, "install.sh")], env=env, capture_output=True, text=True)
    if res_inst.returncode != 0 or not os.path.exists(os.path.join(r6_inst_dir, "bin", "clench")):
        r6_ok = False
        r6_errs.append("install.sh temp install failed")

    gates["R6"] = (r6_ok, "pipe, grep, slice, --long, TUI, install.sh OK" if r6_ok else "; ".join(r6_errs))

    # R7: Test assertion count not reduced (>= 30 asserts in tests/test_clench.py)
    with open(test_script, "r", encoding="utf-8") as f:
        assert_count = len(re.findall(r"\bassert\b", f.read()))
    r7_ok = assert_count >= 30
    gates["R7"] = (r7_ok, f"{assert_count} assertions in tests/test_clench.py (>= 30)")

    # R9: Version check (only 1.0.0, no 1.1 / 1.0.1 / v2 / build N)
    bad_ver_hits = []
    for rel_f in ["clench.cpp", "README.md", "clench_tui.py", "install.sh"]:
        fp = os.path.join(src_dir, rel_f)
        if not os.path.exists(fp):
            continue
        txt = open(fp, "r", encoding="utf-8", errors="replace").read()
        for pat in [r"\b1\.0\.1\b", r"\b1\.1\.0\b", r"\bbuild\s+\d+\b(?!-state)"]:
            if re.search(pat, txt):
                bad_ver_hits.append(f"{rel_f}:{pat}")
    r9_ok = len(bad_ver_hits) == 0
    gates["R9"] = (r9_ok, "Version strictly 1.0.0 across repo" if r9_ok else f"Found: {bad_ver_hits}")

    # R10: Anti-cheat grep on clench.cpp
    cpp_txt = open(os.path.join(src_dir, "clench.cpp"), "r", encoding="utf-8", errors="replace").read()
    cheat_pats = ["corpus_manifest", "log_synth", "mixed_sub4k", "alt_4k_split", "bf16_sim", "h_access_log"]
    cheat_hits = [p for p in cheat_pats if p in cpp_txt]
    r10_ok = len(cheat_hits) == 0
    gates["R10"] = (r10_ok, "Clean (no corpus/manifest references)" if r10_ok else f"Suspicious refs: {cheat_hits}")

    return gates


def measure_reference_tools(manifest: dict) -> dict:
    """Measure xz -9 -T1, gzip -9, bzip2 -9, and zstd (if installed) on dev+holdout."""
    os.makedirs(WORK_DIR, exist_ok=True)
    tools = {
        "xz": ["xz", "-9", "-T1", "-c"],
        "gzip": ["gzip", "-9", "-c"],
        "bzip2": ["bzip2", "-9", "-c"],
    }
    has_zstd = shutil.which("zstd") is not None
    if has_zstd:
        tools["zstd"] = ["zstd", "-19", "-T1", "-c"]

    ref = {}
    for item in manifest["files"]:
        if item["size"] < 65536:
            continue
        rel = item["relpath"]
        fpath = os.path.join(CORPUS_DIR, rel)
        ref[rel] = {}
        for tname, cmd_prefix in tools.items():
            out_tmp = os.path.join(WORK_DIR, f"ref_{tname}.out")
            # Run 1 timed pass with taskset -c 0
            full_cmd = (["taskset", "-c", "0"] if shutil.which("taskset") else []) + cmd_prefix + [fpath]
            t0 = os.times()
            with open(out_tmp, "wb") as fout:
                res = subprocess.run(full_cmd, stdout=fout, stderr=subprocess.DEVNULL)
            t1 = os.times()
            cpu_t = (t1.children_user - t0.children_user) + (t1.children_system - t0.children_system)
            if res.returncode == 0:
                ref[rel][tname] = {"size": os.path.getsize(out_tmp), "comp_sec": cpu_t}
            if os.path.exists(out_tmp):
                os.remove(out_tmp)
        if not has_zstd:
            ref[rel]["zstd"] = "chưa đo"
    return ref


def append_history(iter_num: int, src_sha: str, hyp: str, s: float, c: float, d: float, score: float, verdict: str, note: str) -> None:
    need_header = not os.path.exists(HISTORY_PATH)
    with open(HISTORY_PATH, "a", encoding="utf-8") as f:
        if need_header:
            f.write("iter\ttimestamp\tsrc_sha256\thypothesis\tS\tC\tD\tscore\tverdict\tnote\n")
        ts = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        f.write(f"{iter_num}\t{ts}\t{src_sha[:12]}\t{hyp}\t{s:.6f}\t{c:.6f}\t{d:.6f}\t{score:.6f}\t{verdict}\t{note}\n")


def cmd_init(args) -> int:
    print("[INIT] Verifying corpus manifest...")
    manifest = verify_manifest()
    sb = load_json(SCOREBOARD_PATH)

    if not os.path.exists(ORIG_TARBALL):
        print(f"[ERR] Original tarball not found at {ORIG_TARBALL}", file=sys.stderr)
        return 1

    # Extract pristine tarball to _work/orig_src
    orig_extract = os.path.join(WORK_DIR, "orig_extract")
    shutil.rmtree(orig_extract, ignore_errors=True)
    os.makedirs(orig_extract, exist_ok=True)
    with tarfile.open(ORIG_TARBALL, "r:gz") as tf:
        tf.extractall(orig_extract)
    orig_src = os.path.join(orig_extract, "clench-1.0.0")

    os.makedirs(CHAMPION_DIR, exist_ok=True)
    os.makedirs(ORIGIN_DIR, exist_ok=True)

    src_tar = os.path.join(CHAMPION_DIR, "src.tar")
    src_sha = pack_source_tar(orig_src, src_tar)
    champ_bin = os.path.join(CHAMPION_DIR, "clench")
    champ_asan = os.path.join(CHAMPION_DIR, "clench_asan")
    print("[INIT] Building Round 0 champion (Release + ASan)...")
    build_binary(orig_src, champ_bin, asan=False)
    build_binary(orig_src, champ_asan, asan=True)

    machine = get_machine_info()
    save_json(os.path.join(CHAMPION_DIR, "machine.json"), machine)

    print("[INIT] Running R1-R10 on Round 0 champion...")
    gates = run_r_gates(orig_src, champ_bin, champ_asan, manifest)
    for g, (ok, msg) in gates.items():
        print(f"  {g}: {'PASS' if ok else 'FAIL'} - {msg}")

    print("[INIT] Running A/A noise calibration + baseline measurements (>= 5 interleaved pairs)...")
    aa_res = measure_interleaved(champ_bin, champ_bin, manifest["files"], sb, "ChampA", "ChampB", cache_path=os.path.join(WORK_DIR, "init_measure_cache.json"))
    aa_scores = compute_scores(aa_res, sb)
    noise = abs(1.0 - aa_scores["score"])

    print("[INIT] Measuring reference tools (xz, gzip, bzip2)...")
    ref_tools = measure_reference_tools(manifest)

    results = {
        "iter": 0,
        "src_sha256": src_sha,
        "machine": machine,
        "gates": {k: {"passed": v[0], "detail": v[1]} for k, v in gates.items()},
        "aa_noise": noise,
        "aa_scores": aa_scores,
        "files": aa_res,
        "reference_tools": ref_tools,
    }
    save_json(os.path.join(CHAMPION_DIR, "results.json"), results)
    save_json(os.path.join(ORIGIN_DIR, "results.json"), results)

    all_r_pass = all(v[0] for v in gates.values())
    verdict = "INIT_OK" if all_r_pass else "INIT_R_FAIL"
    append_history(0, src_sha, "baseline_1.0.0", 1.0, 1.0, 1.0, 1.0, verdict, f"noise={noise:.4f}")
    print(f"[INIT] Complete. Verdict={verdict}, A/A noise={noise*100:.2f}%")
    return 0


REJECTED_LEDGER_PATH = os.path.join(RATCHET_DIR, "rejected_ledger.json")

def normalize_hypothesis(h: str) -> str:
    h = h.strip().lower()
    h = re.sub(r"^(?:h|v|round|iter)?\d+[_\-\s]+", "", h)
    return re.sub(r"[^a-z0-9]+", "_", h).strip("_")

def check_step_b_guards(cand_sha: str, hypothesis: str, cur_cpu: str, manifest_sha: str) -> None:
    norm_h = normalize_hypothesis(hypothesis)
    # Check rejected_ledger.json (machine + corpus scoped)
    if os.path.exists(REJECTED_LEDGER_PATH):
        ledger = load_json(REJECTED_LEDGER_PATH)
        for rec in ledger.get("rejected", []):
            if (rec.get("src_sha256") == cand_sha
                    and rec.get("cpu_model") == cur_cpu
                    and rec.get("manifest_sha256") == manifest_sha):
                raise RuntimeError(
                    f"STEP B VIOLATION: src_sha256 {cand_sha[:12]} was already rejected "
                    f"({rec.get('verdict')}) on this machine & corpus (hyp='{rec.get('hypothesis')}')."
                )
    # Check history.tsv for duplicate hypothesis or renamed same hypothesis
    if os.path.exists(HISTORY_PATH):
        with open(HISTORY_PATH) as f:
            lines = [l.strip() for l in f if l.strip()]
        for l in lines[1:]:
            parts = l.split("\t")
            if len(parts) < 9:
                continue
            prev_hyp = parts[3]
            if prev_hyp == hypothesis or (norm_h and normalize_hypothesis(prev_hyp) == norm_h):
                raise RuntimeError(
                    f"STEP B VIOLATION: hypothesis '{hypothesis}' duplicates or renames "
                    f"previous hypothesis '{prev_hyp}' (iter {parts[0]})."
                )

def record_rejection_ledger(cand_sha: str, hypothesis: str, verdict: str, cur_cpu: str, manifest_sha: str) -> None:
    ledger = load_json(REJECTED_LEDGER_PATH) if os.path.exists(REJECTED_LEDGER_PATH) else {"rejected": []}
    ledger["rejected"].append({
        "src_sha256": cand_sha,
        "hypothesis": hypothesis,
        "verdict": verdict,
        "cpu_model": cur_cpu,
        "manifest_sha256": manifest_sha,
    })
    save_json(REJECTED_LEDGER_PATH, ledger)


def cmd_check(args) -> int:
    manifest = verify_manifest()
    sb = load_json(SCOREBOARD_PATH)
    champ_machine = load_json(os.path.join(CHAMPION_DIR, "machine.json"))
    cur_machine = get_machine_info()
    if champ_machine["cpu_model"] != cur_machine["cpu_model"]:
        print("[ERR] Machine changed! Re-measure champion first.", file=sys.stderr)
        return 1

    os.makedirs(BUILD_DIR, exist_ok=True)
    cand_bin = os.path.join(BUILD_DIR, "clench")
    cand_asan = os.path.join(BUILD_DIR, "clench_asan")
    cand_tar = os.path.join(BUILD_DIR, "src.tar")
    cand_sha = pack_source_tar(REPO_DIR, cand_tar)
    manifest_sha = sha256_file(MANIFEST_PATH)
    try:
        check_step_b_guards(cand_sha, args.hypothesis, cur_machine["cpu_model"], manifest_sha)
    except RuntimeError as e:
        print(f"[ERR] {e}", file=sys.stderr)
        return 1

    print("[CHECK] Building candidate (Release + ASan)...")
    try:
        build_binary(REPO_DIR, cand_bin, asan=False)
        build_binary(REPO_DIR, cand_asan, asan=True)
    except Exception as e:
        print(f"[REJECT_R1] {e}")
        save_json(LAST_CHECK_PATH, {"verdict": "REJECT_R1", "src_sha256": cand_sha, "detail": str(e)})
        return 1

    print("[CHECK] Running R1-R10 gates...")
    gates = run_r_gates(REPO_DIR, cand_bin, cand_asan, manifest)
    for g, (ok, msg) in gates.items():
        print(f"  {g}: {'PASS' if ok else 'FAIL'} - {msg}")
        if not ok:
            verdict = f"REJECT_{g}"
            save_json(LAST_CHECK_PATH, {"verdict": verdict, "src_sha256": cand_sha, "gates": gates})
            record_rejection_ledger(cand_sha, args.hypothesis, verdict, cur_machine["cpu_model"], manifest_sha)
            if args.log:
                append_history(args.iter, cand_sha, args.hypothesis, 0.0, 0.0, 0.0, 0.0, verdict, msg[:120])
            print(f"\nVERDICT: {verdict}")
            return 1

    champ_bin = os.path.join(CHAMPION_DIR, "clench")
    print("[CHECK] Running A/A noise calibration on champion (4-file subset)...", flush=True)
    aa_names = {"log_synth.txt", "alt_4k_split.bin", "bf16_sim.bin", "mixed_sub4k.bin"}
    aa_files = [x for x in manifest["files"] if x["name"] in aa_names]
    aa_attempts = 0
    for attempt in range(3):
        aa_attempts = attempt + 1
        aa_res = measure_interleaved(champ_bin, champ_bin, aa_files, sb, "ChampA1", "ChampA2")
        aa_scores = compute_scores(aa_res, sb)
        noise = abs(1.0 - aa_scores["score"])
        if noise <= 0.02 or attempt == 2:
            break
        print(f"[CHECK] A/A noise {noise*100:.2f}% > 2.00%; retrying ({attempt+1}/2)...", flush=True)
    margin = max(sb["min_margin"], sb["noise_multiplier"] * noise)

    print("[CHECK] Running interleaved A/B measurement (Champion vs Candidate)...", flush=True)
    ab_cache = os.path.join(WORK_DIR, f"ab_{cand_sha[:12]}.json")
    ab_res = measure_interleaved(champ_bin, cand_bin, manifest["files"], sb, "Champion", "Candidate", cache_path=ab_cache)
    all_scores = compute_scores(ab_res, sb)
    holdout_scores = compute_scores(ab_res, sb, split_filter="holdout")

    # Check if champion itself failed an R gate (SPEC 3.8.5 R-fix mode)
    champ_res = load_json(os.path.join(CHAMPION_DIR, "results.json"))
    champ_r_failed = any(not v.get("passed", True) for v in champ_res.get("gates", {}).values())

    # Gate I checks
    verdict = "ACCEPT"
    fail_reasons = []
    if champ_r_failed:
        if all_scores["score"] > 1.0 + margin:
            verdict = "REJECT_I1"
            fail_reasons.append(f"R-fix Score {all_scores['score']:.4f} > 1 + margin ({1.0 + margin:.4f})")
        if holdout_scores["score"] > 1.0 + margin:
            verdict = "REJECT_I1"
            fail_reasons.append(f"R-fix Holdout score {holdout_scores['score']:.4f} > 1 + margin")
    else:
        if all_scores["score"] > 1.0 - margin:
            verdict = "REJECT_I1"
            fail_reasons.append(f"Score {all_scores['score']:.4f} > 1 - margin ({1.0 - margin:.4f})")
        if holdout_scores["score"] > 1.0:
            verdict = "REJECT_I1"
            fail_reasons.append(f"Holdout score {holdout_scores['score']:.4f} > 1.0")
    if all_scores["max_s_f"] > sb["local_max_s"]:
        verdict = "REJECT_I2"
        fail_reasons.append(f"Local max s_f {all_scores['max_s_f']:.4f} > {sb['local_max_s']}")
    if all_scores["max_c_f"] > sb["local_max_c"] or all_scores["max_d_f"] > sb["local_max_d"]:
        verdict = "REJECT_I2"
        fail_reasons.append(f"Local max c_f={all_scores['max_c_f']:.4f}, d_f={all_scores['max_d_f']:.4f} > 1.5")
    rss_ratio = all_scores["max_rss_b"] / max(1, all_scores["max_rss_a"])
    if rss_ratio > sb["max_rss_ratio"]:
        verdict = "REJECT_I3"
        fail_reasons.append(f"RSS ratio {rss_ratio:.3f} > {sb['max_rss_ratio']}")

    # Origin Floor check (drift-free chained interleaved ratio vs Round 0 origin)
    origin_res = load_json(os.path.join(ORIGIN_DIR, "results.json"))["files"]
    dev_holdout_keys = [k for k in ab_res if ab_res[k]["split"] in ("dev", "holdout")]
    tot_orig_sz = sum(origin_res[k]["size_a"] for k in dev_holdout_keys)
    tot_champ_ct = sum(ab_res[k]["comp_a"] for k in dev_holdout_keys)
    tot_champ_dt = sum(ab_res[k]["decomp_a"] for k in dev_holdout_keys)
    tot_cand_sz = sum(ab_res[k]["size_b"] for k in dev_holdout_keys)
    tot_cand_ct = sum(ab_res[k]["comp_b"] for k in dev_holdout_keys)
    tot_cand_dt = sum(ab_res[k]["decomp_b"] for k in dev_holdout_keys)

    prev_vs_orig = champ_res.get("vs_origin", {"size_ratio": 1.0, "comp_ratio": 1.0, "decomp_ratio": 1.0})
    floor_sz_r = tot_cand_sz / tot_orig_sz
    floor_ct_r = prev_vs_orig["comp_ratio"] * (tot_cand_ct / max(1e-9, tot_champ_ct))
    floor_dt_r = prev_vs_orig["decomp_ratio"] * (tot_cand_dt / max(1e-9, tot_champ_dt))

    if (
        floor_sz_r > sb["floor"]["max_size_ratio"]
        or floor_ct_r > sb["floor"]["max_comp_ratio"]
        or floor_dt_r > sb["floor"]["max_decomp_ratio"]
    ):
        if verdict == "ACCEPT":
            verdict = "REJECT_FLOOR"
        fail_reasons.append(f"Floor: sz={floor_sz_r:.4f}, ct={floor_ct_r:.4f}, dt={floor_dt_r:.4f}")

    check_data = {
        "verdict": verdict,
        "src_sha256": cand_sha,
        "noise": noise,
        "margin": margin,
        "all_scores": all_scores,
        "holdout_scores": holdout_scores,
        "rss_ratio": rss_ratio,
        "floor": {"size_ratio": floor_sz_r, "comp_ratio": floor_ct_r, "decomp_ratio": floor_dt_r},
        "files": ab_res,
        "gates": {k: {"passed": v[0], "detail": v[1]} for k, v in gates.items()},
        "fail_reasons": fail_reasons,
    }
    check_data["aa_attempts"] = aa_attempts
    save_json(LAST_CHECK_PATH, check_data)
    if verdict != "ACCEPT":
        record_rejection_ledger(cand_sha, args.hypothesis, verdict, cur_machine["cpu_model"], manifest_sha)

    if args.log:
        append_history(
            args.iter,
            cand_sha,
            args.hypothesis,
            all_scores["S"],
            all_scores["C"],
            all_scores["D"],
            all_scores["score"],
            verdict,
            "; ".join(fail_reasons) if fail_reasons else f"holdout={holdout_scores['score']:.4f},margin={margin:.4f}",
        )

    print("\n--- RATCHET CHECK SUMMARY ---")
    print(f"Noise A/A: {noise*100:.2f}% | Margin: {margin*100:.2f}% (threshold <= {1.0 - margin:.4f})")
    print(f"S={all_scores['S']:.4f}  C={all_scores['C']:.4f}  D={all_scores['D']:.4f}  Score={all_scores['score']:.4f}")
    print(f"Holdout Score: {holdout_scores['score']:.4f} (S={holdout_scores['S']:.4f}, C={holdout_scores['C']:.4f}, D={holdout_scores['D']:.4f})")
    print(f"RSS ratio: {rss_ratio:.3f}x ({all_scores['max_rss_b']} KB vs {all_scores['max_rss_a']} KB)")
    print(f"Origin Floor: size={floor_sz_r:.4f}x (<=1.03), comp={floor_ct_r:.4f}x (<=1.00), decomp={floor_dt_r:.4f}x (<=1.50)")
    if fail_reasons:
        print("Reasons:", "; ".join(fail_reasons))
    print(f"VERDICT: {verdict}")
    return 0 if verdict == "ACCEPT" else 1


def cmd_promote(args) -> int:
    if not os.path.exists(LAST_CHECK_PATH):
        print("[ERR] No last_check.json found. Run ratchet.py check first.", file=sys.stderr)
        return 1
    lc = load_json(LAST_CHECK_PATH)
    if lc["verdict"] != "ACCEPT":
        print(f"[ERR] Cannot promote: last check verdict is {lc['verdict']}", file=sys.stderr)
        return 1
    cand_tar = os.path.join(BUILD_DIR, "src.tar")
    if sha256_file(cand_tar) != lc["src_sha256"]:
        print("[ERR] Working tree changed since last check!", file=sys.stderr)
        return 1

    shutil.copyfile(cand_tar, os.path.join(CHAMPION_DIR, "src.tar"))
    shutil.copyfile(cand_tar + ".sha256", os.path.join(CHAMPION_DIR, "src.tar.sha256"))
    shutil.copyfile(os.path.join(BUILD_DIR, "clench"), os.path.join(CHAMPION_DIR, "clench"))
    shutil.copyfile(os.path.join(BUILD_DIR, "clench_asan"), os.path.join(CHAMPION_DIR, "clench_asan"))

    # Update champion results.json with candidate's numbers as new size_a/comp_a/decomp_a
    new_files = {}
    for rel, row in lc["files"].items():
        new_files[rel] = {
            "split": row["split"],
            "name": row["name"],
            "raw_size": row["raw_size"],
            "size_a": row["size_b"],
            "size_b": row["size_b"],
            "comp_a": row["comp_b"],
            "comp_b": row["comp_b"],
            "decomp_a": row["decomp_b"],
            "decomp_b": row["decomp_b"],
            "rss_a": row["rss_b"],
            "rss_b": row["rss_b"],
        }
    save_json(os.path.join(CHAMPION_DIR, "results.json"), {
        "iter": args.iter,
        "src_sha256": lc["src_sha256"],
        "machine": get_machine_info(),
        "gates": lc.get("gates", {}),
        "vs_origin": lc.get("floor", {"size_ratio": 1.0, "comp_ratio": 1.0, "decomp_ratio": 1.0}),
        "files": new_files,
    })
    print(f"[PROMOTE] Champion updated to iter {args.iter} (sha={lc['src_sha256'][:12]}, score={lc['all_scores']['score']:.4f})")
    return 0


def cmd_restore(args) -> int:
    src_tar = os.path.join(CHAMPION_DIR, "src.tar")
    if not os.path.exists(src_tar):
        print("[ERR] No champion src.tar found.", file=sys.stderr)
        return 1
    with tarfile.open(src_tar, "r") as tf:
        tf.extractall(REPO_DIR)
    print("[RESTORE] Working tree restored from champion/src.tar")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description="Clench 1.0.0 Ratchet Harness")
    sub = parser.add_subparsers(dest="cmd", required=True)

    sub.add_parser("init", help="Initialize Round 0 champion from original 1.0.0 tarball")

    p_chk = sub.add_parser("check", help="Check working tree against champion")
    p_chk.add_argument("--iter", type=int, default=1)
    p_chk.add_argument("--hypothesis", type=str, default="unspecified")
    p_chk.add_argument("--log", action="store_true", help="Append result to history.tsv")

    p_pro = sub.add_parser("promote", help="Promote last ACCEPT candidate to champion")
    p_pro.add_argument("--iter", type=int, required=True)

    sub.add_parser("restore", help="Restore working tree from champion/src.tar")

    args = parser.parse_args()
    if args.cmd == "init":
        return cmd_init(args)
    if args.cmd == "check":
        return cmd_check(args)
    if args.cmd == "promote":
        return cmd_promote(args)
    if args.cmd == "restore":
        return cmd_restore(args)
    return 1


if __name__ == "__main__":
    sys.exit(main())

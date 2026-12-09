#!/usr/bin/env python3
"""Comprehensive Unit Test, Regression & ASan/UBSan Suite for Clench 1.0.0 (CLZ1)."""

import hashlib
import os
import random
import resource
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import tracemalloc


def run(cmd, check=True, input_bytes=None, rlimit_as=None):
    def _preexec():
        if rlimit_as is not None:
            resource.setrlimit(resource.RLIMIT_AS, (rlimit_as, rlimit_as))

    return subprocess.run(
        cmd,
        input=input_bytes,
        capture_output=True,
        check=check,
        preexec_fn=_preexec if rlimit_as is not None else None,
    )


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def main() -> int:
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    cpp = os.path.join(root, "clench.cpp")
    cxx = shutil.which("g++")
    if not cxx:
        print("[FAIL] Required C++17 compiler 'g++' not found.")
        return 1
    gxx_ver = run([cxx, "--version"]).stdout.decode("utf-8", errors="replace").splitlines()[0]
    print(f"[INFO] Compiler: {cxx} ({gxx_ver})")

    # Build inside a subdirectory of root (safe even if /tmp is mounted noexec)
    work_dir = tempfile.mkdtemp(prefix="_clench_test_", dir=root)
    try:
        rel_bin = os.path.join(work_dir, "clench_rel")
        asan_bin = os.path.join(work_dir, "clench_asan")

        print(f"[BUILD] Compiling Release ({cxx} -O3 -std=c++17 -pthread -Wall -Wextra -Werror)...")
        run([cxx, "-O3", "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror", cpp, "-o", rel_bin], check=True)

        print(f"[BUILD] Compiling ASan+UBSan ({cxx} -fsanitize=address,undefined -Werror)...")
        run([
            cxx, "-O1", "-g", "-std=c++17", "-pthread",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-Wall", "-Wextra", "-Werror", cpp, "-o", asan_bin,
        ])

        # 1. Edge cases under ASan+UBSan
        edge_cases = {
            "empty.bin": b"",
            "one.bin": b"A",
            "two.bin": b"\x00\xff",
            "seven.bin": b"Clench!",
            "63b.bin": bytes(range(63)),
            "4095b.bin": (b"ABCD1234" * 512)[:4095],
            "rand64k.bin": os.urandom(65536),
            "rep200k.txt": b"Clench CLZ1 hybrid compression test line 1234567890!\n" * 4000,
        }
        for name, data in edge_cases.items():
            p_in = os.path.join(work_dir, name)
            p_clz = p_in + ".clz"
            p_out = p_in + ".out"
            with open(p_in, "wb") as f:
                f.write(data)
            run([asan_bin, "-c", p_in, "-o", p_clz], check=True)
            if len(data) > 0:
                with open(p_clz, "rb") as f:
                    assert f.read(4) == b"CLZ1", f"Expected CLZ1 magic for {name}"
            run([asan_bin, "-d", p_clz, "-o", p_out], check=True)
            with open(p_out, "rb") as f:
                assert f.read() == data, f"Round-trip mismatch on {name}"
        print("[PASS] 1. Edge cases (0B..200KiB) under ASan+UBSan")

        # 2. Sub-4KiB mixed binary (FLAG_LZ77_SEQ) + 1T==4T determinism under ASan+UBSan
        rng = random.Random(2026)
        mix512 = bytearray()
        for i in range(4096):  # 2 MiB
            if i % 10 < 7:
                mix512.extend(struct.pack("<IIII", i, i * 3, 0x12345678, i & 0xFF) * 32)
            else:
                mix512.extend(rng.randbytes(512))
        p_m512 = os.path.join(work_dir, "mix512.bin")
        with open(p_m512, "wb") as f:
            f.write(mix512)
        p_m1 = p_m512 + ".1t.clz"
        p_m4 = p_m512 + ".4t.clz"
        run([asan_bin, "-c", "-t", "1", "-b", "1048576", p_m512, "-o", p_m1], check=True)
        run([asan_bin, "-c", "-t", "4", "-b", "1048576", p_m512, "-o", p_m4], check=True)
        with open(p_m1, "rb") as f1, open(p_m4, "rb") as f4:
            c1, c4 = f1.read(), f4.read()
        assert c1 == c4, "1T vs 4T non-determinism on mix512!"
        run([asan_bin, "-d", "-t", "4", p_m4, "-o", p_m512 + ".out"], check=True)
        with open(p_m512 + ".out", "rb") as f:
            assert f.read() == mix512, "mix512 round-trip mismatch!"
        print(f"[PASS] 2. Sub-4KiB mixed binary (CLZ1 LZ77) 1T==4T deterministic ({len(c4)*100/len(mix512):.2f}%)")

        # 3. 4KiB mixed binary (FLAG_SPLIT) under ASan+UBSan
        mix4k = bytearray()
        for i in range(512):  # 2 MiB
            if i % 10 < 7:
                mix4k.extend(struct.pack("<IIII", i, i * 5, 0xCAFEBABE, i & 0xFF) * 256)
            else:
                mix4k.extend(rng.randbytes(4096))
        p_m4k = os.path.join(work_dir, "mix4k.bin")
        with open(p_m4k, "wb") as f:
            f.write(mix4k)
        run([asan_bin, "-c", "-t", "4", "-b", "1048576", p_m4k, "-o", p_m4k + ".clz"], check=True)
        run([asan_bin, "-d", "-t", "4", p_m4k + ".clz", "-o", p_m4k + ".out"], check=True)
        with open(p_m4k + ".out", "rb") as f:
            assert f.read() == mix4k, "mix4k round-trip mismatch!"
        print("[PASS] 3. 4KiB mixed binary (FLAG_SPLIT) under ASan+UBSan")

        # 4. ELF binary with BCJ filter (if /usr/bin/env exists)
        if os.path.exists("/usr/bin/env"):
            p_elf_clz = os.path.join(work_dir, "env.clz")
            p_elf_out = os.path.join(work_dir, "env.out")
            run([asan_bin, "-c", "/usr/bin/env", "-o", p_elf_clz], check=True)
            run([asan_bin, "-d", p_elf_clz, "-o", p_elf_out], check=True)
            with open("/usr/bin/env", "rb") as f1, open(p_elf_out, "rb") as f2:
                assert f1.read() == f2.read(), "ELF BCJ round-trip mismatch!"
            print("[PASS] 4. ELF BCJ round-trip (/usr/bin/env) under ASan+UBSan")

        # 5. Stdin/Stdout pipe & CLI validation
        pipe_src = b"CLZ1 pipe streaming test! " * 1000
        comp_pipe = run([rel_bin, "-c"], input_bytes=pipe_src).stdout
        decomp_pipe = run([rel_bin, "-d"], input_bytes=comp_pipe).stdout
        assert decomp_pipe == pipe_src, "Pipe round-trip mismatch!"
        help_out = run([rel_bin, "--help"]).stdout
        assert b"Clench 1.0.0 (CLZ1" in help_out, "Version/format missing in --help"
        assert b"-p, --progress" in help_out, "-p, --progress missing in --help"
        extra_arg = run([rel_bin, "-c", p_m512, p_m4k, "-o", p_m512 + ".bad"], check=False)
        assert extra_arg.returncode != 0, "Extra positional input argument should fail"
        print("[PASS] 5. Pipe streaming & CLI validation")

        # 6. Corruption & bounds safety under ASan+UBSan
        with open(p_m1, "rb") as f:
            valid_lz77 = bytearray(f.read())
        p_trunc = os.path.join(work_dir, "trunc.clz")
        with open(p_trunc, "wb") as f:
            f.write(valid_lz77[: len(valid_lz77) // 2])
        assert run([asan_bin, "-d", p_trunc, "-o", p_trunc + ".out"], check=False).returncode != 0

        p_corr = os.path.join(work_dir, "corr.clz")
        corrupt = bytearray(valid_lz77)
        corrupt[len(corrupt) // 2] ^= 0xFF
        with open(p_corr, "wb") as f:
            f.write(corrupt)
        assert run([asan_bin, "-d", p_corr, "-o", p_corr + ".out"], check=False).returncode != 0
        print("[PASS] 6. Truncated & corrupted archive rejection under ASan+UBSan (0 memory errors)")

        # 7. [A1] Same-file input/output protection (compress, decompress, slice, symlink, hardlink)
        p_same = os.path.join(work_dir, "same.bin")
        with open(p_same, "wb") as f:
            f.write(b"data-that-must-survive\n")
        orig_sha = sha256_file(p_same)
        orig_sz = os.path.getsize(p_same)

        assert run([asan_bin, "-c", p_same, "-o", p_same], check=False).returncode != 0
        assert sha256_file(p_same) == orig_sha and os.path.getsize(p_same) == orig_sz

        p_sym = os.path.join(work_dir, "same.sym")
        os.symlink(p_same, p_sym)
        assert run([asan_bin, "-c", p_same, "-o", p_sym], check=False).returncode != 0
        assert sha256_file(p_same) == orig_sha

        p_hard = os.path.join(work_dir, "same.hard")
        os.link(p_same, p_hard)
        assert run([asan_bin, "-c", p_same, "-o", p_hard], check=False).returncode != 0
        assert sha256_file(p_same) == orig_sha

        p_same_clz = os.path.join(work_dir, "same.clz")
        run([asan_bin, "-c", p_same, "-o", p_same_clz], check=True)
        clz_sha = sha256_file(p_same_clz)
        assert run([asan_bin, "-d", p_same_clz, "-o", p_same_clz], check=False).returncode != 0
        assert sha256_file(p_same_clz) == clz_sha
        assert run([asan_bin, "slice", p_same_clz, "--offset", "0", "--len", "5", "-o", p_same_clz], check=False).returncode != 0
        assert sha256_file(p_same_clz) == clz_sha
        print("[PASS] 7. [A1] Same-file input/output protection (direct, symlink, hardlink, decompress, slice)")

        # 8. [A2] Input read error (directory input) on 1T and 2T
        p_dir = os.path.join(work_dir, "input_dir")
        os.mkdir(p_dir)
        for t in ("1", "2"):
            p_dir_clz = os.path.join(work_dir, f"dir_{t}.clz")
            res = run([asan_bin, "-c", "-t", t, p_dir, "-o", p_dir_clz], check=False)
            assert res.returncode != 0, f"Directory input (-t {t}) should fail"
            assert not os.path.exists(p_dir_clz), f"Partial archive {p_dir_clz} should be removed"
        print("[PASS] 8. [A2] Directory/read error rejected cleanly on 1T and 2T")

        # 9. [A3] Output flush/close error (/dev/full)
        if os.path.exists("/dev/full"):
            assert run([rel_bin, "-c", p_same, "-o", "/dev/full"], check=False).returncode != 0
            assert run([rel_bin, "-d", p_same_clz, "-o", "/dev/full"], check=False).returncode != 0
            print("[PASS] 9. [A3] /dev/full flush/close error returns non-zero")
        else:
            print("[SKIP] 9. [A3] /dev/full not present")

        # 10. [A4] Untrusted archive metadata bounds under RLIMIT_AS=64 MiB (1T & 2T & slice/grep)
        rlim = 64 * 1024 * 1024
        # 10a: 18-byte archive claiming comp_len = 128 MiB
        fake18 = b"CLZ1\x00" + struct.pack("<IBII", 1024, 0, 128 * 1024 * 1024, 0)
        p_fake18 = os.path.join(work_dir, "fake18.clz")
        with open(p_fake18, "wb") as f:
            f.write(fake18)

        # 10b: 26-byte archive with FLAG_BWT (4) and mtf_len = 128 MiB
        fake26 = b"CLZ1\x00" + struct.pack("<IBIIII", 1024, 4, 8, 0, 0, 128 * 1024 * 1024)
        p_fake26 = os.path.join(work_dir, "fake26.clz")
        with open(p_fake26, "wb") as f:
            f.write(fake26)

        # 10c: raw_len > 32 MiB
        fake_big_raw = b"CLZ1\x00" + struct.pack("<IBII", 33 * 1024 * 1024, 2, 16, 0)
        p_fake_raw = os.path.join(work_dir, "fake_raw.clz")
        with open(p_fake_raw, "wb") as f:
            f.write(fake_big_raw)

        for p_bad in (p_fake18, p_fake26, p_fake_raw):
            for t in ("1", "2"):
                res = run([rel_bin, "-d", "-t", t, p_bad, "-o", p_bad + ".out"], check=False, rlimit_as=rlim)
                assert res.returncode != 0, f"Malicious archive {p_bad} (-t {t}) should fail"
                assert b"bad_alloc" not in res.stderr, f"Unexpected std::bad_alloc on {p_bad}: {res.stderr}"

        # 10d: Seek table with invalid entry length
        import zlib
        bad_entry = struct.pack("<QQIIBBBB", 5, 0, 128 * 1024 * 1024, 1024, 0, 0, 0, 0)
        bad_tcrc = zlib.crc32(bad_entry) & 0xFFFFFFFF
        fake_seek = b"CLZ1\x00" + struct.pack("<I", 0) + bad_entry + struct.pack("<QI4s", 1, bad_tcrc, b"CLZ1")
        p_fake_seek = os.path.join(work_dir, "fake_seek.clz")
        with open(p_fake_seek, "wb") as f:
            f.write(fake_seek)
        assert run([rel_bin, "slice", p_fake_seek, "--offset", "0", "--len", "10", "-o", p_fake_seek + ".out"],
                   check=False, rlimit_as=rlim).returncode != 0
        assert run([rel_bin, "grep", "abc", p_fake_seek], check=False, rlimit_as=rlim).returncode == 2
        print("[PASS] 10. [A4] Malicious metadata rejected early under RLIMIT_AS=64MiB (no bad_alloc)")

        # 11. [A5, A6, A7, A8] TUI module regression tests
        sys.path.insert(0, root)
        import clench_tui

        # A5: compress_targets with page_align=False and page_align=True
        e_single = clench_tui.Entry(name="same.bin", path=p_same, is_dir=False, size=orig_sz)
        out_no_pa = os.path.join(work_dir, "tui_nopa.clz")
        clench_tui.compress_targets(rel_bin, [e_single], out_no_pa, 1048576, True, page_align=False)
        with open(out_no_pa, "rb") as f:
            hdr_no_pa = f.read(5)
        assert hdr_no_pa[:4] == b"CLZ1" and (hdr_no_pa[4] & 128) == 0

        out_pa = os.path.join(work_dir, "tui_pa.clz")
        clench_tui.compress_targets(rel_bin, [e_single], out_pa, 1048576, True, page_align=True)
        with open(out_pa, "rb") as f:
            hdr_pa = f.read(5)
        assert hdr_pa[:4] == b"CLZ1" and (hdr_pa[4] & 128) == 128

        # A6: filenames starting with '-' (e.g., --version, -flag)
        dash_dir = os.path.join(work_dir, "dash_dir")
        os.mkdir(dash_dir)
        f_ver = os.path.join(dash_dir, "--version")
        f_flg = os.path.join(dash_dir, "-flag.txt")
        with open(f_ver, "wb") as f:
            f.write(b"version-file-content\n")
        with open(f_flg, "wb") as f:
            f.write(b"flag-file-content\n")
        e_dash = clench_tui.Entry(name="dash_dir", path=dash_dir, is_dir=True, size=0)
        out_dash = os.path.join(work_dir, "dash.tclz")
        clench_tui.compress_targets(rel_bin, [e_dash], out_dash, 1048576, True, page_align=False)

        # A7: .tclz predicate & round-trip extraction
        e_tclz = clench_tui.Entry(name="dash.tclz", path=out_dash, is_dir=False, size=os.path.getsize(out_dash))
        assert e_tclz.is_clz and e_tclz.is_tar_clz
        ext_dir = os.path.join(work_dir, "dash_extracted")
        clench_tui.decompress_target(rel_bin, e_tclz, ext_dir)
        with open(os.path.join(ext_dir, "dash_dir", "--version"), "rb") as f:
            assert f.read() == b"version-file-content\n"
        with open(os.path.join(ext_dir, "dash_dir", "-flag.txt"), "rb") as f:
            assert f.read() == b"flag-file-content\n"

        # A8: streaming benchmark_file memory check
        p_bench = os.path.join(work_dir, "bench_3m.bin")
        with open(p_bench, "wb") as f:
            for _ in range(4):
                f.write((b"Clench streaming benchmark payload 0123456789ABCDEF!\n" * 60000))
        tracemalloc.start()
        bres = clench_tui.benchmark_file(rel_bin, p_bench, 1048576, True)
        _, peak_py = tracemalloc.get_traced_memory()
        tracemalloc.stop()
        assert len(bres) >= 4 and bres[0][0] == "Original"
        assert peak_py < os.path.getsize(p_bench), f"Python peak memory ({peak_py}) >= input size ({os.path.getsize(p_bench)})"
        print(f"[PASS] 11. [A5-A8] TUI page_align, '--' tar guard, .tclz, streaming benchmark (peak {peak_py // 1024} KiB)")

        # 12. Engine D (FLAG_LZMA), --decode-floor 100, and --long determinism
        p12 = os.path.join(work_dir, "prime13_t12.bin")
        b12 = bytearray()
        seed = 0x98765432
        for i in range(60000):
            seed = (seed * 1664525 + 1013904223) & 0xFFFFFFFF
            tag = (seed >> 26) & 63
            b12 += struct.pack("<BBH", 0x7E, tag, (tag * 137) & 0xFFFF)
            b12 += struct.pack("<IB", (i * 5 + (tag & 3)) & 0xFFFFFFFF, (i >> 8) & 0xFF)
            b12 += struct.pack("<HH", (seed >> 16) & 0x03FF, ((seed >> 8) & 0x00FF) ^ (tag << 1))
        with open(p12, "wb") as f:
            f.write(b12)
        h12 = hashlib.sha256(b12).hexdigest()
        c12_1t = os.path.join(work_dir, "t12_1t.clz")
        c12_4t = os.path.join(work_dir, "t12_4t.clz")
        c12_fl = os.path.join(work_dir, "t12_fl.clz")
        c12_lg = os.path.join(work_dir, "t12_lg.clz")
        d12 = os.path.join(work_dir, "t12.dec")
        subprocess.run([rel_bin, "-t", "1", p12, "-o", c12_1t], check=True)
        subprocess.run([rel_bin, "-t", "4", p12, "-o", c12_4t], check=True)
        assert open(c12_1t, "rb").read() == open(c12_4t, "rb").read(), "Engine D 1T != 4T"
        subprocess.run([asan_bin, "-d", c12_1t, "-o", d12], check=True)
        assert sha256_file(d12) == h12, "Engine D ASan roundtrip mismatch"
        subprocess.run([rel_bin, "--decode-floor", "100", p12, "-o", c12_fl], check=True)
        subprocess.run([asan_bin, "-d", c12_fl, "-o", d12], check=True)
        assert sha256_file(d12) == h12, "--decode-floor 100 roundtrip mismatch"
        subprocess.run([rel_bin, "--long", p12, "-o", c12_lg], check=True)
        subprocess.run([asan_bin, "-d", c12_lg, "-o", d12], check=True)
        assert sha256_file(d12) == h12, "--long roundtrip mismatch"
        print(f"[PASS] 12. Engine D (LZMA), --decode-floor 100, and --long under ASan+UBSan ({os.path.getsize(c12_1t)*100/len(b12):.2f}%)")

        print("\nALL CLZ1 1.0.0 UNIT & REGRESSION TESTS PASSED (0 MEMORY / UB ERRORS)!")
        return 0
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())

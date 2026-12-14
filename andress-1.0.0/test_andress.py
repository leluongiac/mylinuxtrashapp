#!/usr/bin/env python3
"""Unit tests for andress following strict Arrange-Act-Assert (AAA) structure."""

import hashlib
import io
import os
import struct
import tempfile
import unittest
import zipfile
import zlib
from contextlib import redirect_stderr, redirect_stdout
from unittest import mock

from PIL import Image

import andress


def make_synthetic_apk(path: str) -> None:
    """Create a realistic synthetic APK with resources.arsc, dex, so, png, ctex, and old META-INF."""
    png_buf = io.BytesIO()
    Image.new("RGBA", (32, 32), (10, 120, 220, 255)).save(png_buf, format="PNG")
    png_bytes = png_buf.getvalue()

    with zipfile.ZipFile(path, "w") as z:
        z.writestr("META-INF/MANIFEST.MF", b"Manifest-Version: 1.0\r\n", compress_type=zipfile.ZIP_DEFLATED)
        z.writestr("META-INF/OLD.SF", b"old-sf", compress_type=zipfile.ZIP_DEFLATED)
        z.writestr("META-INF/OLD.RSA", b"old-rsa", compress_type=zipfile.ZIP_DEFLATED)
        z.writestr("resources.arsc", b"ARSC" + (b"\x01\x02\x03\x04" * 200), compress_type=zipfile.ZIP_STORED)
        z.writestr("classes.dex", b"dex\n035\x00" + (b"ABCD1234" * 500), compress_type=zipfile.ZIP_DEFLATED)
        z.writestr("lib/arm64-v8a/libtest.so", b"\x7fELF" + (b"FUNC_CODE_" * 600), compress_type=zipfile.ZIP_DEFLATED)
        z.writestr("assets/texture.ctex", b"CTEX" + (b"\x00\xff\x00\xaa" * 5000), compress_type=zipfile.ZIP_STORED)
        z.writestr("res/drawable/icon.png", png_bytes, compress_type=zipfile.ZIP_STORED)


def verify_apk_v2_digest(apk_path: str) -> bool:
    with open(apk_path, "rb") as f:
        data = f.read()
    eocd_off = data.rfind(b"PK\x05\x06")
    cd_off = struct.unpack_from("<I", data, eocd_off + 16)[0]
    if data[cd_off - 16 : cd_off] != b"APK Sig Block 42":
        return False
    footer_sz = struct.unpack_from("<Q", data, cd_off - 24)[0]
    block_start = cd_off - footer_sz - 8
    eocd_patched = bytearray(data[eocd_off:])
    struct.pack_into("<I", eocd_patched, 16, block_start)
    chunks = []
    for sec in (data[:block_start], data[cd_off:eocd_off], bytes(eocd_patched)):
        for i in range(0, len(sec), 1048576):
            c = sec[i : i + 1048576]
            chunks.append(hashlib.sha256(b"\xa5" + struct.pack("<I", len(c)) + c).digest())
    root_digest = hashlib.sha256(b"\x5a" + struct.pack("<I", len(chunks)) + b"".join(chunks)).digest()
    return root_digest in data[block_start:cd_off]


class TestAndressCLI(unittest.TestCase):
    def test_parse_single_positional_argument_defaults_to_overwrite(self):
        # Arrange
        parser = andress.build_parser()

        # Act
        args = parser.parse_args(["game.apk"])

        # Assert
        self.assertEqual(args.input_apk, "game.apk")
        self.assertIsNone(args.output_apk)
        self.assertEqual(args.mode, "safe")
        self.assertFalse(args.fullsucmanh)

    def test_parse_output_flag_and_fullsucmanh_flag(self):
        # Arrange
        parser = andress.build_parser()

        # Act
        args = parser.parse_args(["game.apk", "-o", "out.apk", "--fullsucmanh"])

        # Assert
        self.assertEqual(args.input_apk, "game.apk")
        self.assertEqual(args.output_apk, "out.apk")
        self.assertTrue(args.fullsucmanh)

    def test_help_is_vietnamese_impersonal_and_includes_examples(self):
        # Arrange
        parser = andress.build_parser()
        buf = io.StringIO()

        # Act
        with redirect_stdout(buf):
            with self.assertRaises(SystemExit) as ctx:
                parser.parse_args(["--help"])
        help_text = buf.getvalue()

        # Assert
        self.assertEqual(ctx.exception.code, 0)
        self.assertIn("tệp tin", help_text)
        self.assertIn("Ví dụ sử dụng:", help_text)
        self.assertIn("--fullsucmanh", help_text)
        self.assertNotIn("bạn", help_text.lower())
        self.assertNotIn("quý khách", help_text.lower())

    def test_invalid_cli_flag_shows_vietnamese_error_and_fix(self):
        # Arrange
        parser = andress.build_parser()
        err_buf = io.StringIO()

        # Act
        with redirect_stderr(err_buf):
            with self.assertRaises(SystemExit) as ctx:
                parser.parse_args(["--khongtontai"])
        err_text = err_buf.getvalue()

        # Assert
        self.assertEqual(ctx.exception.code, 2)
        self.assertIn("Lỗi tham số dòng lệnh:", err_text)
        self.assertIn("Cách sửa:", err_text)


class TestValidationAndErrors(unittest.TestCase):
    def setUp(self):
        self.tmp_dir = tempfile.mkdtemp(prefix="andress_ut_")

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp_dir, ignore_errors=True)

    def test_missing_input_file_raises_actionable_error(self):
        # Arrange
        missing = os.path.join(self.tmp_dir, "missing.apk")

        # Act & Assert
        with self.assertRaises(FileNotFoundError) as ctx:
            andress.validate_inputs(missing, missing, 15, 2, None, None)
        self.assertIn("Lỗi:", str(ctx.exception))
        self.assertIn("Cách sửa:", str(ctx.exception))

    def test_directory_as_input_raises_actionable_error(self):
        # Arrange
        dir_path = self.tmp_dir

        # Act & Assert
        with self.assertRaises(IsADirectoryError) as ctx:
            andress.validate_inputs(dir_path, os.path.join(self.tmp_dir, "out.apk"), 15, 2, None, None)
        self.assertIn("thư mục", str(ctx.exception))
        self.assertIn("Cách sửa:", str(ctx.exception))

    def test_corrupted_non_zip_file_raises_bad_zip_error(self):
        # Arrange
        bad_apk = os.path.join(self.tmp_dir, "corrupt.apk")
        with open(bad_apk, "wb") as f:
            f.write(b"NOT_A_ZIP_FILE")

        # Act & Assert
        with self.assertRaises(zipfile.BadZipFile) as ctx:
            andress.validate_inputs(bad_apk, bad_apk, 15, 2, None, None)
        self.assertIn("Cách sửa:", str(ctx.exception))

    def test_invalid_iterations_and_jobs_raise_value_error(self):
        # Arrange
        apk = os.path.join(self.tmp_dir, "valid.apk")
        make_synthetic_apk(apk)

        # Act & Assert
        with self.assertRaises(ValueError) as ctx_iter:
            andress.validate_inputs(apk, apk, 0, 2, None, None)
        self.assertIn("--iterations", str(ctx_iter.exception))

        with self.assertRaises(ValueError) as ctx_jobs:
            andress.validate_inputs(apk, apk, 15, 0, None, None)
        self.assertIn("--jobs", str(ctx_jobs.exception))

    def test_key_without_cert_raises_value_error(self):
        # Arrange
        apk = os.path.join(self.tmp_dir, "valid.apk")
        make_synthetic_apk(apk)

        # Act & Assert
        with self.assertRaises(ValueError) as ctx:
            andress.validate_inputs(apk, apk, 15, 2, "only.key", None)
        self.assertIn("--key", str(ctx.exception))
        self.assertIn("--cert", str(ctx.exception))

    def test_missing_output_parent_dir_raises_error(self):
        # Arrange
        apk = os.path.join(self.tmp_dir, "valid.apk")
        make_synthetic_apk(apk)
        bad_out = os.path.join(self.tmp_dir, "nonexistent_dir", "out.apk")

        # Act & Assert
        with self.assertRaises(FileNotFoundError) as ctx:
            andress.validate_inputs(apk, bad_out, 15, 2, None, None)
        self.assertIn("Thư mục đích", str(ctx.exception))
        self.assertIn("Cách sửa:", str(ctx.exception))

    def test_atomic_overwrite_preserves_original_apk_on_signing_error(self):
        # Arrange
        apk = os.path.join(self.tmp_dir, "app.apk")
        make_synthetic_apk(apk)
        with open(apk, "rb") as f:
            orig_bytes = f.read()
        bad_key = os.path.join(self.tmp_dir, "bad.key")
        bad_cert = os.path.join(self.tmp_dir, "bad.cert")
        with open(bad_key, "wb") as f:
            f.write(b"NOT_PEM")
        with open(bad_cert, "wb") as f:
            f.write(b"NOT_PEM")

        # Act
        with self.assertRaises(ValueError):
            andress.compress_apk(apk, None, mode="safe", iterations=1, jobs=1, key_path=bad_key, cert_path=bad_cert)

        # Assert
        with open(apk, "rb") as f:
            self.assertEqual(f.read(), orig_bytes)


class TestHardwareAndCompression(unittest.TestCase):
    def setUp(self):
        self.tmp_dir = tempfile.mkdtemp(prefix="andress_ut_comp_")

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp_dir, ignore_errors=True)

    def test_detect_hardware_profile_high_spec(self):
        # Arrange
        fake_mem = "MemTotal:       16384000 kB\n"

        # Act
        with mock.patch("os.cpu_count", return_value=16), \
             mock.patch("os.path.isfile", return_value=True), \
             mock.patch("builtins.open", mock.mock_open(read_data=fake_mem)):
            hw = andress.detect_hardware_profile()

        # Assert
        self.assertEqual(hw["mode"], "ultra")
        self.assertEqual(hw["jobs"], 16)
        self.assertEqual(hw["iterations"], 60)

    def test_detect_hardware_profile_low_spec(self):
        # Arrange
        fake_mem = "MemTotal:       1024000 kB\n"

        # Act
        with mock.patch("os.cpu_count", return_value=1), \
             mock.patch("os.path.isfile", return_value=True), \
             mock.patch("builtins.open", mock.mock_open(read_data=fake_mem)):
            hw = andress.detect_hardware_profile()

        # Assert
        self.assertEqual(hw["mode"], "ultra")
        self.assertEqual(hw["jobs"], 1)
        self.assertEqual(hw["iterations"], 20)

    def test_optimal_deflate_roundtrips_edge_cases(self):
        # Arrange
        zbin = andress.get_zopfli_binary(self.tmp_dir)
        samples = [b"", b"A", b"AndroidAPK" * 500, os.urandom(4096)]

        for raw in samples:
            # Act
            comp = andress.optimal_deflate(raw, zbin, 5, self.tmp_dir)
            decomp = zlib.decompress(comp, -15)

            # Assert
            self.assertEqual(decomp, raw)

    def test_optimize_png_lossless_handles_valid_and_corrupt_png(self):
        # Arrange
        buf = io.BytesIO()
        Image.new("RGB", (16, 16), (255, 0, 128)).save(buf, format="PNG")
        valid_png = buf.getvalue()
        corrupt_png = b"\x89PNG\r\n\x1a\n\x00\x00\x00\x20IDATcorrupt"

        # Act
        out_valid = andress.optimize_png_lossless(valid_png, None, 5, self.tmp_dir)
        out_corrupt = andress.optimize_png_lossless(corrupt_png, None, 5, self.tmp_dir)

        # Assert
        self.assertTrue(out_valid.startswith(b"\x89PNG\r\n\x1a\n"))
        self.assertEqual(Image.open(io.BytesIO(out_valid)).tobytes(), Image.open(io.BytesIO(valid_png)).tobytes())
        self.assertEqual(out_corrupt, corrupt_png)



    def test_ansi_theme_respects_no_color_and_renders_cyberpunk_gradient(self):
        # Arrange
        with mock.patch.dict(os.environ, {"NO_COLOR": "1"}):
            no_color_theme = andress.AnsiTheme(io.StringIO())
        color_theme = andress.AnsiTheme(io.StringIO(), force_color=True)

        # Act
        plain_bar = no_color_theme.gradient_bar(0.5, width=10)
        neon_bar = color_theme.gradient_bar(0.5, width=10)

        # Assert
        self.assertNotIn("\033[", plain_bar)
        self.assertIn("\033[38;2;", neon_bar)
        self.assertIn("█", neon_bar)


class TestEndToEndAPK(unittest.TestCase):
    def setUp(self):
        self.tmp_dir = tempfile.mkdtemp(prefix="andress_ut_e2e_")

    def tearDown(self):
        import shutil
        shutil.rmtree(self.tmp_dir, ignore_errors=True)

    def test_compress_apk_safe_mode_with_output_flag(self):
        # Arrange
        in_apk = os.path.join(self.tmp_dir, "in.apk")
        out_apk = os.path.join(self.tmp_dir, "out.apk")
        make_synthetic_apk(in_apk)

        # Act
        stats = andress.compress_apk(in_apk, out_apk, mode="safe", iterations=5, jobs=1)

        # Assert
        self.assertGreater(stats["original_size"], 0)
        self.assertTrue(verify_apk_v2_digest(out_apk))
        with zipfile.ZipFile(out_apk, "r") as z:
            self.assertIsNone(z.testzip())
            names = set(z.namelist())
            self.assertNotIn("META-INF/OLD.SF", names)
            self.assertIn("META-INF/CERT.RSA", names)
            self.assertEqual(z.getinfo("resources.arsc").compress_type, 0)
            self.assertEqual(z.getinfo("assets/texture.ctex").compress_type, 0)

    def test_compress_apk_fullsucmanh_overwrites_in_place_and_compresses_assets(self):
        # Arrange
        apk = os.path.join(self.tmp_dir, "target.apk")
        make_synthetic_apk(apk)
        orig_sz = os.path.getsize(apk)

        # Act
        with mock.patch("andress.detect_hardware_profile", return_value={
            "cpu_cores": 2, "ram_mb": 2048, "mode": "ultra", "jobs": 2, "iterations": 5
        }):
            ret = andress.main([apk, "--fullsucmanh"])

        # Assert
        self.assertEqual(ret, 0)
        self.assertLess(os.path.getsize(apk), orig_sz)
        self.assertTrue(verify_apk_v2_digest(apk))
        with zipfile.ZipFile(apk, "r") as z:
            self.assertIsNone(z.testzip())
            arsc = z.getinfo("resources.arsc")
            self.assertEqual(arsc.compress_type, 0)
            with open(apk, "rb") as f:
                data = f.read()
            fn_len, ex_len = struct.unpack_from("<HH", data, arsc.header_offset + 26)
            self.assertEqual((arsc.header_offset + 30 + fn_len + ex_len) % 4, 0)
            self.assertEqual(z.getinfo("assets/texture.ctex").compress_type, 8)

    def test_write_zip_aligned_aligns_stored_so_to_4096_and_arsc_to_4(self):
        # Arrange
        out_zip = os.path.join(self.tmp_dir, "aligned.apk")
        entries = [
            ("a.txt", b"hello", 0, b"hello"),
            ("resources.arsc", b"ARSC1234", 0, b"ARSC1234"),
            ("lib/arm64-v8a/libfoo.so", b"\x7fELF1234", 0, b"\x7fELF1234"),
        ]

        # Act
        andress.write_zip_aligned(entries, out_zip)

        # Assert
        with zipfile.ZipFile(out_zip, "r") as z, open(out_zip, "rb") as f:
            data = f.read()
            for name, align in [("resources.arsc", 4), ("lib/arm64-v8a/libfoo.so", 4096)]:
                info = z.getinfo(name)
                fn_len, ex_len = struct.unpack_from("<HH", data, info.header_offset + 26)
                data_off = info.header_offset + 30 + fn_len + ex_len
                self.assertEqual(data_off % align, 0)



class TestProgressTracker(unittest.TestCase):
    def test_progress_tracker_calculates_percentage_and_eta_seconds(self):
        # Arrange
        buf = io.StringIO()
        with mock.patch("time.monotonic", return_value=100.0):
            tracker = andress.ProgressTracker(total_entries=2, total_bytes=1000, stream=buf)

        # Act: 50% done after 10 seconds -> ETA should be ~10s
        with mock.patch("time.monotonic", return_value=110.0):
            tracker.update(500, force=True)
            mid_line = buf.getvalue().strip().splitlines()[-1]

        # Assert
        self.assertIn("50.0%", mid_line)
        self.assertIn("(1/2 mục)", mid_line)
        self.assertIn("Đã chạy: 10s", mid_line)
        self.assertIn("Còn lại: ~10s", mid_line)

        # Act: 100% done -> ETA should be 0s
        with mock.patch("time.monotonic", return_value=120.0):
            tracker.update(500, force=True)
            end_line = buf.getvalue().strip().splitlines()[-1]

        # Assert
        self.assertIn("100.0%", end_line)
        self.assertIn("(2/2 mục)", end_line)
        self.assertIn("Còn lại: 0s", end_line)



    def test_estimate_work_weight_distinguishes_incompressible_and_repetitive_data(self):
        # Arrange
        incompressible = os.urandom(32768)
        repetitive = b"\x00\xff\xaa\x55" * 8192

        # Act
        w_rand = andress.estimate_work_weight(incompressible)
        w_rep = andress.estimate_work_weight(repetitive)

        # Assert
        self.assertLess(w_rand, 1.0)
        self.assertGreater(w_rep, 1.0)

    def test_progress_tracker_weighted_kalman_eta_handles_heterogeneous_work(self):
        # Arrange
        buf = io.StringIO()
        with mock.patch("time.monotonic", return_value=0.0):
            tracker = andress.ProgressTracker(total_entries=2, total_bytes=2000, total_work=3000.0, stream=buf)

        # Act: first entry (1000 bytes, weight=1.0 -> 1000 work) takes 10s
        with mock.patch("time.monotonic", return_value=10.0):
            tracker.add_bytes(1000, weight=1.0, entry_done=True, force=True)
            line = buf.getvalue().strip().splitlines()[-1]

        # Assert: remaining work is 2000 at 100 work/s -> ETA ~20s, progress = 33.3%
        self.assertIn("33.3%", line)
        self.assertIn("Còn lại: ~20s", line)


if __name__ == "__main__":
    unittest.main()
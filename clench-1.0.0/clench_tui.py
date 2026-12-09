#!/usr/bin/env python3
"""
clench_tui.py - Interactive Linux Terminal UI (curses) for Clench (.clz).

Connects directly to the compiled C++17 `clench` CLI engine for maximum
compression ratio and native speed, with auto-refresh, responsive layout,
live progress/ETA, tar archiving (.tar.clz), and multi-compressor benchmarking.
"""

from __future__ import annotations

import bz2
import curses
import gzip
import io
import lzma
import os
import shutil
import subprocess
import sys
import tempfile
import time
from dataclasses import dataclass
from typing import Callable

BLOCK_SIZES = [
    ("1 MiB", 1_048_576),
    ("4 MiB", 4_194_304),
    ("8 MiB", 8_388_608),
    ("16 MiB", 16_777_216),
    ("32 MiB", 33_554_432),
]


def find_clench_bin() -> str:
    candidates = [
        shutil.which("clench"),
        os.path.join(os.path.dirname(os.path.abspath(__file__)), "clench"),
        os.path.expanduser("~/.local/bin/clench"),
        "/usr/local/bin/clench",
        "/usr/bin/clench",
    ]
    for c in candidates:
        if c and os.path.isfile(c) and os.access(c, os.X_OK):
            return c
    raise FileNotFoundError(
        "Khong tim thay binary 'clench'. Hay chay ./install.sh de bien dich va cai dat."
    )


def fmt_size(num: int) -> str:
    if num < 1024:
        return f"{num} B"
    val = float(num)
    for unit in ("KiB", "MiB", "GiB", "TiB"):
        val /= 1024.0
        if val < 1024.0 or unit == "TiB":
            return f"{val:.1f} {unit}"
    return f"{num} B"


@dataclass
class Entry:
    name: str
    path: str
    is_dir: bool
    size: int
    is_parent: bool = False

    @property
    def is_clz(self) -> bool:
        return not self.is_dir and (
            self.name.endswith(".clz") or self.name.endswith(".tclz")
        )

    @property
    def is_tar_clz(self) -> bool:
        return not self.is_dir and (
            self.name.endswith(".tar.clz") or self.name.endswith(".tclz")
        )


def list_directory(cwd: str, show_hidden: bool = False, filter_text: str = "") -> list[Entry]:
    entries: list[Entry] = []
    parent = os.path.dirname(cwd)
    if parent != cwd:
        entries.append(Entry(name="..", path=parent, is_dir=True, size=0, is_parent=True))

    dirs: list[Entry] = []
    files: list[Entry] = []
    ft = filter_text.lower()

    try:
        with os.scandir(cwd) as it:
            for de in it:
                name = de.name
                if not show_hidden and name.startswith("."):
                    continue
                if ft and ft not in name.lower():
                    continue
                try:
                    is_dir = de.is_dir(follow_symlinks=False)
                    size = 0 if is_dir else de.stat(follow_symlinks=False).st_size
                except OSError:
                    continue
                item = Entry(name=name, path=de.path, is_dir=is_dir, size=size)
                if is_dir:
                    dirs.append(item)
                else:
                    files.append(item)
    except OSError:
        pass

    dirs.sort(key=lambda e: e.name.lower())
    files.sort(key=lambda e: e.name.lower())
    entries.extend(dirs)
    entries.extend(files)
    return entries


def _run_clench_with_progress(
    cmd: list[str],
    total_fallback: int,
    stage_label: str,
    progress_cb: Callable[[int, int, str], None] | None,
) -> None:
    proc = subprocess.Popen(
        cmd,
        stderr=subprocess.PIPE,
        stdout=subprocess.DEVNULL,
        text=True,
        bufsize=1,
    )
    err_lines: list[str] = []
    assert proc.stderr is not None
    if progress_cb:
        progress_cb(0, max(1, total_fallback), stage_label)
    for line in proc.stderr:
        s = line.strip()
        if s.startswith("CLENCH_PROG "):
            parts = s.split(" ", 3)
            if len(parts) == 4 and progress_cb:
                done = int(parts[1])
                tot = int(parts[2]) or max(1, total_fallback)
                progress_cb(done, tot, parts[3])
        elif s:
            err_lines.append(s)
    rc = proc.wait()
    if rc != 0:
        raise RuntimeError("\n".join(err_lines) or f"clench exited with code {rc}")


def _estimate_targets_size(targets: list[Entry]) -> int:
    total = 0
    for t in targets:
        if not t.is_dir:
            total += t.size
        else:
            for root, _, files in os.walk(t.path):
                for fn in files:
                    try:
                        total += os.path.getsize(os.path.join(root, fn))
                    except OSError:
                        pass
    return max(1, total)


def compress_targets(
    clench_bin: str,
    targets: list[Entry],
    out_path: str,
    block_size: int,
    use_bcj: bool,
    page_align: bool = False,
    progress_cb: Callable[[int, int, str], None] | None = None,
) -> tuple[int, int, float]:
    t0 = time.monotonic()
    flags = ["-c", "-p", "-b", str(block_size)]
    if not use_bcj:
        flags.append("--no-bcj")
    if page_align:
        flags.append("--page-align")

    if len(targets) == 1 and not targets[0].is_dir:
        src = targets[0].path
        tin = os.path.getsize(src)
        cmd = [clench_bin, *flags, src, "-o", out_path]
        _run_clench_with_progress(cmd, tin, "Compressing", progress_cb)
    else:
        cwd = os.path.dirname(targets[0].path)
        names = [t.name for t in targets]
        est_in = _estimate_targets_size(targets)
        tar_proc = subprocess.Popen(
            ["tar", "-cf", "-", "-C", cwd, "--", *names],
            stdout=subprocess.PIPE,
        )
        assert tar_proc.stdout is not None
        clench_proc = subprocess.Popen(
            [clench_bin, *flags, "-", "-o", out_path],
            stdin=tar_proc.stdout,
            stderr=subprocess.PIPE,
            stdout=subprocess.DEVNULL,
            text=True,
            bufsize=1,
        )
        tar_proc.stdout.close()
        err_lines: list[str] = []
        assert clench_proc.stderr is not None
        if progress_cb:
            progress_cb(0, est_in, "Streaming tar -> clench")
        tin = est_in
        for line in clench_proc.stderr:
            s = line.strip()
            if s.startswith("CLENCH_PROG "):
                parts = s.split(" ", 3)
                if len(parts) == 4:
                    done = int(parts[1])
                    if parts[3] == "Done" and done > 0:
                        tin = done
                    if progress_cb:
                        progress_cb(done, max(est_in, done), parts[3])
            elif s:
                err_lines.append(s)
        rc_c = clench_proc.wait()
        rc_t = tar_proc.wait()
        if rc_t != 0 or rc_c != 0:
            raise RuntimeError("\n".join(err_lines) or f"tar={rc_t}, clench={rc_c}")

    tout = os.path.getsize(out_path)
    dt = max(time.monotonic() - t0, 1e-6)
    return tin, tout, dt


def decompress_target(
    clench_bin: str,
    entry: Entry,
    out_path: str,
    progress_cb: Callable[[int, int, str], None] | None = None,
) -> tuple[int, int, float, bool]:
    t0 = time.monotonic()
    tin = os.path.getsize(entry.path)

    if entry.is_tar_clz:
        os.makedirs(out_path, exist_ok=True)
        clench_proc = subprocess.Popen(
            [clench_bin, "-d", "-p", entry.path, "-o", "-"],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        assert clench_proc.stdout is not None and clench_proc.stderr is not None
        tar_proc = subprocess.Popen(
            ["tar", "-xf", "-", "-C", out_path],
            stdin=clench_proc.stdout,
            stderr=subprocess.PIPE,
        )
        clench_proc.stdout.close()
        if progress_cb:
            progress_cb(0, max(1, tin), "Streaming clench -> tar")
        tout = 0
        for raw_line in clench_proc.stderr:
            s = raw_line.decode("utf-8", errors="replace").strip()
            if s.startswith("CLENCH_PROG "):
                parts = s.split(" ", 3)
                if len(parts) == 4 and progress_cb:
                    progress_cb(int(parts[1]), int(parts[2]) or max(1, tin), parts[3])
        rc_c = clench_proc.wait()
        tar_err = tar_proc.stderr.read().decode("utf-8", errors="replace") if tar_proc.stderr else ""
        rc_t = tar_proc.wait()
        if rc_c != 0 or rc_t != 0:
            raise RuntimeError(tar_err.strip() or f"clench={rc_c}, tar={rc_t}")
        tout = _estimate_targets_size([Entry(name=os.path.basename(out_path), path=out_path, is_dir=True, size=0)])
        dt = max(time.monotonic() - t0, 1e-6)
        return tin, tout, dt, True

    cmd = [clench_bin, "-d", "-p", entry.path, "-o", out_path]
    _run_clench_with_progress(cmd, tin, "Decompressing", progress_cb)
    tout = os.path.getsize(out_path)
    dt = max(time.monotonic() - t0, 1e-6)
    return tin, tout, dt, False


class _CountingSink(io.RawIOBase):
    def __init__(self) -> None:
        self.count = 0

    def writable(self) -> bool:
        return True

    def write(self, b: bytes | bytearray | memoryview) -> int:
        n = len(b)
        self.count += n
        return n


def _run_stream_count(cmd: list[str], check: bool = True) -> tuple[int, int]:
    proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
    assert proc.stdout is not None
    total = 0
    try:
        while True:
            chunk = proc.stdout.read(65536)
            if not chunk:
                break
            total += len(chunk)
    finally:
        proc.stdout.close()
    rc = proc.wait()
    if check and rc != 0:
        raise subprocess.CalledProcessError(rc, cmd)
    return rc, total


def benchmark_file(
    clench_bin: str, path: str, block_size: int, use_bcj: bool
) -> list[tuple[str, int, float]]:
    orig_size = os.path.getsize(path)
    results: list[tuple[str, int, float]] = [("Original", orig_size, 0.0)]
    chunk_sz = 1024 * 1024

    flags = ["-c", "-b", str(block_size)]
    if not use_bcj:
        flags.append("--no-bcj")
    t0 = time.monotonic()
    _, clench_sz = _run_stream_count([clench_bin, *flags, path], check=True)
    results.append(("clench", clench_sz, time.monotonic() - t0))

    zstd_bin = shutil.which("zstd")
    if zstd_bin:
        t0 = time.monotonic()
        zrc, zsz = _run_stream_count([zstd_bin, "-19", "-T0", "-c", path], check=False)
        if zrc == 0:
            results.append(("zstd -19 -T0", zsz, time.monotonic() - t0))

    t0 = time.monotonic()
    gz_sink = _CountingSink()
    with gzip.GzipFile(fileobj=gz_sink, mode="wb", compresslevel=9) as gz_f:
        with open(path, "rb") as src_f:
            while True:
                buf = src_f.read(chunk_sz)
                if not buf:
                    break
                gz_f.write(buf)
    results.append(("gzip -9", gz_sink.count, time.monotonic() - t0))

    t0 = time.monotonic()
    bz_comp = bz2.BZ2Compressor(9)
    bz_sz = 0
    with open(path, "rb") as src_f:
        while True:
            buf = src_f.read(chunk_sz)
            if not buf:
                break
            bz_sz += len(bz_comp.compress(buf))
    bz_sz += len(bz_comp.flush())
    results.append(("bzip2 -9", bz_sz, time.monotonic() - t0))

    xz_bin = shutil.which("xz")
    xz_ok = False
    if xz_bin:
        t0 = time.monotonic()
        xrc, xsz = _run_stream_count([xz_bin, "-9", "-T0", "-c", path], check=False)
        if xrc == 0:
            results.append(("xz -9 -T0", xsz, time.monotonic() - t0))
            xz_ok = True
    if not xz_ok:
        t0 = time.monotonic()
        xz_comp = lzma.LZMACompressor(preset=9)
        xz_sz = 0
        with open(path, "rb") as src_f:
            while True:
                buf = src_f.read(chunk_sz)
                if not buf:
                    break
                xz_sz += len(xz_comp.compress(buf))
        xz_sz += len(xz_comp.flush())
        results.append(("xz -9", xz_sz, time.monotonic() - t0))

    return results


class ETAEstimator:
    """Adaptive median-filtered EWMA + post-warmup velocity ETA estimator."""

    def __init__(self, t0: float | None = None) -> None:
        self.t0 = time.monotonic() if t0 is None else t0
        self.stage_family = ""
        self.win_t0 = self.t0
        self.win_frac0 = 0.0
        self.first_t = self.t0
        self.first_frac = 0.0
        self.ewma_vel: float | None = None
        self.recent_vels: list[float] = []
        self.last_frac = 0.0
        self.last_update_t = self.t0
        self.last_eta = -1.0
        self.seen_nonzero = False

    @staticmethod
    def _stage_family(stage: str) -> str:
        s = stage.lower()
        if "decompress" in s or "giai nen" in s:
            return "decomp"
        if "compress" in s or "nen" in s or "streaming" in s:
            return "comp"
        return s

    def update(
        self, done: int, total: int, stage: str, now: float | None = None
    ) -> tuple[float, float, float]:
        if now is None:
            now = time.monotonic()
        elapsed = max(now - self.t0, 1e-6)
        frac = min(1.0, max(0.0, (done / total) if total > 0 else 0.0))

        fam = self._stage_family(stage)
        if fam != self.stage_family and stage != "Done":
            self.stage_family = fam
            self.win_t0 = now
            self.win_frac0 = frac
            self.first_t = now
            self.first_frac = frac
            self.ewma_vel = None
            self.recent_vels.clear()
            self.last_eta = -1.0
            self.seen_nonzero = frac > 0.0

        if frac >= 0.999 or stage == "Done":
            self.last_eta = 0.0
            self.last_frac = frac
            self.last_update_t = now
            return frac, elapsed, 0.0

        if frac <= self.last_frac + 1e-9 and self.last_eta >= 0.0:
            dt_tick = max(0.0, now - self.last_update_t)
            self.last_update_t = now
            self.last_eta = max(0.0, self.last_eta - dt_tick)
            return frac, elapsed, self.last_eta

        if not self.seen_nonzero and frac > 0.0:
            self.seen_nonzero = True
            self.win_t0 = now
            self.win_frac0 = frac
            self.first_t = now
            self.first_frac = frac
        else:
            win_dt = now - self.win_t0
            win_df = frac - self.win_frac0
            if win_dt >= 0.12 and win_df >= 0.01:
                inst_vel = win_df / win_dt
                if frac < 0.35 and elapsed > 0.05:
                    inst_vel = min(inst_vel, 1.5 * (frac / elapsed))
                self.recent_vels.append(inst_vel)
                if len(self.recent_vels) > 3:
                    self.recent_vels.pop(0)
                sorted_v = sorted(self.recent_vels)
                med_vel = sorted_v[len(sorted_v) // 2]
                if self.ewma_vel is None:
                    self.ewma_vel = med_vel
                else:
                    rel_diff = abs(med_vel - self.ewma_vel) / max(self.ewma_vel, 1e-9)
                    alpha = 0.60 if rel_diff > 0.25 else 0.35
                    self.ewma_vel = alpha * med_vel + (1.0 - alpha) * self.ewma_vel
                self.win_t0 = now
                self.win_frac0 = frac

        cum_vel: float | None = (frac / elapsed) if (frac >= 0.05 and elapsed >= 0.25) else None

        if self.ewma_vel is not None and cum_vel is not None:
            w_ewma = min(0.85, 0.50 + frac * 0.4)
            vel = w_ewma * self.ewma_vel + (1.0 - w_ewma) * cum_vel
        elif self.ewma_vel is not None:
            vel = self.ewma_vel
        elif cum_vel is not None and frac >= 0.20:
            vel = cum_vel
        else:
            vel = None

        if vel is not None and vel > 1e-9:
            eta = (1.0 - frac) / vel
        else:
            eta = -1.0

        self.last_frac = frac
        self.last_update_t = now
        self.last_eta = eta
        return frac, elapsed, eta


class ClenchTUI:
    def __init__(self, stdscr: "curses._CursesWindow", start_dir: str, clench_bin: str) -> None:
        self.stdscr = stdscr
        self.clench_bin = clench_bin
        self.cwd = os.path.abspath(start_dir)
        self.show_hidden = False
        self.filter_text = ""
        self.entries: list[Entry] = []
        self.cursor = 0
        self.scroll = 0
        self.selected: set[str] = set()
        self.block_idx = 2  # 8 MiB default
        self.use_bcj = True
        self.page_align = False
        self.status_msg = "San sang. Phim [c] nen (.clz), [x] giai nen, [b] benchmark, [q] thoat."
        self.last_report: list[str] = []
        self.cwd_mtime = self._get_cwd_mtime()
        self._init_colors()
        self.refresh()

    def _init_colors(self) -> None:
        curses.curs_set(0)
        if curses.has_colors():
            curses.start_color()
            curses.use_default_colors()
            curses.init_pair(1, curses.COLOR_CYAN, -1)
            curses.init_pair(2, curses.COLOR_GREEN, -1)
            curses.init_pair(3, curses.COLOR_YELLOW, -1)
            curses.init_pair(4, curses.COLOR_RED, -1)
            curses.init_pair(5, curses.COLOR_BLACK, curses.COLOR_CYAN)
            curses.init_pair(6, curses.COLOR_MAGENTA, -1)

    def _get_cwd_mtime(self) -> int:
        try:
            return os.stat(self.cwd).st_mtime_ns
        except OSError:
            return 0

    def refresh(self, preserve_cursor: bool = False) -> None:
        prev_name = None
        if preserve_cursor and self.entries and 0 <= self.cursor < len(self.entries):
            prev_name = self.entries[self.cursor].name
        self.entries = list_directory(self.cwd, self.show_hidden, self.filter_text)
        self.cwd_mtime = self._get_cwd_mtime()
        existing_paths = {e.path for e in self.entries}
        self.selected.intersection_update(existing_paths)
        if not self.entries:
            self.cursor = 0
        elif prev_name is not None:
            for idx, e in enumerate(self.entries):
                if e.name == prev_name:
                    self.cursor = idx
                    return
            if self.cursor >= len(self.entries):
                self.cursor = len(self.entries) - 1
        elif self.cursor >= len(self.entries):
            self.cursor = len(self.entries) - 1

    def check_auto_refresh(self) -> bool:
        cur_mtime = self._get_cwd_mtime()
        if cur_mtime != self.cwd_mtime:
            self.refresh(preserve_cursor=True)
            return True
        return False

    def _safe_addnstr(self, y: int, x: int, text: str, max_w: int, attr: int = 0) -> None:
        if max_w <= 0 or y < 0:
            return
        try:
            self.stdscr.addnstr(y, x, text, max_w, attr)
        except curses.error:
            pass

    def draw(self) -> None:
        self.stdscr.erase()
        h, w = self.stdscr.getmaxyx()
        min_w, min_h = 56, 14
        if h < min_h or w < min_w:
            msg1 = "Cua so terminal qua nho!"
            msg2 = f"Can toi thieu {min_w}x{min_h} (hien tai: {w}x{h})."
            msg3 = "Vui long keo rong cua so."
            cy = max(0, h // 2 - 1)
            self._safe_addnstr(cy, max(0, (w - len(msg1)) // 2), msg1, w - 1, curses.color_pair(4) | curses.A_BOLD)
            if cy + 1 < h:
                self._safe_addnstr(cy + 1, max(0, (w - len(msg2)) // 2), msg2, w - 1, curses.color_pair(3))
            if cy + 2 < h:
                self._safe_addnstr(cy + 2, max(0, (w - len(msg3)) // 2), msg3, w - 1, curses.A_DIM)
            self.stdscr.refresh()
            return

        title = " Clench 1.0.0 TUI (.clz) | CLZ1 Live-Addressable + Shuffle + BWT + CM + LZMA "
        self._safe_addnstr(0, 0, title[:w].ljust(w), w, curses.color_pair(5) | curses.A_BOLD)

        path_line = f" Thu muc: {self.cwd}"
        if self.filter_text:
            path_line += f"  [Loc: '{self.filter_text}']"
        self._safe_addnstr(1, 0, path_line, w - 1, curses.color_pair(1) | curses.A_BOLD)

        two_pane = w >= 78
        if two_pane:
            left_w = max(32, int(w * 0.56))
            right_x = left_w + 1
            right_w = w - right_x - 1
            body_top = 3
            body_h = h - 5
            for row in range(body_top, body_top + body_h):
                self._safe_addnstr(row, left_w, "|", 1, curses.A_DIM)
        else:
            left_w = w
            body_top = 3
            body_h = h - 7

        if self.cursor < self.scroll:
            self.scroll = self.cursor
        elif self.cursor >= self.scroll + body_h:
            self.scroll = self.cursor - body_h + 1

        for idx in range(body_h):
            ei = self.scroll + idx
            if ei >= len(self.entries):
                break
            e = self.entries[ei]
            y = body_top + idx
            is_cur = ei == self.cursor
            is_sel = e.path in self.selected

            mark = "*" if is_sel else " "
            tag = "[DIR]" if e.is_dir else fmt_size(e.size).rjust(9)
            name_max = max(8, left_w - 14)
            disp_name = e.name[:name_max]
            line = f"{mark} {disp_name:<{name_max}} {tag}"

            if is_cur:
                attr = curses.color_pair(5) | curses.A_BOLD
            elif is_sel:
                attr = curses.color_pair(3) | curses.A_BOLD
            elif e.is_dir:
                attr = curses.color_pair(1) | curses.A_BOLD
            elif e.is_clz:
                attr = curses.color_pair(2) | curses.A_BOLD
            else:
                attr = curses.A_NORMAL

            self._safe_addnstr(y, 0, line[:left_w].ljust(left_w), left_w, attr)

        b_label, _ = BLOCK_SIZES[self.block_idx]
        bcj_str = "BAT" if self.use_bcj else "TAT"
        align_str = "BAT" if self.page_align else "TAT"

        if two_pane:
            ry = body_top
            self._safe_addnstr(ry, right_x, "THONG TIN & DIEU KHIEN", right_w, curses.color_pair(6) | curses.A_BOLD)
            ry += 2

            cur_entry = self.entries[self.cursor] if self.entries else None
            if self.selected:
                self._safe_addnstr(ry, right_x, f"Da chon: {len(self.selected)} muc", right_w, curses.color_pair(3) | curses.A_BOLD)
                ry += 1
            elif cur_entry:
                kind = "Thu muc" if cur_entry.is_dir else ("Goi Clench" if cur_entry.is_clz else "Tep")
                self._safe_addnstr(ry, right_x, f"Muc: {cur_entry.name}", right_w, curses.A_BOLD)
                ry += 1
                self._safe_addnstr(ry, right_x, f"Loai: {kind} | {fmt_size(cur_entry.size)}", right_w)
                ry += 1

            ry += 1
            self._safe_addnstr(ry, right_x, f"Block: {b_label} | BCJ: {bcj_str} | Align4K: {align_str}", right_w, curses.color_pair(1))
            ry += 2

            controls = [
                ("j/k", "Di chuyen"),
                ("Enter", "Mo / Chon nhanh"),
                ("Space", "Danh dau nhieu muc"),
                ("c / x", "Nen / Giai nen (.clz)"),
                ("b", "Benchmark vs zstd/xz"),
                ("s / f", "Block size / ELF BCJ"),
                ("p / F", "Align 4K / Grep .clz"),
                ("r / h", "Lam moi / Tep an"),
                ("/ / q", "Loc ten / Thoat"),
            ]
            for k, desc in controls:
                if ry >= body_top + body_h - 1:
                    break
                self._safe_addnstr(ry, right_x, f"[{k}] {desc}", right_w)
                ry += 1

            if self.last_report and ry + 2 < body_top + body_h:
                ry += 1
                self._safe_addnstr(ry, right_x, "KET QUA GAN NHAT:", right_w, curses.color_pair(2) | curses.A_BOLD)
                ry += 1
                for line in self.last_report:
                    if ry >= body_top + body_h:
                        break
                    self._safe_addnstr(ry, right_x, line, right_w)
                    ry += 1
        else:
            self._safe_addnstr(h - 4, 0, f" Block: {b_label} | BCJ: {bcj_str} | 4K: {align_str}", w - 1, curses.color_pair(1))
            self._safe_addnstr(h - 3, 0, " [c] Nen [x] Giai nen [b] Bench [s] Block [r] Refresh [q] Thoat", w - 1, curses.A_DIM)

        self._safe_addnstr(h - 2, 0, "-" * (w - 1), w - 1, curses.A_DIM)
        self._safe_addnstr(h - 1, 0, f" {self.status_msg}", w - 1, curses.color_pair(3))
        self.stdscr.refresh()

    def prompt_input(self, prompt: str, default: str = "") -> str | None:
        h, w = self.stdscr.getmaxyx()
        win_w = max(24, min(w - 4, 72))
        win_h = 5
        y0 = max(1, (h - win_h) // 2)
        x0 = max(1, (w - win_w) // 2)

        win = curses.newwin(win_h, win_w, y0, x0)
        win.keypad(True)
        buf = list(default)
        curses.curs_set(1)
        try:
            while True:
                win.erase()
                win.box()
                win.addnstr(1, 2, prompt, win_w - 4, curses.A_BOLD)
                text = "".join(buf)
                vis = text[-(win_w - 5):]
                win.addnstr(2, 2, vis, win_w - 4)
                win.addnstr(3, 2, "[Enter] Xac nhan   [Esc] Huy", win_w - 4, curses.A_DIM)
                win.move(2, 2 + len(vis))
                win.refresh()

                ch = win.getch()
                if ch == curses.KEY_RESIZE:
                    self.draw()
                    h, w = self.stdscr.getmaxyx()
                    win_w = max(24, min(w - 4, 72))
                    y0 = max(1, (h - win_h) // 2)
                    x0 = max(1, (w - win_w) // 2)
                    win = curses.newwin(win_h, win_w, y0, x0)
                    win.keypad(True)
                    continue
                if ch in (10, 13, curses.KEY_ENTER):
                    return "".join(buf).strip()
                if ch == 27:
                    return None
                if ch in (curses.KEY_BACKSPACE, 127, 8):
                    if buf:
                        buf.pop()
                elif 32 <= ch <= 126:
                    buf.append(chr(ch))
        finally:
            curses.curs_set(0)

    def show_busy(self, message: str) -> None:
        h, w = self.stdscr.getmaxyx()
        self._safe_addnstr(h - 1, 0, f" {message}".ljust(w - 1), w - 1, curses.color_pair(5) | curses.A_BOLD)
        self.stdscr.refresh()

    @staticmethod
    def _fmt_eta(seconds: float) -> str:
        if seconds < 0 or seconds > 86400:
            return "--:--"
        s = int(round(seconds))
        m, s = divmod(s, 60)
        h, m = divmod(m, 60)
        if h > 0:
            return f"{h}h{m:02d}m{s:02d}s"
        if m > 0:
            return f"{m}m{s:02d}s"
        return f"{s}s"

    def make_progress_cb(self, title: str):
        est = ETAEstimator()
        last_draw = [0.0]
        bg_drawn = [False]
        win_holder: list["curses._CursesWindow | None"] = [None]

        def _cb(done: int, total: int, stage: str) -> None:
            now = time.monotonic()
            resized = False
            self.stdscr.nodelay(True)
            try:
                while True:
                    k = self.stdscr.getch()
                    if k == -1:
                        break
                    if k == curses.KEY_RESIZE:
                        resized = True
            finally:
                self.stdscr.nodelay(False)
                self.stdscr.timeout(800)

            frac, elapsed, eta = est.update(done, total, stage, now=now)
            if not resized and done < total and (now - last_draw[0]) < 0.08:
                return
            last_draw[0] = now

            pct = frac * 100.0
            eta_str = self._fmt_eta(eta) if eta >= 0 else "dang tinh..."

            h, w = self.stdscr.getmaxyx()
            if not bg_drawn[0] or resized:
                self.draw()
                bg_drawn[0] = True
                win_holder[0] = None

            if h < 14 or w < 56:
                return

            box_w = min(w - 4, 68)
            box_h = 8
            y0 = (h - box_h) // 2
            x0 = (w - box_w) // 2
            win = win_holder[0]
            if win is None:
                win = curses.newwin(box_h, box_w, y0, x0)
                win_holder[0] = win
            win.erase()
            win.box()
            inner_w = box_w - 4
            bar_w = max(10, inner_w - 9)
            filled = int(round(bar_w * frac))
            bar = "#" * filled + "-" * (bar_w - filled)

            win.addnstr(1, 2, title[:inner_w], inner_w, curses.color_pair(6) | curses.A_BOLD)
            win.addnstr(2, 2, f"Giai doan: {stage}"[:inner_w], inner_w, curses.color_pair(1))
            win.addnstr(4, 2, f"[{bar}] {pct:5.1f}%", inner_w, curses.color_pair(2) | curses.A_BOLD)
            info = (
                f"{fmt_size(done)} / {fmt_size(total)} | "
                f"Da qua: {self._fmt_eta(elapsed)} | "
                f"Con lai: ~{eta_str}"
            )
            win.addnstr(6, 2, info[:inner_w], inner_w, curses.color_pair(3))
            win.noutrefresh()
            curses.doupdate()

        return _cb

    def _get_action_targets(self) -> list[Entry]:
        if self.selected:
            by_path = {e.path: e for e in self.entries if not e.is_parent}
            res = [by_path[p] for p in self.selected if p in by_path]
            if res:
                return res
        if self.entries:
            cur = self.entries[self.cursor]
            if not cur.is_parent:
                return [cur]
        return []

    def action_compress(self) -> None:
        targets = self._get_action_targets()
        if not targets:
            self.status_msg = "Chua chon tep hoac thu muc nao de nen."
            return

        if len(targets) == 1 and not targets[0].is_dir:
            default_out = f"{targets[0].name}.clz"
        elif len(targets) == 1:
            default_out = f"{targets[0].name}.tar.clz"
        else:
            default_out = "archive.tar.clz"

        out_name = self.prompt_input("Ten tep nen dau ra (.clz):", default_out)
        if not out_name:
            self.status_msg = "Da huy nen."
            return

        out_path = out_name if os.path.isabs(out_name) else os.path.join(self.cwd, out_name)
        _, bsize = BLOCK_SIZES[self.block_idx]
        cb = self.make_progress_cb(f"Dang nen -> {os.path.basename(out_path)}")
        try:
            tin, tout, dt = compress_targets(
                self.clench_bin, targets, out_path, bsize, self.use_bcj, page_align=self.page_align, progress_cb=cb
            )
            ratio = (tout / tin * 100.0) if tin > 0 else 0.0
            bpb = (tout * 8.0 / tin) if tin > 0 else 0.0
            self.last_report = [
                f"Nen: {os.path.basename(out_path)}",
                f"{fmt_size(tin)} -> {fmt_size(tout)} ({ratio:.2f}%)",
                f"{bpb:.3f} bpb trong {dt:.2f}s",
            ]
            self.status_msg = f"Nen xong! {fmt_size(tin)} -> {fmt_size(tout)} ({ratio:.2f}%) [{dt:.2f}s]"
            self.selected.clear()
            self.refresh()
        except Exception as exc:
            self.status_msg = f"Loi nen: {exc}"

    def action_decompress(self) -> None:
        if not self.entries:
            return
        cur = self.entries[self.cursor]
        if cur.is_parent or cur.is_dir or not cur.is_clz:
            self.status_msg = "Hay chon mot tep .clz, .tar.clz hoac .tclz de giai nen."
            return

        if cur.is_tar_clz:
            default_out = cur.name
            for suf in (".tar.clz", ".tclz"):
                if default_out.endswith(suf):
                    default_out = default_out[: -len(suf)] + "_extracted"
                    break
            prompt = "Thu muc dich de giai nen:"
        else:
            default_out = cur.name[:-4] if cur.name.endswith(".clz") else cur.name + ".out"
            prompt = "Ten tep sau khi giai nen:"

        out_name = self.prompt_input(prompt, default_out)
        if not out_name:
            self.status_msg = "Da huy giai nen."
            return

        out_path = out_name if os.path.isabs(out_name) else os.path.join(self.cwd, out_name)
        cb = self.make_progress_cb(f"Dang giai nen -> {cur.name}")
        try:
            tin, tout, dt, is_tar = decompress_target(
                self.clench_bin, cur, out_path, progress_cb=cb
            )
            kind = "thu muc" if is_tar else "tep"
            self.last_report = [
                f"Giai nen {kind}: {os.path.basename(out_path)}",
                f"{fmt_size(tin)} -> {fmt_size(tout)}",
                f"Thoi gian: {dt:.2f}s (CRC32 OK)",
            ]
            self.status_msg = f"Giai nen thanh cong -> {os.path.basename(out_path)} [{dt:.2f}s]"
            self.refresh()
        except Exception as exc:
            self.status_msg = f"Loi giai nen: {exc}"

    def action_grep(self) -> None:
        if not self.entries:
            return
        cur = self.entries[self.cursor]
        if cur.is_dir or cur.is_parent or not cur.is_clz:
            self.status_msg = "Grep chi ap dung cho tep .clz."
            return
        pat = self.prompt_input(f"Grep trong {cur.name}:")
        if not pat:
            return
        self.show_busy(f"Dang grep '{pat}' trong {cur.name}...")
        try:
            t0 = time.monotonic()
            proc = subprocess.run(
                [self.clench_bin, "grep", "-n", pat, cur.path],
                capture_output=True,
                text=True,
                errors="replace",
            )
            dt = time.monotonic() - t0
            if proc.returncode not in (0, 1):
                raise RuntimeError(proc.stderr.strip() or f"exit={proc.returncode}")
            matches = [ln for ln in proc.stdout.splitlines() if ln.strip()]
            lines = [f"Grep '{pat}' ({len(matches)} dong, {dt:.2f}s):"]
            for ln in matches[:12]:
                lines.append(ln)
            if len(matches) > 12:
                lines.append(f"... (+{len(matches) - 12} dong nua)")
            self.last_report = lines
            self.status_msg = f"Grep xong: {len(matches)} ket qua trong {dt:.2f}s."
        except Exception as exc:
            self.status_msg = f"Loi grep: {exc}"

    def action_benchmark(self) -> None:
        if not self.entries:
            return
        cur = self.entries[self.cursor]
        if cur.is_dir or cur.is_parent:
            self.status_msg = "Benchmark chi ap dung cho tep don."
            return
        _, bsize = BLOCK_SIZES[self.block_idx]
        self.show_busy(f"Dang benchmark {cur.name} (clench vs zstd/gzip/bz2/xz)...")
        try:
            res = benchmark_file(self.clench_bin, cur.path, bsize, self.use_bcj)
            orig = max(res[0][1], 1)
            lines = [f"Benchmark: {cur.name}"]
            for name, sz, dt in res:
                pct = sz / orig * 100.0
                lines.append(f"{name:<8}: {fmt_size(sz):>8} ({pct:5.1f}%) {dt:.2f}s")
            self.last_report = lines
            self.status_msg = f"Benchmark xong cho {cur.name}."
        except Exception as exc:
            self.status_msg = f"Loi benchmark: {exc}"

    def run(self) -> None:
        self.stdscr.timeout(800)
        while True:
            self.draw()
            ch = self.stdscr.getch()

            if ch == -1:
                self.check_auto_refresh()
                continue
            elif ch in (ord("q"), ord("Q")):
                break
            elif ch == ord("r"):
                self.refresh(preserve_cursor=True)
                self.status_msg = "Da lam moi danh sach tep."
            elif ch == curses.KEY_RESIZE:
                continue
            elif ch in (curses.KEY_UP, ord("k")):
                if self.cursor > 0:
                    self.cursor -= 1
            elif ch in (curses.KEY_DOWN, ord("j")):
                if self.cursor + 1 < len(self.entries):
                    self.cursor += 1
            elif ch == ord("g"):
                self.cursor = 0
            elif ch == ord("G"):
                if self.entries:
                    self.cursor = len(self.entries) - 1
            elif ch in (10, 13, curses.KEY_ENTER):
                if self.entries:
                    cur = self.entries[self.cursor]
                    if cur.is_dir:
                        self.cwd = os.path.abspath(cur.path)
                        self.cursor = 0
                        self.scroll = 0
                        self.filter_text = ""
                        self.refresh()
                        self.status_msg = f"Da chuyen toi {self.cwd}"
                    elif cur.is_clz:
                        self.action_decompress()
                    else:
                        self.action_compress()
            elif ch == ord(" "):
                if self.entries:
                    cur = self.entries[self.cursor]
                    if not cur.is_parent:
                        if cur.path in self.selected:
                            self.selected.remove(cur.path)
                        else:
                            self.selected.add(cur.path)
                        if self.cursor + 1 < len(self.entries):
                            self.cursor += 1
            elif ch == ord("c"):
                self.action_compress()
            elif ch == ord("x"):
                self.action_decompress()
            elif ch == ord("b"):
                self.action_benchmark()
            elif ch == ord("s"):
                self.block_idx = (self.block_idx + 1) % len(BLOCK_SIZES)
                lbl, _ = BLOCK_SIZES[self.block_idx]
                self.status_msg = f"Da doi Block size -> {lbl}"
            elif ch == ord("f"):
                self.use_bcj = not self.use_bcj
                self.status_msg = f"ELF BCJ filter -> {'BAT' if self.use_bcj else 'TAT'}"
            elif ch == ord("p"):
                self.page_align = not self.page_align
                self.status_msg = f"Align 4K (--page-align) -> {'BAT' if self.page_align else 'TAT'}"
            elif ch == ord("F"):
                self.action_grep()
            elif ch == ord("h"):
                self.show_hidden = not self.show_hidden
                self.refresh()
                self.status_msg = f"Tep an: {'HIEN' if self.show_hidden else 'AN'}"
            elif ch == ord("/"):
                q = self.prompt_input("Loc theo ten (de trong de xoa loc):", self.filter_text)
                if q is not None:
                    self.filter_text = q
                    self.cursor = 0
                    self.scroll = 0
                    self.refresh()


def main() -> int:
    start_dir = sys.argv[1] if len(sys.argv) > 1 else os.getcwd()
    if not os.path.isdir(start_dir):
        sys.stderr.write(f"Thu muc khong ton tai: {start_dir}\n")
        return 1
    try:
        clench_bin = find_clench_bin()
    except FileNotFoundError as exc:
        sys.stderr.write(f"Error: {exc}\n")
        return 1
    curses.wrapper(lambda stdscr: ClenchTUI(stdscr, start_dir, clench_bin).run())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

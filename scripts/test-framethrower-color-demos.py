#!/usr/bin/env python3
"""
Puppet test suite for Genera Color-Demo, FrameThrower Utilities, and LLE/FPU verification
on a live XL1200 emulator.

Supports two workflows:
1. Attach mode (default): connects to an already-running ivory-xl1200 via --sock / --tcp
   (or auto-discovers /tmp/ivory-xl1200-*.sock), verifies FrameThrower mode/topology/FPU
   status via `ft status` / `ft hazards`, optionally executes Genera hardware diagnostics
   (`CHECK-INTERBOARD-BUS`, `FPU-AVAILABLE` / `CHECK-FOR-FPU`, S-Graphics probe), runs
   FrameThrower Utilities + the 14 Color-Demo visual test cases, dumps every rendered
   frame via `color-dump`, converts to PNG (if ffmpeg is present), and checks quantitative
   color/geometry invariants.
2. Managed multi-mode pass runner (--emulator <path> --modes auto,lle[,lle+fpu]):
   spawns an isolated ivory-xl1200 per mode spec with a dedicated AF_UNIX debug socket,
   waits for Genera 8.3 Color + FrameThrower boot, runs the full diagnostic + Color-Demo
   suite into <out-dir>/<mode>/, cleanly shuts down the spawned child PID, and prints a
   combined matrix report.
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import shlex
import shutil
import socket
import subprocess
import sys
import time
from collections import Counter
from dataclasses import dataclass, field
from typing import Callable, Optional


def _parse_int_prefix(value: Optional[str], default: int = 0) -> int:
    if not value:
        return default
    m = re.match(r"^-?\d+", value.strip())
    return int(m.group(0)) if m else default


@dataclass
class FtBoardStatus:
    slot: int
    component: int = 0
    state: str = "unknown"
    latched: str = "unknown"
    pc: str = "0x0000"
    cyc: int = 0
    haz: int = 0
    fpu_present: bool = False
    fpu_running: bool = False
    fpu_coint: bool = False
    fpu_pc: str = "0x0000"


@dataclass
class FtStatus:
    attached: bool = False
    boards: int = 0
    base: str = "0x00000000"
    ccu: bool = False
    folded: bool = False
    policy: str = "unknown"
    latched: str = "unknown"
    lle_active: bool = False
    asq_run: bool = False
    strict: bool = False
    fpu_enabled: bool = False
    ucode_dirty: bool = False
    dirty_seq: int = 0
    cycles: int = 0
    vram_wr: int = 0
    hle_cmds: int = 0
    hle_unimpl: int = 0
    vbl: int = 0
    hazards: int = 0
    switches: int = 0
    profile: str = "-"
    board_details: list[FtBoardStatus] = field(default_factory=list)
    raw: str = ""


class EmuCtl:
    def __init__(self, sock_path: Optional[str] = None, tcp: Optional[str] = None):
        self.sock_path = sock_path
        self.tcp = tcp
        if not self.sock_path and not self.tcp:
            socks = sorted(glob.glob("/tmp/ivory-xl1200-*.sock"))
            if not socks:
                raise SystemExit("ERROR: no active /tmp/ivory-xl1200-*.sock found")
            self.sock_path = socks[-1]

    def cmd(self, line: str, timeout: float = 15.0) -> str:
        if self.tcp:
            host, port_s = self.tcp.rsplit(":", 1)
            s = socket.create_connection((host, int(port_s)), timeout=timeout)
        else:
            s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            s.settimeout(timeout)
            assert self.sock_path is not None
            s.connect(self.sock_path)
        try:
            s.sendall((line + "\n").encode("utf-8"))
            s.shutdown(socket.SHUT_WR)
            chunks = []
            while True:
                data = s.recv(65536)
                if not data:
                    break
                chunks.append(data)
            return b"".join(chunks).decode("utf-8", errors="replace").strip()
        finally:
            s.close()

    def hw(self) -> dict[str, str]:
        out = self.cmd("hw")
        info: dict[str, str] = {"raw": out}
        for m in re.finditer(r"(\w+)=([^\s]+)", out):
            info[m.group(1)] = m.group(2)
        return info

    def ft_status(self) -> FtStatus:
        out = self.cmd("ft status")
        st = FtStatus(raw=out)
        if out.startswith("ERR"):
            return st
        st.attached = True
        for raw_line in out.splitlines():
            line = raw_line.strip()
            bm = re.match(r"^board\[(\d+)\]:\s*(.*)$", line)
            if bm:
                slot = int(bm.group(1))
                rest = bm.group(2)
                kv = {m.group(1): m.group(2) for m in re.finditer(r"(\w+)=([^\s]+)", rest)}
                bs = FtBoardStatus(
                    slot=slot,
                    component=_parse_int_prefix(kv.get("comp"), 0),
                    state=kv.get("state", "unknown"),
                    latched=kv.get("latched", "unknown").lower(),
                    pc=kv.get("pc", "0x0000").split("(")[0],
                    cyc=_parse_int_prefix(kv.get("cyc"), 0),
                    haz=_parse_int_prefix(kv.get("haz"), 0),
                )
                fpu_tok = kv.get("fpu", "off")
                bs.fpu_present = fpu_tok.startswith("on")
                fm = re.search(r"run=(\d+),coint=(\d+),pc=(0x[0-9A-Fa-f]+)", fpu_tok)
                if fm:
                    bs.fpu_running = fm.group(1) == "1"
                    bs.fpu_coint = fm.group(2) == "1"
                    bs.fpu_pc = fm.group(3)
                st.board_details.append(bs)
                continue

            if line.startswith("OK ") or line.startswith("ERR "):
                continue
            kv = {m.group(1): m.group(2) for m in re.finditer(r"(\w+)=([^\s]+)", line)}
            if line.startswith("FrameThrower:"):
                st.boards = _parse_int_prefix(kv.get("boards"), st.boards)
                st.base = kv.get("base", st.base)
                st.ccu = kv.get("ccu") == "true"
                st.folded = kv.get("folded") == "true"
            elif line.startswith("mode"):
                st.policy = kv.get("policy", st.policy).lower()
                st.latched = kv.get("latched", st.latched).lower()
                st.lle_active = kv.get("lle_active") == "true"
                st.asq_run = kv.get("asq_run") == "true"
                st.strict = kv.get("strict") == "true"
                st.fpu_enabled = kv.get("fpu") == "true"
                st.ucode_dirty = kv.get("ucode_dirty") == "true"
            elif line.startswith("regs"):
                st.dirty_seq = _parse_int_prefix(kv.get("dirty_seq"), st.dirty_seq)
            elif line.startswith("stats"):
                st.cycles = _parse_int_prefix(kv.get("cycles"), st.cycles)
                st.vram_wr = _parse_int_prefix(kv.get("vram_wr"), st.vram_wr)
                st.hle_cmds = _parse_int_prefix(kv.get("hle_cmds"), st.hle_cmds)
                st.hle_unimpl = _parse_int_prefix(kv.get("hle_unimpl"), st.hle_unimpl)
                st.vbl = _parse_int_prefix(kv.get("vbl"), st.vbl)
                st.hazards = _parse_int_prefix(kv.get("hazards"), st.hazards)
                st.switches = _parse_int_prefix(kv.get("switches"), st.switches)
            elif line.startswith("hashes"):
                st.profile = kv.get("profile", st.profile)
        return st

    def ft_hazards(self) -> tuple[int, list[str]]:
        out = self.cmd("ft hazards")
        if out.startswith("ERR"):
            return 0, []
        total = 0
        entries: list[str] = []
        for raw_line in out.splitlines():
            line = raw_line.strip()
            if line.startswith("FrameThrower hazards:"):
                m = re.search(r"total=(\d+)", line)
                if m:
                    total = int(m.group(1))
            elif line.startswith("["):
                entries.append(line)
        return total, entries

    def key(self, name: str) -> None:
        resp = self.cmd(f"key {name}")
        if not resp.startswith("OK"):
            raise RuntimeError(f"key {name} failed: {resp}")

    def wait_kbd_idle(self, timeout: float = 2.0) -> None:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            hw = self.hw()
            if int(hw.get("kbd_q", "0")) <= 1:
                return
            time.sleep(0.02)

    def type_text(self, text: str) -> None:
        if "%" in text:
            raise ValueError(f"Refusing to type '%' (maps to '?' in console_hw): {text!r}")
        # debug_ctl strips leading/trailing whitespace on `type`, so send explicit
        # `key space` for spaces and non-space tokens in <=24-char chunks.
        parts = text.split(" ")
        for idx, word in enumerate(parts):
            if idx > 0:
                self.key("space")
                self.wait_kbd_idle()
            for off in range(0, len(word), 24):
                chunk = word[off : off + 24]
                resp = self.cmd(f"type {chunk}")
                if not resp.startswith("OK"):
                    raise RuntimeError(f"type failed: {resp}")
                self.wait_kbd_idle()
                time.sleep(0.02)

    def eval_in_listener(self, form: str, wait_after_select: float = 0.40) -> None:
        self.key("select")
        self.wait_kbd_idle()
        time.sleep(0.15)
        self.type_text("l")
        time.sleep(wait_after_select)
        self.type_text(form)
        self.wait_kbd_idle()
        time.sleep(0.05)
        self.key("return")
        self.wait_kbd_idle()

    def wait_idle(
        self,
        min_wait: float = 0.8,
        max_wait: float = 25.0,
        stable_polls: int = 3,
        poll_interval: float = 0.35,
    ) -> dict[str, str]:
        # Note: in LLE mode ASQ cycles (`cyc`) and `vbl` advance continuously on sync
        # interrupts even while Genera is idle; `(run_light, hle, dirty_seq)` tracks
        # Ivory CPU idleness and completed VRAM updates cleanly in both HLE and LLE.
        time.sleep(min_wait)
        deadline = time.monotonic() + max_wait
        last_sig: Optional[tuple[str, str, str]] = None
        stable = 0
        hw: dict[str, str] = {}
        while time.monotonic() < deadline:
            hw = self.hw()
            run_light = hw.get("run_light", "1")
            hle = hw.get("hle", "0")
            dirty = hw.get("dirty_seq", "0")
            sig = (run_light, hle, dirty)
            if run_light == "0" and sig == last_sig:
                stable += 1
                if stable >= stable_polls:
                    return hw
            else:
                stable = 0
                last_sig = sig
            time.sleep(poll_interval)
        return hw

    def wait_for_boot(self, boot_timeout: float = 180.0, proc: Optional[subprocess.Popen[bytes]] = None) -> FtStatus:
        deadline = time.monotonic() + boot_timeout
        connected = False
        while time.monotonic() < deadline:
            if proc is not None and proc.poll() is not None:
                raise RuntimeError(f"Emulator exited early during boot with code {proc.returncode}")
            try:
                hw = self.hw()
                connected = True
                ft = self.ft_status()
                color_active = hw.get("active") == "true"
                run_light = hw.get("run_light", "1")
                if ft.attached and color_active and run_light == "0" and (ft.cycles > 0 or ft.hle_cmds > 0):
                    # Wait briefly to confirm Genera stays idle at the initial prompt
                    self.wait_idle(min_wait=1.0, max_wait=10.0, stable_polls=3, poll_interval=0.4)
                    return self.ft_status()
            except OSError:
                pass
            time.sleep(0.5 if not connected else 1.0)
        raise TimeoutError(f"Timed out after {boot_timeout:.0f}s waiting for Genera Color + FrameThrower boot")

    def color_dump(self, ppm_path: str, head: int = 0) -> str:
        resp = self.cmd(f"color-dump {head} {ppm_path}")
        if not resp.startswith("OK"):
            raise RuntimeError(f"color-dump failed: {resp}")
        return resp

    def quit(self) -> None:
        try:
            self.cmd("quit", timeout=3.0)
        except OSError:
            pass


@dataclass
class FrameStats:
    width: int
    height: int
    unique_colors: int
    non_bg_pct: float
    bg_rgb: tuple[int, int, int]
    top_colors: list[tuple[tuple[int, int, int], float]]
    luma_min: int
    luma_max: int
    luma_bins: int
    has_red: bool
    has_green: bool
    has_blue: bool
    has_yellow: bool
    has_cyan: bool
    has_magenta: bool
    has_white: bool
    has_black: bool
    row_change_frac: float
    col_change_frac: float


def analyze_ppm(ppm_path: str, exclude_bottom_px: int = 48) -> FrameStats:
    with open(ppm_path, "rb") as f:
        magic = f.readline().strip()
        if magic != b"P6":
            raise ValueError(f"Expected P6 PPM, got {magic!r}")
        dims_line = f.readline().strip()
        while dims_line.startswith(b"#"):
            dims_line = f.readline().strip()
        width, height = map(int, dims_line.split())
        maxval = int(f.readline().strip())
        if maxval != 255:
            raise ValueError(f"Unexpected maxval {maxval}")
        raw = f.read()

    usable_h = max(1, height - exclude_bottom_px)
    # Stride by 2 in X and Y for crisp <100ms analysis on 1280x1024
    stride = 2
    counts: Counter[tuple[int, int, int]] = Counter()
    luma_bins_set: set[int] = set()
    luma_min = 255
    luma_max = 0
    row_has_non_bg = 0
    col_has_non_bg_flags = [False] * ((width + stride - 1) // stride)

    # First pass: sample pixels
    sampled_rows = 0
    for y in range(0, usable_h, stride):
        sampled_rows += 1
        row_off = y * width * 3
        for x in range(0, width, stride):
            idx = row_off + x * 3
            rgb = (raw[idx], raw[idx + 1], raw[idx + 2])
            counts[rgb] += 1

    total = sum(counts.values())
    top = [(rgb, 100.0 * c / total) for rgb, c in counts.most_common(6)]
    bg_rgb = top[0][0]
    non_bg_pct = 100.0 * (total - counts[bg_rgb]) / total

    has_red = has_green = has_blue = False
    has_yellow = has_cyan = has_magenta = False
    has_white = has_black = False

    for (r, g, b), c in counts.items():
        if c < 8:
            continue
        luma = (77 * r + 150 * g + 29 * b) >> 8
        if luma < luma_min:
            luma_min = luma
        if luma > luma_max:
            luma_max = luma
        luma_bins_set.add(luma >> 4)
        if r > 180 and g < 80 and b < 80:
            has_red = True
        if g > 180 and r < 80 and b < 80:
            has_green = True
        if b > 180 and r < 80 and g < 80:
            has_blue = True
        if r > 180 and g > 180 and b < 80:
            has_yellow = True
        if g > 180 and b > 180 and r < 80:
            has_cyan = True
        if r > 180 and b > 180 and g < 80:
            has_magenta = True
        if r > 220 and g > 220 and b > 220:
            has_white = True
        if r < 25 and g < 25 and b < 25:
            has_black = True

    for y in range(0, usable_h, stride):
        row_off = y * width * 3
        r_nonbg = False
        for xi, x in enumerate(range(0, width, stride)):
            idx = row_off + x * 3
            if (raw[idx], raw[idx + 1], raw[idx + 2]) != bg_rgb:
                r_nonbg = True
                col_has_non_bg_flags[xi] = True
        if r_nonbg:
            row_has_non_bg += 1

    return FrameStats(
        width=width,
        height=height,
        unique_colors=len(counts),
        non_bg_pct=non_bg_pct,
        bg_rgb=bg_rgb,
        top_colors=top,
        luma_min=luma_min,
        luma_max=luma_max,
        luma_bins=len(luma_bins_set),
        has_red=has_red,
        has_green=has_green,
        has_blue=has_blue,
        has_yellow=has_yellow,
        has_cyan=has_cyan,
        has_magenta=has_magenta,
        has_white=has_white,
        has_black=has_black,
        row_change_frac=row_has_non_bg / max(1, sampled_rows),
        col_change_frac=sum(col_has_non_bg_flags) / max(1, len(col_has_non_bg_flags)),
    )


def convert_png(ppm_path: str, png_path: str) -> None:
    if shutil.which("ffmpeg"):
        subprocess.run(
            ["ffmpeg", "-y", "-loglevel", "error", "-i", ppm_path, png_path],
            check=False,
        )


@dataclass
class DemoCase:
    name: str
    lisp_call: str
    reset_cmap: bool
    check: Callable[[FrameStats], tuple[bool, str]]
    max_wait: float = 18.0
    animated: bool = False


@dataclass
class DemoResult:
    name: str
    ok: bool
    msg: str
    hle_d: int = 0
    cyc_d: int = 0
    haz_d: int = 0
    skipped: bool = False


def check_primaries_bars(st: FrameStats) -> tuple[bool, str]:
    prim = [st.has_red, st.has_green, st.has_blue, st.has_yellow, st.has_cyan, st.has_magenta]
    ok = sum(prim) >= 5 and st.non_bg_pct >= 50.0 and st.unique_colors >= 7
    msg = (
        f"colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}% "
        f"RGBYCM={''.join(c for c, f in zip('RGBYCM', prim) if f)}"
    )
    return ok, msg


def check_grid(st: FrameStats) -> tuple[bool, str]:
    ok = st.non_bg_pct >= 1.5 and st.row_change_frac >= 0.8 and st.col_change_frac >= 0.8
    msg = (
        f"colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}% "
        f"row_cov={st.row_change_frac:.2f} col_cov={st.col_change_frac:.2f}"
    )
    return ok, msg


def check_gradient(min_colors: int, min_luma_bins: int) -> Callable[[FrameStats], tuple[bool, str]]:
    def _chk(st: FrameStats) -> tuple[bool, str]:
        ok = (
            st.unique_colors >= min_colors
            and st.luma_bins >= min_luma_bins
            and st.non_bg_pct >= 10.0
        )
        msg = (
            f"colors={st.unique_colors} luma=[{st.luma_min}..{st.luma_max}] "
            f"bins={st.luma_bins}/16 non_bg={st.non_bg_pct:.1f}%"
        )
        return ok, msg

    return _chk


def check_rich_color(min_colors: int, min_non_bg: float) -> Callable[[FrameStats], tuple[bool, str]]:
    def _chk(st: FrameStats) -> tuple[bool, str]:
        prim = [st.has_red, st.has_green, st.has_blue]
        ok = st.unique_colors >= min_colors and st.non_bg_pct >= min_non_bg and sum(prim) >= 2
        msg = (
            f"colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}% "
            f"RGB={''.join(c for c, f in zip('RGB', prim) if f)} "
            f"luma=[{st.luma_min}..{st.luma_max}]"
        )
        return ok, msg

    return _chk


def check_sentinel_box(st: FrameStats) -> tuple[bool, str]:
    # 400x400 tv:alu-xor box on 1280x1024 occupies ~12.2% of screen area (vs <1% on clear/fail).
    ok = st.unique_colors >= 2 and st.non_bg_pct >= 5.0
    msg = f"sentinel={'PASS' if ok else 'FAIL'} colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}%"
    return ok, msg


def build_demo_cases() -> list[DemoCase]:
    return [
        DemoCase("01_test_grid", "(ft-go 'color:test-grid t)", True, check_grid),
        DemoCase("02_test_reso", "(ft-go 'color:test-reso t)", True, check_grid),
        DemoCase("03_smpte_color_bars", "(ft-go 'color:smpte-color-bars t)", True, check_primaries_bars),
        DemoCase("04_full_field_color_bars", "(ft-go 'color:full-field-color-bars t)", True, check_primaries_bars),
        DemoCase("05_test_colors_and_gray", "(ft-go 'color:test-colors t)", True, check_rich_color(12, 20.0)),
        DemoCase("06_ten_step_color_wedge", "(ft-go 'color:ten-step-color-wedge t)", True, check_gradient(8, 6)),
        DemoCase("07_reverse_gray_ramps", "(ft-go 'color:reverse-ramps t)", True, check_gradient(12, 8)),
        DemoCase("08_square_color_map", "(ft-go 'color:square-color-map t)", True, check_rich_color(32, 40.0)),
        DemoCase("09_show_color_map", "(ft-go 'color::demo-show-color-map t)", True, check_rich_color(16, 15.0)),
        DemoCase("10_shaded_circles", "(ft-go 'color::demo-color-ball t)", True, check_rich_color(16, 10.0)),
        DemoCase("11_rgb_cube", "(ft-go 'color::demo-rgb-cube t)", True, check_rich_color(16, 10.0)),
        DemoCase("12_hexcone_cube", "(ft-go 'color::demo-hexcone-cube t)", True, check_rich_color(16, 5.0)),
        DemoCase("13_color_mixing", "(ft-go 'color::demo-mix-colors t)", True, check_rich_color(6, 10.0)),
        DemoCase(
            "14_symbolics_logos",
            "(ft-go 'color::demo-logo-hack t)",
            True,
            lambda st: (
                st.unique_colors >= 6 and st.non_bg_pct >= 5.0,
                f"colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}% luma=[{st.luma_min}..{st.luma_max}]",
            ),
            max_wait=25.0,
        ),
    ]


def run_pass(
    ctl: EmuCtl,
    out_dir: str,
    *,
    expected_mode: str = "auto",
    expected_boards: str = "any",
    expect_fpu: bool = False,
    reprobe_fpu: bool = False,
    strict_hazards: bool = False,
    check_interboard: Optional[bool] = None,
    check_sgraphics: bool = False,
    skip_load: bool = False,
    no_standardize_cmap: bool = False,
    only: Optional[str] = None,
) -> tuple[bool, list[DemoResult], FtStatus]:
    os.makedirs(out_dir, exist_ok=True)
    hw0 = ctl.hw()
    ft0 = ctl.ft_status()
    haz0_total, _ = ctl.ft_hazards()

    print(f"[INFO] Connected: {ctl.sock_path or ctl.tcp}")
    print(
        f"[INFO] Initial FT: attached={ft0.attached} boards={ft0.boards} "
        f"policy={ft0.policy} latched={ft0.latched} lle_active={ft0.lle_active} "
        f"strict={ft0.strict} fpu={ft0.fpu_enabled} profile={ft0.profile} "
        f"color_size={hw0.get('size')} bpp={hw0.get('bpp')} "
        f"hle={ft0.hle_cmds} cyc={ft0.cycles} haz={ft0.hazards}"
    )
    for b in ft0.board_details:
        print(
            f"[INFO]   board[{b.slot}]: comp={b.component} state={b.state} latched={b.latched} "
            f"pc={b.pc} cyc={b.cyc} haz={b.haz} fpu={'on' if b.fpu_present else 'off'}"
        )

    results: list[DemoResult] = []

    # Verify FrameThrower configuration invariants against CLI expectations
    cfg_errors: list[str] = []
    if not ft0.attached:
        cfg_errors.append("FrameThrower not attached")
    if expected_mode == "lle":
        if ft0.latched != "lle" or not ft0.lle_active:
            cfg_errors.append(f"expected latched=lle/lle_active=true, got latched={ft0.latched}/lle_active={ft0.lle_active}")
    elif expected_mode == "hle":
        if ft0.latched != "hle":
            cfg_errors.append(f"expected latched=hle, got latched={ft0.latched}")
    if expected_boards in ("1", "4"):
        want_b = int(expected_boards)
        if ft0.boards != want_b:
            cfg_errors.append(f"expected boards={want_b}, got boards={ft0.boards}")
        elif ft0.board_details and len(ft0.board_details) != want_b:
            cfg_errors.append(f"expected {want_b} board entries, got {len(ft0.board_details)}")
    if expect_fpu:
        if not ft0.fpu_enabled:
            cfg_errors.append("expected --framethrower-fpu enabled (fpu=true), got fpu=false")
        elif ft0.board_details and not all(b.fpu_present for b in ft0.board_details):
            cfg_errors.append("not all Photon boards report fpu=on")
    if strict_hazards and not ft0.strict:
        cfg_errors.append("expected --framethrower-strict enabled (strict=true), got strict=false")

    ok_cfg = len(cfg_errors) == 0
    msg_cfg = (
        f"boards={ft0.boards} policy={ft0.policy} latched={ft0.latched} "
        f"fpu={ft0.fpu_enabled} strict={ft0.strict}"
        if ok_cfg
        else "; ".join(cfg_errors)
    )
    print(f"  [{'PASS' if ok_cfg else 'FAIL'}] 00a_ft_config_check: {msg_cfg}")
    results.append(DemoResult("00a_ft_config_check", ok_cfg, msg_cfg))

    # 0. Capture FrameThrower Utilities (Select Y) as currently open
    print("\n=== [00] FrameThrower Utilities (Select Y) ===")
    ft_before = ctl.ft_status()
    ctl.key("select")
    time.sleep(0.20)
    ctl.type_text("y")
    ctl.wait_idle(min_wait=1.0, max_wait=8.0)
    ft_after = ctl.ft_status()
    ppm = os.path.join(out_dir, "00_framethrower_utilities.ppm")
    png = os.path.join(out_dir, "00_framethrower_utilities.png")
    ctl.color_dump(ppm)
    convert_png(ppm, png)
    st = analyze_ppm(ppm)
    hle_d = ft_after.hle_cmds - ft_before.hle_cmds
    cyc_d = ft_after.cycles - ft_before.cycles
    haz_d = ft_after.hazards - ft_before.hazards
    ok_ftu = st.non_bg_pct >= 2.0 and st.unique_colors >= 2
    msg_ftu = (
        f"colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}% bg={st.bg_rgb} "
        f"hle+={hle_d} cyc+={cyc_d}"
    )
    print(f"  [{'PASS' if ok_ftu else 'FAIL'}] 00_framethrower_utilities: {msg_ftu}")
    results.append(DemoResult("00_framethrower_utilities", ok_ftu, msg_ftu, hle_d, cyc_d, haz_d))

    # 1. Load Color-Demo if needed & open/save Color Demo Window
    if not skip_load:
        print("\n=== Ensuring Color-Demo is loaded in Genera ===")
        load_form = (
            "(unless (fboundp 'color:demo-window) "
            "(load \"SYS:COLOR;COLOR-DEMO-SYSDCL.LISP\") "
            "(sct:load-system \"color-demo\" :noconfirm t))"
        )
        ctl.eval_in_listener(load_form)
        ctl.wait_idle(min_wait=1.5, max_wait=90.0, stable_polls=4)

    print("=== Creating Color Demo window and saving/standardizing colormap ===")
    setup_forms = [
        "(defvar *ft-w* nil)",
        "(defvar *ft-orig-cm* nil)",
        "(defvar *ft-cm* nil)",
        "(defvar *ft-err* nil)",
        "(setq *ft-w* (color:demo-window))",
        "(let ((s (send *ft-w* :screen))) (when (send s :color-map) (setq *ft-orig-cm* (send s :make-color-map-image)) (copy-array-contents (send s :color-map-image) *ft-orig-cm*)))",
    ]
    if not no_standardize_cmap:
        setup_forms.append(
            "(send (send *ft-w* :screen) :send-if-handles :standardize-color-map)"
        )
    setup_forms.extend([
        "(let ((s (send *ft-w* :screen))) (when (send s :color-map) (setq *ft-cm* (send s :make-color-map-image)) (copy-array-contents (send s :color-map-image) *ft-cm*)))",
        "(defun ft-run-demo (fn rst) (sleep 0.25) (let ((s (send *ft-w* :screen))) (when (and rst *ft-cm*) (send s :new-color-map *ft-cm*)) (send *ft-w* :select) (send *ft-w* :clear-window) (setq *ft-err* nil) (scl:condition-case (e) (funcall fn *ft-w*) (error (setq *ft-err* e)))))",
        "(defun ft-go (fn rst) (process:process-run-function \"FT-Demo\" #'ft-run-demo fn rst) :go)",
        "(defun ft-run-check (fn) (sleep 0.20) (send *ft-w* :select) (send *ft-w* :clear-window) (setq *ft-err* nil) (let ((ok nil)) (scl:condition-case (e) (setq ok (funcall fn)) (error (setq *ft-err* e ok nil))) (when ok (send *ft-w* :draw-rectangle 400 400 100 100 tv:alu-xor)) ok))",
        "(defun ft-check-go (fn) (process:process-run-function \"FT-Check\" #'ft-run-check fn) :go)",
    ])
    for f in setup_forms:
        ctl.eval_in_listener(f, wait_after_select=0.30)
        ctl.wait_idle(min_wait=0.45, max_wait=10.0, stable_polls=2, poll_interval=0.25)

    # 2. Hardware diagnostics (CHECK-INTERBOARD-BUS, CHECK-FOR-FPU, optional S-Graphics)
    do_interboard = check_interboard if check_interboard is not None else (ft0.boards == 4 and ft0.latched == "lle")
    if do_interboard:
        print("\n=== [00b_check_interboard_bus] Genera CHECK-INTERBOARD-BUS ===")
        ft_b = ctl.ft_status()
        ib_form = (
            "(ft-check-go #'(lambda () "
            "(let ((fb (ft:get-framebuffer))) "
            "(and fb (zerop (length (with-output-to-string (ft::*diagnostic-stream*) "
            "(ft::check-interboard-bus fb))))))))"
        )
        ctl.eval_in_listener(ib_form, wait_after_select=0.30)
        ctl.wait_idle(min_wait=1.2, max_wait=30.0, stable_polls=3, poll_interval=0.30)
        ft_a = ctl.ft_status()
        ppm = os.path.join(out_dir, "00b_check_interboard_bus.ppm")
        png = os.path.join(out_dir, "00b_check_interboard_bus.png")
        ctl.color_dump(ppm)
        convert_png(ppm, png)
        st = analyze_ppm(ppm)
        ok_ib, msg_ib = check_sentinel_box(st)
        if ft_a.latched == "lle" and ft_a.boards == 4 and ft_a.board_details:
            all_active = all(b.cyc > 0 for b in ft_a.board_details)
            if not all_active:
                ok_ib = False
                msg_ib += " (inactive board in 4B LLE)"
        hle_d = ft_a.hle_cmds - ft_b.hle_cmds
        cyc_d = ft_a.cycles - ft_b.cycles
        haz_d = ft_a.hazards - ft_b.hazards
        print(f"  [{'PASS' if ok_ib else 'FAIL'}] 00b_check_interboard_bus: {msg_ib} (hle+={hle_d} cyc+={cyc_d})")
        results.append(DemoResult("00b_check_interboard_bus", ok_ib, msg_ib, hle_d, cyc_d, haz_d))

    if expect_fpu:
        print("\n=== [00c_check_for_fpu] Genera FPU-AVAILABLE / CHECK-FOR-FPU ===")
        ft_b = ctl.ft_status()
        if reprobe_fpu:
            # Destructively re-runs the 7-word Scratchpad probe on every Photon board
            # (only use if testing standalone probe before reloading Fpu-Routine).
            fpu_form = (
                "(ft-check-go #'(lambda () "
                "(let ((fb (ft:get-framebuffer))) "
                "(and fb (every #'(lambda (p) (eq (ft::check-for-fpu p) t)) (ft::photons fb))))))"
            )
        else:
            # Non-destructive check of boot-time CHECK-FOR-FPU results across all boards.
            fpu_form = (
                "(ft-check-go #'(lambda () "
                "(let ((fb (ft:get-framebuffer))) "
                "(and fb (ft::fpu-available fb) "
                "(= (length (ft::available-fpus fb)) (ft::number-of-photons fb))))))"
            )
        ctl.eval_in_listener(fpu_form, wait_after_select=0.30)
        ctl.wait_idle(min_wait=1.0, max_wait=20.0, stable_polls=2, poll_interval=0.25)
        ft_a = ctl.ft_status()
        ppm = os.path.join(out_dir, "00c_check_for_fpu.ppm")
        png = os.path.join(out_dir, "00c_check_for_fpu.png")
        ctl.color_dump(ppm)
        convert_png(ppm, png)
        st = analyze_ppm(ppm)
        ok_fpu, msg_fpu = check_sentinel_box(st)
        hle_d = ft_a.hle_cmds - ft_b.hle_cmds
        cyc_d = ft_a.cycles - ft_b.cycles
        haz_d = ft_a.hazards - ft_b.hazards
        print(f"  [{'PASS' if ok_fpu else 'FAIL'}] 00c_check_for_fpu: {msg_fpu} (hle+={hle_d} cyc+={cyc_d})")
        results.append(DemoResult("00c_check_for_fpu", ok_fpu, msg_fpu, hle_d, cyc_d, haz_d))

    if check_sgraphics:
        print("\n=== [00d_sgraphics_probe] S-Graphics availability & FrameThrower probe ===")
        ft_b = ctl.ft_status()
        sg_form = (
            "(ft-check-go #'(lambda () "
            "(or (find-package :s-graphics) (find-package :s-paint) (find-package :s-geometry))))"
        )
        ctl.eval_in_listener(sg_form, wait_after_select=0.30)
        ctl.wait_idle(min_wait=0.8, max_wait=12.0, stable_polls=2, poll_interval=0.25)
        ft_a = ctl.ft_status()
        ppm = os.path.join(out_dir, "00d_sgraphics_probe.ppm")
        png = os.path.join(out_dir, "00d_sgraphics_probe.png")
        ctl.color_dump(ppm)
        convert_png(ppm, png)
        st = analyze_ppm(ppm)
        has_sg, msg_sg = check_sentinel_box(st)
        hle_d = ft_a.hle_cmds - ft_b.hle_cmds
        cyc_d = ft_a.cycles - ft_b.cycles
        haz_d = ft_a.hazards - ft_b.hazards
        if has_sg:
            print(f"  [PASS] 00d_sgraphics_probe: S-Graphics loaded ({msg_sg})")
            results.append(DemoResult("00d_sgraphics_probe", True, f"S-Graphics loaded ({msg_sg})", hle_d, cyc_d, haz_d))
        else:
            print("  [SKIP] 00d_sgraphics_probe: S-Graphics packages not loaded in this world")
            results.append(DemoResult("00d_sgraphics_probe", True, "S-Graphics not installed in world", hle_d, cyc_d, haz_d, skipped=True))

    # 3. Color-Demo 14-case visual suite
    demos = build_demo_cases()
    only_terms = [t.strip() for t in only.split(",") if t.strip()] if only else []
    if only_terms:
        demos = [d for d in demos if any(t in d.name for t in only_terms)]

    demo_cyc_total = 0
    demo_hle_total = 0
    for d in demos:
        print(f"\n=== [{d.name}] ===")
        ft_b = ctl.ft_status()
        ctl.eval_in_listener(d.lisp_call, wait_after_select=0.30)
        ctl.wait_idle(min_wait=1.0, max_wait=d.max_wait, stable_polls=2, poll_interval=0.25)
        ft_a = ctl.ft_status()
        ppm = os.path.join(out_dir, f"{d.name}.ppm")
        png = os.path.join(out_dir, f"{d.name}.png")
        ctl.color_dump(ppm)
        convert_png(ppm, png)
        st = analyze_ppm(ppm)
        hle_d = ft_a.hle_cmds - ft_b.hle_cmds
        cyc_d = ft_a.cycles - ft_b.cycles
        haz_d = ft_a.hazards - ft_b.hazards
        demo_cyc_total += cyc_d
        demo_hle_total += hle_d
        ok, msg = d.check(st)
        print(f"  [{'PASS' if ok else 'FAIL'}] {d.name}: {msg} (hle+={hle_d} cyc+={cyc_d} haz+={haz_d})")
        print(f"         top RGBs: {[(rgb, round(p, 1)) for rgb, p in st.top_colors[:4]]}")
        results.append(DemoResult(d.name, ok, msg, hle_d, cyc_d, haz_d))

    # Restore original color map and return to Listener
    ctl.eval_in_listener("(when *ft-orig-cm* (send (send *ft-w* :screen) :new-color-map *ft-orig-cm*))")
    ctl.wait_idle(min_wait=0.5, max_wait=5.0, stable_polls=2, poll_interval=0.25)

    # 4. End-of-pass LLE activity & strict-hazard verification
    ft_end = ctl.ft_status()
    haz_end_total, haz_entries = ctl.ft_hazards()
    haz_delta = haz_end_total - haz0_total

    if expected_mode == "lle" and demos:
        lle_ok = demo_cyc_total > 0 and demo_hle_total == 0
        lle_msg = f"demo_cyc+={demo_cyc_total} demo_hle+={demo_hle_total} latched={ft_end.latched}"
        print(f"\n  [{'PASS' if lle_ok else 'FAIL'}] 98_lle_execution_check: {lle_msg}")
        results.append(DemoResult("98_lle_execution_check", lle_ok, lle_msg, demo_hle_total, demo_cyc_total, haz_delta))

    if strict_hazards or haz_delta > 0:
        haz_ok = (haz_delta == 0) if strict_hazards else True
        haz_msg = f"hazards_total={haz_end_total} hazards_delta={haz_delta} strict={ft_end.strict}"
        print(f"  [{'PASS' if haz_ok else 'FAIL'}] 99_strict_hazards: {haz_msg}")
        for entry in haz_entries[:16]:
            print(f"         {entry}")
        results.append(DemoResult("99_strict_hazards", haz_ok, haz_msg, 0, 0, haz_delta))

    print("\n================ SUMMARY ================")
    passed = sum(1 for r in results if r.ok and not r.skipped)
    skipped = sum(1 for r in results if r.skipped)
    failed = sum(1 for r in results if not r.ok)
    for r in results:
        tag = "SKIP" if r.skipped else ("PASS" if r.ok else "FAIL")
        print(f"  {tag:4s}  {r.name:26s}  hle+={r.hle_d:6d}  cyc+={r.cyc_d:10d}  haz+={r.haz_d:4d}  {r.msg}")
    print(
        f"Total: {passed} passed, {failed} failed, {skipped} skipped "
        f"(mode={ft_end.latched}, boards={ft_end.boards}, fpu={ft_end.fpu_enabled}). "
        f"Screenshots in {out_dir}"
    )
    return failed == 0, results, ft_end


def parse_mode_spec(spec: str, default_fpu: bool) -> tuple[str, str, bool]:
    """Parse mode token such as 'auto', 'lle', 'hle', or 'lle+fpu' -> (tag, cli_mode, fpu)."""
    tok = spec.strip().lower()
    if tok in ("auto", "hle", "lle"):
        return tok, tok, default_fpu
    if tok == "lle+fpu":
        return "lle_fpu", "lle", True
    if tok == "auto+fpu":
        return "auto_fpu", "auto", True
    raise SystemExit(f"ERROR: invalid mode spec '{spec}' (expected auto, hle, lle, auto+fpu, or lle+fpu)")


def run_managed_modes(args: argparse.Namespace) -> int:
    if args.modes:
        specs = [s.strip() for s in args.modes.split(",") if s.strip()]
    else:
        specs = ["auto", "lle"]

    extra_args = shlex.split(args.emu_args) if args.emu_args else []
    matrix_summary: list[tuple[str, bool, str]] = []
    all_ok = True

    for spec in specs:
        tag, cli_mode, use_fpu = parse_mode_spec(spec, args.framethrower_fpu)
        sock_path = f"/tmp/ivory-ft-demo-{os.getpid()}-{tag}.sock"
        if os.path.exists(sock_path):
            os.unlink(sock_path)
        pass_out = os.path.join(args.out_dir, tag)
        cmd = [
            args.emulator,
            *extra_args,
            "--debug-sock",
            sock_path,
            "--framethrower-mode",
            cli_mode,
        ]
        if args.framethrower_boards in ("1", "4"):
            cmd.extend(["--framethrower-boards", args.framethrower_boards])
        if use_fpu:
            cmd.append("--framethrower-fpu")
        if args.framethrower_strict:
            cmd.append("--framethrower-strict")

        print(f"\n============================================================")
        print(f"[MATRIX] Launching pass '{spec}': {' '.join(cmd)}")
        print(f"============================================================")
        proc = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        ctl = EmuCtl(sock_path=sock_path)
        try:
            ctl.wait_for_boot(boot_timeout=args.boot_timeout, proc=proc)
            ok, results, ft_end = run_pass(
                ctl,
                pass_out,
                expected_mode=cli_mode,
                expected_boards=args.framethrower_boards,
                expect_fpu=use_fpu,
                reprobe_fpu=args.reprobe_fpu,
                strict_hazards=args.framethrower_strict,
                check_interboard=args.check_interboard,
                check_sgraphics=args.check_sgraphics,
                skip_load=args.skip_load,
                no_standardize_cmap=args.no_standardize_cmap,
                only=args.only,
            )
            passed = sum(1 for r in results if r.ok and not r.skipped)
            failed = sum(1 for r in results if not r.ok)
            matrix_summary.append(
                (spec, ok, f"pass={passed} fail={failed} latched={ft_end.latched} boards={ft_end.boards} fpu={ft_end.fpu_enabled}")
            )
            if not ok:
                all_ok = False
        except Exception as exc:
            all_ok = False
            matrix_summary.append((spec, False, f"ERROR: {exc}"))
            print(f"[MATRIX] Pass '{spec}' failed with exception: {exc}", file=sys.stderr)
        finally:
            ctl.quit()
            try:
                proc.wait(timeout=5.0)
            except subprocess.TimeoutExpired:
                proc.terminate()
                try:
                    proc.wait(timeout=3.0)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait(timeout=2.0)
            if os.path.exists(sock_path):
                try:
                    os.unlink(sock_path)
                except OSError:
                    pass

    print("\n================ MULTI-MODE MATRIX SUMMARY ================")
    for spec, ok, detail in matrix_summary:
        print(f"  {'PASS' if ok else 'FAIL'}  {spec:12s}  {detail}")
    return 0 if all_ok else 1


def main() -> int:
    ap = argparse.ArgumentParser(
        description="Puppet FrameThrower & Color-Demo visual + LLE/FPU verification"
    )
    ap.add_argument("--sock", help="AF_UNIX debug socket path (attach mode)")
    ap.add_argument("--tcp", help="TCP debug host:port (attach mode)")
    ap.add_argument("--out-dir", default="/tmp/ft-color-demo-report", help="Screenshot output directory")
    ap.add_argument("--skip-load", action="store_true", help="Assume Color-Demo is already loaded")
    ap.add_argument(
        "--no-standardize-cmap",
        action="store_true",
        help="Do not call :standardize-color-map before running standard-colormap demos",
    )
    ap.add_argument(
        "--only",
        help="Comma-separated substring filter of demo names to run (e.g. 'reverse_gray,show_color')",
    )
    ap.add_argument(
        "--framethrower-mode",
        choices=("auto", "hle", "lle"),
        default="auto",
        help="Expected FrameThrower execution mode (default: auto)",
    )
    ap.add_argument(
        "--framethrower-boards",
        choices=("any", "1", "4"),
        default="any",
        help="Expected FrameThrower Photon board topology (default: any)",
    )
    ap.add_argument(
        "--framethrower-fpu",
        action="store_true",
        help="Expect optional Phase 2 TI TMS34082 FPU enabled and verify Genera FPU detection",
    )
    ap.add_argument(
        "--reprobe-fpu",
        action="store_true",
        help="Destructively re-run CHECK-FOR-FPU (overwrites Scratchpad[0..6]) instead of reading boot-time FPU-AVAILABLE",
    )
    ap.add_argument(
        "--framethrower-strict",
        action="store_true",
        help="Require --framethrower-strict active and fail if any new hardware hazards are recorded",
    )
    ib_grp = ap.add_mutually_exclusive_group()
    ib_grp.add_argument(
        "--check-interboard",
        dest="check_interboard",
        action="store_true",
        default=None,
        help="Run Genera CHECK-INTERBOARD-BUS diagnostic (auto-enabled on 4-board LLE)",
    )
    ib_grp.add_argument(
        "--no-check-interboard",
        dest="check_interboard",
        action="store_false",
        help="Skip Genera CHECK-INTERBOARD-BUS diagnostic even on 4-board LLE",
    )
    ap.add_argument(
        "--check-sgraphics",
        action="store_true",
        help="Check S-Graphics availability on the booted Genera world",
    )
    ap.add_argument(
        "--emulator",
        help="Optional path to ivory-xl1200 binary to launch managed multi-mode passes (e.g. emu/ivory-xl1200)",
    )
    ap.add_argument(
        "--emu-args",
        default="",
        help="Additional arguments passed to --emulator (e.g. '--headless --color framethrower --rom ... --disk ...')",
    )
    ap.add_argument(
        "--modes",
        help="Comma-separated mode specs for --emulator matrix (default: auto,lle; supports auto,hle,lle,auto+fpu,lle+fpu)",
    )
    ap.add_argument(
        "--boot-timeout",
        type=float,
        default=180.0,
        help="Seconds to wait for Genera Color + FrameThrower boot in --emulator mode (default: 180)",
    )
    args = ap.parse_args()

    if args.emulator:
        return run_managed_modes(args)

    ctl = EmuCtl(sock_path=args.sock, tcp=args.tcp)
    ok, _, _ = run_pass(
        ctl,
        args.out_dir,
        expected_mode=args.framethrower_mode,
        expected_boards=args.framethrower_boards,
        expect_fpu=args.framethrower_fpu,
        reprobe_fpu=args.reprobe_fpu,
        strict_hazards=args.framethrower_strict,
        check_interboard=args.check_interboard,
        check_sgraphics=args.check_sgraphics,
        skip_load=args.skip_load,
        no_standardize_cmap=args.no_standardize_cmap,
        only=args.only,
    )
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

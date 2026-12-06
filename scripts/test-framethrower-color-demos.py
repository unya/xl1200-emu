#!/usr/bin/env python3
"""
Puppet test suite for Genera Color-Demo & FrameThrower Utilities on a live XL1200 emulator.

Connects to an active ivory-xl1200 instance via AF_UNIX socket (or TCP),
ensures Color-Demo is loaded, runs a curated matrix of color test patterns and
2D/3D color demos on the FrameThrower display, dumps every rendered frame via
`color-dump`, converts to PNG (if ffmpeg is present), and checks quantitative
color/geometry invariants to pinpoint rendering bugs.
"""

from __future__ import annotations

import argparse
import glob
import os
import re
import shutil
import socket
import subprocess
import sys
import time
from collections import Counter
from dataclasses import dataclass
from typing import Callable, Optional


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

    def color_dump(self, ppm_path: str, head: int = 0) -> str:
        resp = self.cmd(f"color-dump {head} {ppm_path}")
        if not resp.startswith("OK"):
            raise RuntimeError(f"color-dump failed: {resp}")
        return resp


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


def main() -> int:
    ap = argparse.ArgumentParser(description="Puppet FrameThrower & Color-Demo visual verification")
    ap.add_argument("--sock", help="AF_UNIX debug socket path")
    ap.add_argument("--tcp", help="TCP debug host:port")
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
    args = ap.parse_args()

    os.makedirs(args.out_dir, exist_ok=True)
    ctl = EmuCtl(sock_path=args.sock, tcp=args.tcp)

    hw0 = ctl.hw()
    print(f"[INFO] Connected: {ctl.sock_path or ctl.tcp}")
    print(f"[INFO] Initial FT: color_size={hw0.get('size')} bpp={hw0.get('bpp')} hle={hw0.get('hle')}")

    results: list[tuple[str, bool, str, int]] = []

    # 0. Capture FrameThrower Utilities (Select Y) as currently open
    print("\n=== [00] FrameThrower Utilities (Select Y) ===")
    hle_before = int(ctl.hw().get("hle", "0"))
    ctl.key("select")
    time.sleep(0.20)
    ctl.type_text("y")
    hw = ctl.wait_idle(min_wait=1.0, max_wait=8.0)
    ppm = os.path.join(args.out_dir, "00_framethrower_utilities.ppm")
    png = os.path.join(args.out_dir, "00_framethrower_utilities.png")
    ctl.color_dump(ppm)
    convert_png(ppm, png)
    st = analyze_ppm(ppm)
    hle_d = int(hw.get("hle", "0")) - hle_before
    ok_ftu = st.non_bg_pct >= 2.0 and st.unique_colors >= 2
    msg_ftu = f"colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}% bg={st.bg_rgb} hle+={hle_d}"
    print(f"  [{'PASS' if ok_ftu else 'FAIL'}] 00_framethrower_utilities: {msg_ftu}")
    results.append(("00_framethrower_utilities", ok_ftu, msg_ftu, hle_d))

    # 1. Load Color-Demo if needed & open/save Color Demo Window
    if not args.skip_load:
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
    if not args.no_standardize_cmap:
        setup_forms.append(
            "(send (send *ft-w* :screen) :send-if-handles :standardize-color-map)"
        )
    setup_forms.extend([
        "(let ((s (send *ft-w* :screen))) (when (send s :color-map) (setq *ft-cm* (send s :make-color-map-image)) (copy-array-contents (send s :color-map-image) *ft-cm*)))",
        "(defun ft-run-demo (fn rst) (sleep 0.25) (let ((s (send *ft-w* :screen))) (when (and rst *ft-cm*) (send s :new-color-map *ft-cm*)) (send *ft-w* :select) (send *ft-w* :clear-window) (setq *ft-err* nil) (scl:condition-case (e) (funcall fn *ft-w*) (error (setq *ft-err* e)))))",
        "(defun ft-go (fn rst) (process:process-run-function \"FT-Demo\" #'ft-run-demo fn rst) :go)",
    ])
    for f in setup_forms:
        ctl.eval_in_listener(f, wait_after_select=0.30)
        ctl.wait_idle(min_wait=0.45, max_wait=10.0, stable_polls=2, poll_interval=0.25)

    demos = [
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

    only_terms = [t.strip() for t in args.only.split(",") if t.strip()] if args.only else []
    if only_terms:
        demos = [d for d in demos if any(t in d.name for t in only_terms)]

    for d in demos:
        print(f"\n=== [{d.name}] ===")
        hle_before = int(ctl.hw().get("hle", "0"))
        ctl.eval_in_listener(d.lisp_call, wait_after_select=0.30)
        hw = ctl.wait_idle(min_wait=1.0, max_wait=d.max_wait, stable_polls=2, poll_interval=0.25)
        ppm = os.path.join(args.out_dir, f"{d.name}.ppm")
        png = os.path.join(args.out_dir, f"{d.name}.png")
        ctl.color_dump(ppm)
        convert_png(ppm, png)
        st = analyze_ppm(ppm)
        hle_d = int(hw.get("hle", "0")) - hle_before
        ok, msg = d.check(st)
        print(f"  [{'PASS' if ok else 'FAIL'}] {d.name}: {msg} (hle+={hle_d})")
        print(f"         top RGBs: {[(rgb, round(p, 1)) for rgb, p in st.top_colors[:4]]}")
        results.append((d.name, ok, msg, hle_d))

    # Restore original color map and return to Listener
    ctl.eval_in_listener("(when *ft-orig-cm* (send (send *ft-w* :screen) :new-color-map *ft-orig-cm*))")
    ctl.wait_idle(min_wait=0.5, max_wait=5.0, stable_polls=2, poll_interval=0.25)

    print("\n================ SUMMARY ================")
    passed = sum(1 for _, ok, _, _ in results if ok)
    for name, ok, msg, hle_d in results:
        print(f"  {'PASS' if ok else 'FAIL'}  {name:26s}  hle+={hle_d:6d}  {msg}")
    print(f"Total: {passed}/{len(results)} passed. Screenshots in {args.out_dir}")
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())

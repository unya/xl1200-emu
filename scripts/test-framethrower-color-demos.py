#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
Compact FrameThrower live Genera color demo verification runner built on
scripts/xl1200-test-eval.sh (fast snapshot resume + DUSCC Serial Ch.B eval +
PPM frame assertions).
"""

import argparse
import os
import subprocess
import sys
from dataclasses import dataclass
from typing import Callable, List, Tuple


@dataclass
class FrameStats:
    width: int
    height: int
    unique_colors: int
    non_bg_pct: float
    luma_min: int
    luma_max: int
    luma_bins: int
    has_r: bool
    has_g: bool
    has_b: bool


def analyze_ppm(path: str, exclude_bottom_px: int = 48) -> FrameStats:
    with open(path, "rb") as f:
        magic = f.readline().strip()
        if magic != b"P6":
            raise ValueError(f"Expected P6 PPM, got {magic!r}")
        line = f.readline().strip()
        while line.startswith(b"#") or not line:
            line = f.readline().strip()
        w, h = map(int, line.split())
        _maxval = int(f.readline().strip())
        data = f.read()

    eff_h = max(1, h - exclude_bottom_px)
    bg = (data[0], data[1], data[2]) if len(data) >= 3 else (0, 0, 0)
    colors = set()
    bins = set()
    non_bg = 0
    lmin, lmax = 255, 0
    has_r = has_g = has_b = False
    stride = 4  # fast stride sampling
    sampled = 0
    for y in range(0, eff_h, stride):
        row_off = y * w * 3
        for x in range(0, w, stride):
            idx = row_off + x * 3
            if idx + 2 >= len(data):
                break
            r, g, b = data[idx], data[idx + 1], data[idx + 2]
            sampled += 1
            colors.add((r, g, b))
            if (r, g, b) != bg:
                non_bg += 1
            luma = (77 * r + 150 * g + 29 * b) >> 8
            bins.add(luma >> 4)
            if luma < lmin:
                lmin = luma
            if luma > lmax:
                lmax = luma
            if r > 180 and g < 80 and b < 80:
                has_r = True
            if g > 180 and r < 80 and b < 80:
                has_g = True
            if b > 180 and r < 80 and g < 80:
                has_b = True
    pct = (100.0 * non_bg / sampled) if sampled else 0.0
    return FrameStats(w, h, len(colors), pct, lmin, lmax, len(bins), has_r, has_g, has_b)


def check_grid(st: FrameStats) -> Tuple[bool, str]:
    ok = st.unique_colors >= 2 and 1.0 <= st.non_bg_pct <= 98.0
    return ok, f"colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}%"


def check_bars(st: FrameStats) -> Tuple[bool, str]:
    ok = st.has_r and st.has_g and st.has_b and st.unique_colors >= 6
    return ok, f"RGB=({st.has_r},{st.has_g},{st.has_b}) colors={st.unique_colors}"


def check_gradient(min_colors: int, min_bins: int) -> Callable[[FrameStats], Tuple[bool, str]]:
    def _chk(st: FrameStats) -> Tuple[bool, str]:
        ok = st.unique_colors >= min_colors and st.luma_bins >= min_bins
        return ok, f"colors={st.unique_colors} luma_bins={st.luma_bins}"
    return _chk


def check_rich(min_colors: int, min_non_bg: float) -> Callable[[FrameStats], Tuple[bool, str]]:
    def _chk(st: FrameStats) -> Tuple[bool, str]:
        ok = st.unique_colors >= min_colors and st.non_bg_pct >= min_non_bg
        return ok, f"colors={st.unique_colors} non_bg={st.non_bg_pct:.1f}%"
    return _chk


DEMOS: List[Tuple[str, str, Callable[[FrameStats], Tuple[bool, str]]]] = [
    ("01_test_grid", "(color:test-grid t)", check_grid),
    ("02_test_reso", "(color:test-reso t)", check_grid),
    ("03_smpte_color_bars", "(color:smpte-color-bars t)", check_bars),
    ("04_full_field_color_bars", "(color:full-field-color-bars t)", check_bars),
    ("05_test_colors_and_gray", "(color:test-colors t)", check_rich(12, 20.0)),
    ("06_ten_step_color_wedge", "(color:ten-step-color-wedge t)", check_gradient(8, 6)),
    ("07_reverse_gray_ramps", "(color:reverse-ramps t)", check_gradient(12, 8)),
    ("08_square_color_map", "(color:square-color-map t)", check_rich(32, 40.0)),
    ("09_show_color_map", "(color::demo-show-color-map t)", check_rich(16, 15.0)),
    ("10_shaded_circles", "(color::demo-color-ball t)", check_rich(16, 10.0)),
    ("11_rgb_cube", "(color::demo-rgb-cube t)", check_rich(16, 10.0)),
    ("12_hexcone_cube", "(color::demo-hexcone-cube t)", check_rich(16, 5.0)),
    ("13_color_mixing", "(color::demo-mix-colors t)", check_rich(6, 10.0)),
    ("14_symbolics_logos", "(color::demo-logo-hack t)", check_rich(6, 5.0)),
]


def main() -> int:
    ap = argparse.ArgumentParser(description="Run Genera FrameThrower color demo checks via xl1200-test-eval.sh")
    ap.add_argument("--profile", default="genera83", help="xl1200-test-eval.sh profile (default: genera83)")
    ap.add_argument("--snap", default="/tmp/xl1200-snaps/ft-color-demos.snap", help="Snapshot cache path")
    ap.add_argument("--out-dir", default="/tmp/ft-color-demos", help="Output directory for PPM dumps")
    ap.add_argument("--only", default="", help="Substring filter for demo case names")
    ap.add_argument("--fpu", action="store_true", help="Enable TI TMS34082 FPU (--framethrower-fpu)")
    args = ap.parse_args()

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    eval_sh = os.path.join(repo_root, "scripts", "xl1200-test-eval.sh")
    os.makedirs(args.out_dir, exist_ok=True)

    extra_emu = ["--framethrower-fpu"] if args.fpu else []
    selected = [d for d in DEMOS if not args.only or args.only in d[0]]
    if not selected:
        print(f"No demos match --only={args.only!r}", file=sys.stderr)
        return 2

    failures = 0
    for name, form, checker in selected:
        ppm = os.path.join(args.out_dir, f"{name}.ppm")
        cmd = [
            eval_sh,
            "--profile", args.profile,
            "--snap", args.snap,
            "--ft-lle",
            "--eval", f"(progn {form} :ok)",
            "--color-dump", ppm,
        ]
        if extra_emu:
            cmd += ["--"] + extra_emu
        proc = subprocess.run(cmd, capture_output=True, text=True)
        if proc.returncode != 0 or not os.path.isfile(ppm):
            print(f"FAIL [{name}]: eval rc={proc.returncode}\n{proc.stderr.strip()}")
            failures += 1
            continue
        st = analyze_ppm(ppm)
        ok, detail = checker(st)
        print(f"{'PASS' if ok else 'FAIL'} [{name}]: {detail}")
        if not ok:
            failures += 1

    print(f"Summary: {len(selected) - failures}/{len(selected)} passed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

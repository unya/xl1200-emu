#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# scripts/xl1200-test-eval.sh — Fast, deterministic Genera boot, snapshot-preload,
#                               and Serial Ch.B Lisp evaluation wrapper.
#
# Usage examples:
#   # 1. Preload Genera 8.1.1 animation world into a reusable snapshot (once):
#   scripts/xl1200-test-eval.sh --profile anim811 --snap /tmp/xl1200-snaps/anim811.snap
#
#   # 2. Evaluate any Lisp expression in ~1-2s against the cached snapshot:
#   scripts/xl1200-test-eval.sh --profile anim811 --snap /tmp/xl1200-snaps/anim811.snap \
#     --eval '(ft:probe-for-photon-system)' --ctl 'ft status' --color-dump /tmp/ft.ppm
#
#   # 3. Force-rebuild the snapshot or test cold-start probing (--snap-stage fep):
#   scripts/xl1200-test-eval.sh --profile anim811 --snap /tmp/xl1200-snaps/anim811-fep.snap \
#     --snap-stage fep --eval '(ft:probe-for-photon-system)'

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EMU_BIN="${EMU_BIN:-$ROOT_DIR/emu/build/ivory-xl1200}"
ROM_PATH="${ROM_PATH:-$ROOT_DIR/prom/build/custom-rom.dump}"

PROFILE="genera83"
DISK_PATH=""
RAM_MW=""
WORLD=""
SNAP_PATH=""
SNAP_STAGE="listener"
REBUILD_SNAP=0
EVAL_FORM=""
EVAL_FILE=""
TIMEOUT_M="400"
CTL_CMDS=""
EXTRA_ARGS=()

usage() {
    cat <<'EOF'
Usage: scripts/xl1200-test-eval.sh [options] [-- <extra ivory-xl1200 flags...>]

Profiles (--profile):
  genera83   Genera 8.3 (emu/disks/xl1200_clean_fep0.raw, 16 MW, Boot)
  anim811    Genera 8.1.1 S-Graphics (emu/disks/xl1200_macivory_fep0.raw, 16 MW, animation-mac-6-2.ilod.1)

Options:
  --profile <name>       Select built-in world profile (default: genera83)
  --disk <path>          Override FEPFS disk image (mounted via --disk-overlay)
  --rom <path>           Override Boot PROM image (default: prom/build/custom-rom.dump)
  --ram-mw <N>           Override RAM size in MW
  --world <name>         Override Load World filename (empty => Boot)
  --snap <path>          Cache/reuse snapshot at <path> (auto-creates if missing)
  --snap-stage <stage>   Snapshot stage: listener (default, ~1s resume) or fep (before Start)
  --rebuild-snap         Force fresh cold boot and overwrite --snap
  --eval '<lisp>'        Lisp form to evaluate over Serial Ch.B
  --eval-file <path>     File containing Lisp form to evaluate over Serial Ch.B
  --ctl '<cmd>'          Run debug_ctl command after eval (repeatable)
  --color-dump <path>    Shorthand for --ctl "color-dump 0 <path>"
  --timeout-m <N>        Eval budget in millions of instructions (default: 400)
  --ft-lle               Shorthand: --color framethrower --framethrower-boards 4 --framethrower-mode lle
  --ft-avp <spec>        Shorthand: --framethrower-avp <spec> --framethrower-video-in bars
  -h, --help             Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --profile)      PROFILE="$2"; shift 2 ;;
        --disk)         DISK_PATH="$2"; shift 2 ;;
        --rom)          ROM_PATH="$2"; shift 2 ;;
        --ram-mw)       RAM_MW="$2"; shift 2 ;;
        --world)        WORLD="$2"; shift 2 ;;
        --snap)         SNAP_PATH="$2"; shift 2 ;;
        --snap-stage)   SNAP_STAGE="$2"; shift 2 ;;
        --rebuild-snap) REBUILD_SNAP=1; shift ;;
        --eval)         EVAL_FORM="$2"; shift 2 ;;
        --eval-file)    EVAL_FILE="$2"; shift 2 ;;
        --ctl)          CTL_CMDS+="${2}"$'\n'; shift 2 ;;
        --color-dump)   CTL_CMDS+="color-dump 0 ${2}"$'\n'; shift 2 ;;
        --timeout-m)    TIMEOUT_M="$2"; shift 2 ;;
        --ft-lle)       EXTRA_ARGS+=(--color framethrower --framethrower-boards 4 --framethrower-mode lle); shift ;;
        --ft-avp)       EXTRA_ARGS+=(--framethrower-avp "$2" --framethrower-video-in bars); shift 2 ;;
        --)             shift; EXTRA_ARGS+=("$@"); break ;;
        -h|--help)      usage; exit 0 ;;
        *)              echo "error: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

case "$PROFILE" in
    genera83)
        : "${DISK_PATH:=$ROOT_DIR/emu/disks/xl1200_clean_fep0.raw}"
        : "${RAM_MW:=16}"
        ;;
    anim811)
        : "${DISK_PATH:=$ROOT_DIR/emu/disks/xl1200_macivory_fep0.raw}"
        : "${RAM_MW:=16}"
        : "${WORLD:=animation-mac-6-2.ilod.1}"
        ;;
    *)
        echo "error: unknown profile '$PROFILE' (expected genera83 or anim811)" >&2
        exit 2
        ;;
esac

if [[ ! -x "$EMU_BIN" ]]; then
    echo "error: emulator binary not found at '$EMU_BIN' (run: make emu)" >&2
    exit 1
fi
if [[ ! -f "$ROM_PATH" ]]; then
    echo "error: Boot PROM not found at '$ROM_PATH' (run: make prom)" >&2
    exit 1
fi
if [[ ! -f "$DISK_PATH" ]]; then
    echo "error: disk image not found at '$DISK_PATH'" >&2
    exit 1
fi

FROM_SNAP=0
SAVE_SNAP=""
LOAD_ARGS=()

if [[ -n "$SNAP_PATH" ]]; then
    mkdir -p "$(dirname "$SNAP_PATH")"
    if [[ -f "$SNAP_PATH" && "$REBUILD_SNAP" -eq 0 ]]; then
        FROM_SNAP=1
        LOAD_ARGS=(--load "$SNAP_PATH")
    else
        SAVE_SNAP="$SNAP_PATH"
    fi
fi

export XL_FROM_SNAP="$FROM_SNAP"
export XL_SNAP_STAGE="$SNAP_STAGE"
export XL_WORLD="$WORLD"
export XL_SAVE_SNAP="$SAVE_SNAP"
export XL_EVAL="$EVAL_FORM"
export XL_EVAL_FILE="$EVAL_FILE"
export XL_CTL_CMDS="$CTL_CMDS"
export XL_TIMEOUT_M="$TIMEOUT_M"

exec "$EMU_BIN" \
    --headless --no-audio --no-idle-yield --no-debug-sock \
    --ram-mw "$RAM_MW" --rtc-y2k-shift \
    --rom "$ROM_PATH" \
    --disk-overlay "$DISK_PATH" \
    --serial-b script \
    "${LOAD_ARGS[@]}" \
    "${EXTRA_ARGS[@]}" \
    --script "$ROOT_DIR/scripts/boot-and-eval.scm"

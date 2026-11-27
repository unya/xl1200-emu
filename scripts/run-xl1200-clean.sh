#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Launcher for Symbolics XL1200 emulator using a clean-installed XL1200 FEPFS disk.
# Creates an empty native XL1200 FEPFS disk on first run (or --recreate) and boots
# with the Genera 8.3 CD-ROM attached for authentic `Disk Restore` installation;
# subsequent launches auto-boot standalone with non-destructive --disk-overlay.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EMU_DIR="${REPO_ROOT}/emu"
EMU_BIN="${EMU_DIR}/build/ivory-xl1200"
CONVERT_BIN="${EMU_DIR}/build/ivory-fep-convert"

DISK_PATH="${XL1200_DISK:-${EMU_DIR}/disks/xl1200_clean_fep0.raw}"
OVERLAY_PATH="${XL1200_OVERLAY:-${DISK_PATH%.raw}.ovl}"
ROM_PATH="${XL1200_ROM:-${REPO_ROOT}/ivory-fep-roms/fep330/rom.dump}"
CDROM_PATH="${XL1200_CDROM:-${REPO_ROOT}/macivory/macivory_cdrom.iso}"

run_in_env() {
    if [[ -n "${IN_NIX_SHELL:-}" ]]; then
        "$@"
    else
        nix develop "${REPO_ROOT}" --command "$@"
    fi
}

exec_in_env() {
    if [[ -n "${IN_NIX_SHELL:-}" ]]; then
        exec "$@"
    else
        exec nix develop "${REPO_ROOT}" --command "$@"
    fi
}

print_help() {
    cat <<EOF
Usage: $(basename "$0") [LAUNCHER OPTIONS] [--] [EXTRA ivory-xl1200 OPTIONS]

Creates and boots a clean native XL1200 FEPFS disk image. On first run (or with
--recreate / --install), attaches the disk read-write alongside the Genera 8.3
CD-ROM so you can install cleanly via authentic FEP 'Disk Restore'. Subsequent
runs auto-boot standalone from the installed disk via non-destructive overlay.

Launcher options:
  --install          Attach disk RW + Genera 8.3 CD-ROM for CD-ROM Disk Restore
  --recreate         Recreate empty Initial FEPFS disk image (erases old disk!)
  --size-mb <N>      Disk size in MiB when creating a new image (default: 256)
  --persist          Persist writes to sparse delta overlay (${OVERLAY_PATH})
  --reset-overlay    Delete existing overlay file before launch
  --rw               Attach disk directly read-write (--disk-rw)
  --ro               Attach disk strictly read-only (--disk)
  --cdrom            Also attach Genera 8.3 CD-ROM on SCSI ID 4 (${CDROM_PATH})
  --extra-disk <spec>
                     Attach extra SCSI disk: <id>:<path>[:ro|:rw|:overlay[=<ovl>]] (repeatable)
  --tape <spec>      Attach SIMH .tap SCSI tape: <id>:<path>[:ro|:rw] (repeatable)
  --net <mode>       Connect 82586 Ethernet: user | tap:<if> | veth:<if> | none (default: none)
  --net-cidr <cidr>  Virtual IPv4 subnet for --net user (default: 10.0.2.0/24)
  --hostfwd <spec>   Forward host port with --net user: <tcp|udp>:[haddr]:<hp>-[gaddr]:<gp> (repeatable)
  --mac <addr>       Set 48-bit Ethernet MAC (xx:xx:xx:xx:xx:xx)
  --keymap <name>    Select host keyboard mapping profile (default: xl1200)
  --rebuild          Force rebuild of ivory-xl1200 and ivory-fep-convert
  -h, --help         Show this help and equivalent raw commands

Environment overrides:
  XL1200_DISK        Clean XL1200 disk path  (default: ${EMU_DIR}/disks/xl1200_clean_fep0.raw)
  XL1200_OVERLAY     Sparse overlay path     (default: \${XL1200_DISK%.raw}.ovl)
  XL1200_ROM         IFEP Boot PROM image    (default: ${REPO_ROOT}/ivory-fep-roms/fep330/rom.dump)
  XL1200_CDROM       ISO9660 CD-ROM image    (default: ${REPO_ROOT}/macivory/macivory_cdrom.iso)

Clean-install steps from CD-ROM (at Device PROM / FEP Command:):
  1. Press Space at Device PROM, choose: 1 -> 4 -> Y -> Y
  2. At 'FEP Command:', run:
       Disk Restore 7 "CHAOS|52525" :Source CART11: :Query No
  3. Re-run this script without --install to auto-boot standalone!

Equivalent raw commands:
  # 1. Build emulator and converter
  nix develop --command make -C emu all

  # 2. Initialize empty XL1200 Initial FEPFS disk (256 MiB)
  ./emu/build/ivory-fep-convert --create-fepfs "${DISK_PATH}" --size-mb 256

  # 3. Boot for CD-ROM install
  ./emu/build/ivory-xl1200 --rom "${ROM_PATH}" --disk-rw "${DISK_PATH}" --cdrom "${CDROM_PATH}"

  # 4. Standalone boot after install (non-destructive overlay)
  ./emu/build/ivory-xl1200 --rom "${ROM_PATH}" --disk-overlay "${DISK_PATH}"
EOF
}

SIZE_MB="256"
SIZE_MB_SET=0
INSTALL_MODE=0
RECREATE=0
MODE=""
MODE_SET=0
RESET_OVERLAY=0
ATTACH_CDROM=0
REBUILD=0
EXTRA_DISKS=()
TAPES=()
NET_MODE="none"
NET_CIDR=""
HOSTFWDS=()
ETH_MAC=""
KEYMAP=""
EXTRA_ARGS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help)
            print_help
            exit 0
            ;;
        --install)
            INSTALL_MODE=1
            shift
            ;;
        --recreate)
            RECREATE=1
            shift
            ;;
        --size-mb)
            if [[ $# -lt 2 || -z "$2" ]]; then
                echo "error: --size-mb requires an integer argument" >&2
                exit 1
            fi
            SIZE_MB="$2"
            SIZE_MB_SET=1
            shift 2
            ;;
        --size-mb=*)
            SIZE_MB="${1#--size-mb=}"
            if [[ -z "${SIZE_MB}" ]]; then
                echo "error: --size-mb requires an integer argument" >&2
                exit 1
            fi
            SIZE_MB_SET=1
            shift
            ;;
        --persist)
            if (( MODE_SET != 0 )); then
                echo "error: --persist, --rw, and --ro are mutually exclusive" >&2
                exit 1
            fi
            MODE="overlay-persist"
            MODE_SET=1
            shift
            ;;
        --rw)
            if (( MODE_SET != 0 )); then
                echo "error: --persist, --rw, and --ro are mutually exclusive" >&2
                exit 1
            fi
            MODE="rw"
            MODE_SET=1
            shift
            ;;
        --ro)
            if (( MODE_SET != 0 )); then
                echo "error: --persist, --rw, and --ro are mutually exclusive" >&2
                exit 1
            fi
            MODE="ro"
            MODE_SET=1
            shift
            ;;
        --reset-overlay)
            RESET_OVERLAY=1
            shift
            ;;
        --cdrom)
            ATTACH_CDROM=1
            shift
            ;;
        --extra-disk)
            [[ $# -ge 2 && -n "$2" ]] || { echo "error: --extra-disk requires <id>:<path>[:ro|:rw|:overlay]" >&2; exit 1; }
            EXTRA_DISKS+=("$2")
            shift 2
            ;;
        --extra-disk=*)
            val="${1#--extra-disk=}"
            [[ -n "${val}" ]] || { echo "error: --extra-disk requires <id>:<path>[:ro|:rw|:overlay]" >&2; exit 1; }
            EXTRA_DISKS+=("${val}")
            shift
            ;;
        --tape)
            [[ $# -ge 2 && -n "$2" ]] || { echo "error: --tape requires <id>:<path>[:ro|:rw]" >&2; exit 1; }
            TAPES+=("$2")
            shift 2
            ;;
        --tape=*)
            val="${1#--tape=}"
            [[ -n "${val}" ]] || { echo "error: --tape requires <id>:<path>[:ro|:rw]" >&2; exit 1; }
            TAPES+=("${val}")
            shift
            ;;
        --net)
            [[ $# -ge 2 && -n "$2" ]] || { echo "error: --net requires user|tap:<if>|veth:<if>|none" >&2; exit 1; }
            NET_MODE="$2"
            shift 2
            ;;
        --net=*)
            NET_MODE="${1#--net=}"
            [[ -n "${NET_MODE}" ]] || { echo "error: --net requires user|tap:<if>|veth:<if>|none" >&2; exit 1; }
            shift
            ;;
        --net-cidr)
            [[ $# -ge 2 && -n "$2" ]] || { echo "error: --net-cidr requires an IPv4 CIDR" >&2; exit 1; }
            NET_CIDR="$2"
            shift 2
            ;;
        --net-cidr=*)
            NET_CIDR="${1#--net-cidr=}"
            [[ -n "${NET_CIDR}" ]] || { echo "error: --net-cidr requires an IPv4 CIDR" >&2; exit 1; }
            shift
            ;;
        --hostfwd)
            [[ $# -ge 2 && -n "$2" ]] || { echo "error: --hostfwd requires a forwarding spec" >&2; exit 1; }
            HOSTFWDS+=("$2")
            shift 2
            ;;
        --hostfwd=*)
            val="${1#--hostfwd=}"
            [[ -n "${val}" ]] || { echo "error: --hostfwd requires a forwarding spec" >&2; exit 1; }
            HOSTFWDS+=("${val}")
            shift
            ;;
        --mac)
            [[ $# -ge 2 && -n "$2" ]] || { echo "error: --mac requires xx:xx:xx:xx:xx:xx" >&2; exit 1; }
            ETH_MAC="$2"
            shift 2
            ;;
        --mac=*)
            ETH_MAC="${1#--mac=}"
            [[ -n "${ETH_MAC}" ]] || { echo "error: --mac requires xx:xx:xx:xx:xx:xx" >&2; exit 1; }
            shift
            ;;
        --keymap)
            [[ $# -ge 2 && -n "$2" ]] || { echo "error: --keymap requires a keymap profile name" >&2; exit 1; }
            KEYMAP="$2"
            shift 2
            ;;
        --keymap=*)
            KEYMAP="${1#--keymap=}"
            [[ -n "${KEYMAP}" ]] || { echo "error: --keymap requires a keymap profile name" >&2; exit 1; }
            shift
            ;;
        --rebuild)
            REBUILD=1
            shift
            ;;
        --)
            shift
            while [[ $# -gt 0 ]]; do
                EXTRA_ARGS+=("$1")
                shift
            done
            ;;
        *)
            EXTRA_ARGS+=("$1")
            shift
            ;;
    esac
done

if [[ ! "${SIZE_MB}" =~ ^[0-9]+$ ]] || (( 10#${SIZE_MB} < 1 || 10#${SIZE_MB} > 16384 )); then
    echo "error: --size-mb must be a decimal integer in 1..16384 (got '${SIZE_MB}')" >&2
    exit 1
fi
SIZE_MB=$((10#${SIZE_MB}))

if (( SIZE_MB_SET == 1 && RECREATE == 0 )) && [[ -f "${DISK_PATH}" ]]; then
    cur_bytes="$(stat -c%s "${DISK_PATH}")"
    cur_mib=$(( (cur_bytes + 524288) / 1048576 ))
    echo "error: --size-mb ${SIZE_MB} cannot be applied because '${DISK_PATH}' already exists (${cur_mib} MiB / ${cur_bytes} bytes)." >&2
    echo "hints:" >&2
    echo "  - Recreate and erase existing disk:  $0 --recreate --size-mb ${SIZE_MB}" >&2
    echo "  - Create a new disk at another path: XL1200_DISK=/path/to/new.raw $0 --size-mb ${SIZE_MB}" >&2
    echo "  - Create an additional extra disk:   ./scripts/xl1200-disk.sh create extra --size-mb ${SIZE_MB}" >&2
    exit 1
fi

if (( INSTALL_MODE == 1 )) && [[ "${MODE}" == "ro" || "${MODE}" == "overlay-persist" ]]; then
    echo "error: --install cannot be combined with --ro or --persist (requires writable disk)" >&2
    exit 1
fi

if [[ ! -f "${ROM_PATH}" ]]; then
    echo "error: IFEP Boot PROM not found: ${ROM_PATH}" >&2
    exit 1
fi

if (( REBUILD == 1 )) || [[ ! -x "${EMU_BIN}" || ! -x "${CONVERT_BIN}" ]]; then
    echo "Building XL1200 emulator and converter..."
    run_in_env make -C "${EMU_DIR}" all
fi

CREATED_NEW=0
if (( RECREATE == 1 )) || [[ ! -f "${DISK_PATH}" ]]; then
    mkdir -p "$(dirname "${DISK_PATH}")"
    if [[ -f "${OVERLAY_PATH}" ]]; then
        rm -f "${OVERLAY_PATH}"
    fi
    echo "Creating empty XL1200 Initial FEPFS disk (${SIZE_MB} MiB)..."
    "${CONVERT_BIN}" --create-fepfs "${DISK_PATH}" --size-mb "${SIZE_MB}"
    CREATED_NEW=1
fi

# Auto-enter install mode on fresh disk creation unless user explicitly forced --ro or --persist
if (( CREATED_NEW == 1 && MODE_SET == 0 )); then
    INSTALL_MODE=1
fi

if (( INSTALL_MODE == 1 )); then
    MODE="rw"
    ATTACH_CDROM=1
elif (( MODE_SET == 0 )); then
    MODE="overlay-ram"
fi

if (( RESET_OVERLAY == 1 )) && [[ "${MODE}" == "rw" || "${MODE}" == "ro" ]]; then
    echo "error: --reset-overlay cannot be combined with --rw or --ro (or --install)" >&2
    exit 1
fi

if (( ATTACH_CDROM == 1 )) && [[ ! -f "${CDROM_PATH}" ]]; then
    echo "error: CD-ROM image not found: ${CDROM_PATH}" >&2
    exit 1
fi

if (( RESET_OVERLAY == 1 )) && [[ -f "${OVERLAY_PATH}" ]]; then
    echo "Removing existing sparse overlay: ${OVERLAY_PATH}"
    rm -f "${OVERLAY_PATH}"
fi

CMD=("${EMU_BIN}" --rom "${ROM_PATH}")
MODE_DESC=""
case "${MODE}" in
    overlay-ram)
        CMD+=(--disk-overlay "${DISK_PATH}")
        MODE_DESC="non-destructive RAM overlay (base immutable)"
        ;;
    overlay-persist)
        mkdir -p "$(dirname "${OVERLAY_PATH}")"
        CMD+=(--disk-overlay "${DISK_PATH}" --overlay-file "${OVERLAY_PATH}")
        MODE_DESC="persistent sparse overlay (${OVERLAY_PATH}; base immutable)"
        ;;
    rw)
        CMD+=(--disk-rw "${DISK_PATH}")
        MODE_DESC="direct read-write (--disk-rw)"
        ;;
    ro)
        CMD+=(--disk "${DISK_PATH}")
        MODE_DESC="read-only (--disk)"
        ;;
esac

if (( ATTACH_CDROM == 1 )); then
    CMD+=(--cdrom "${CDROM_PATH}")
fi

for ed in "${EXTRA_DISKS[@]}"; do
    CMD+=(--scsi-disk "${ed}")
done
for tp in "${TAPES[@]}"; do
    CMD+=(--scsi-tape "${tp}")
done

case "${NET_MODE}" in
    none|"")
        ;;
    user)
        CMD+=(--eth-user)
        if [[ -n "${NET_CIDR}" ]]; then
            CMD+=(--eth-net "${NET_CIDR}")
        fi
        for fw in "${HOSTFWDS[@]}"; do
            CMD+=(--eth-hostfwd "${fw}")
        done
        ;;
    tap:*)
        CMD+=(--eth-tap "${NET_MODE#tap:}")
        ;;
    veth:*)
        CMD+=(--eth-veth "${NET_MODE#veth:}")
        ;;
    *)
        echo "error: invalid --net '${NET_MODE}' (expected user, tap:<if>, veth:<if>, or none)" >&2
        exit 1
        ;;
esac

if [[ -n "${ETH_MAC}" ]]; then
    CMD+=(--eth-mac "${ETH_MAC}")
fi
if [[ -n "${KEYMAP}" ]]; then
    CMD+=(--keymap "${KEYMAP}")
fi

if (( ${#EXTRA_ARGS[@]} > 0 )); then
    CMD+=("${EXTRA_ARGS[@]}")
fi

echo "=== Symbolics XL1200 (Clean FEPFS Disk) ==="
echo "  ROM   : ${ROM_PATH}"
echo "  Disk  : ${DISK_PATH}"
echo "  Mode  : ${MODE_DESC}"
if (( ATTACH_CDROM == 1 )); then
    echo "  CD-ROM: ${CDROM_PATH} (SCSI ID 4 / CART11:)"
fi
for ed in "${EXTRA_DISKS[@]}"; do
    echo "  Extra : ${ed}"
done
for tp in "${TAPES[@]}"; do
    echo "  Tape  : ${tp}"
done
if [[ "${NET_MODE}" != "none" && -n "${NET_MODE}" ]]; then
    echo "  Net   : ${NET_MODE}${NET_CIDR:+ (${NET_CIDR})}${ETH_MAC:+ mac=${ETH_MAC}}"
fi
if [[ -n "${KEYMAP}" ]]; then
    echo "  Keymap: ${KEYMAP}"
fi
echo "  Debug : ./scripts/xl1200-ctl.sh (live inspect/pause/sample/puppet while running)"
if (( INSTALL_MODE == 1 )); then
    echo "  Install steps:"
    echo "    1. Press Space at Device PROM, choose: 1 -> 4 -> Y -> Y"
    echo "    2. At 'FEP Command:', run:"
    echo "         Disk Restore 7 \"CHAOS|52525\" :Source CART11: :Query No"
else
    echo "  Tips  : At 'FEP Command:' try:"
    echo "            Hello"
    echo "            Show Directory FEP7:"
    echo "            Load World"
fi
echo "==========================================="

exec_in_env "${CMD[@]}"

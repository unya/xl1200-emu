#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# run-genera-autoinstall.sh — Thin CLI launcher for scripts/genera-autoinstall.scm
#
# Drives unmodified Symbolics Boot PROM, Genera 8.3 CD-ROM, our 4-system patch
# FEP disk (XL1200-EMU + XL1200-PATCHES), and optional DECnet (DNA) ISO via
# ivory-xl1200's embedded s7 Scheme engine + DUSCC Ch.B script serial telemetry.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

EMU_BIN="${XL1200_EMU_BIN:-${REPO_ROOT}/emu/build/ivory-xl1200}"
SCM_SCRIPT="${SCRIPT_DIR}/genera-autoinstall.scm"
PATCH_BUILDER="${SCRIPT_DIR}/build-xl1200-patch-tape.sh"

PHASE="all"
DISK_PATH=""
FROM_BASE=""
SIZE_MB="512"
LMFS_BLOCKS="64000"
RAM_MW="16"
ROM_PATH="${REPO_ROOT}/ivory-fep-roms/fep330/rom.dump"
CDROM_PATH="${REPO_ROOT}/macivory/macivory_cdrom.iso"
PATCHES_DISK="/tmp/xl1200-netlab/patches-fep.raw"
DECNET_ISO=""
OUT_DIR="/tmp/xl1200-netlab/out"

HOST_NAME="XL-A"
SITE_NAME="XL-LAB"
IP_ADDR="10.12.0.10"
SUBNET_MASK="255.255.255.0"
GATEWAY_IP="10.12.0.1"
CHAOS_ADDR="0401"
MAC_ADDR="08:00:05:00:00:10"
DNA_ADDR=""

PEER_NAME=""
PEER_IP=""
PEER_CHAOS=""
PEER_MAC=""
PEER_DNA=""

TIMEZONE="UTC"
WORLD_NAME=""
FORCE_CREATE=0
USE_SERIAL=1
RECORD_Y4M=""
RECORD_FPS="10"

usage() {
    cat <<EOF
Usage: $(basename "$0") --disk <path> [OPTIONS]

Automated unattended Genera 8.3 installation & standalone networked site setup
powered by scripts/genera-autoinstall.scm (embedded s7 Scheme).

Phases:
  --phase <mode>         all | restore | lmfs-patches | base | personalize | verify
                         (default: ${PHASE})
  --from-base <path>     Clone an existing base disk (via cp --reflink=auto) into
                         --disk before running --phase personalize

Disk & Media:
  --disk <path>          Target FEPFS SCSI disk image path (required)
  --size-mb <N>          Blank disk size in MiB for restore/base (default: ${SIZE_MB})
  --lmfs-blocks <N>      Local LMFS partition size in FEP blocks (default: ${LMFS_BLOCKS})
  --ram-mw <N>           XL1200 RAM size in MegaWords (default: ${RAM_MW})
  --rom <path>           IFEP Boot PROM image (default: ${ROM_PATH})
  --cdrom <path>         Genera 8.3 distribution CD-ROM ISO (default: ${CDROM_PATH})
  --patches-disk <path>  4-system patch FEPFS disk (auto-built if missing;
                         default: ${PATCHES_DISK})
  --decnet-iso <path>    Optional DECnet (DNA) layered product ISO (e.g.
                         macivory/Symbolics/995863/layered_products01.iso)
  --out-dir <dir>        Directory for panel PPM checkpoints (default: ${OUT_DIR})
  --force                Overwrite existing --disk on restore/base or --from-base

Node & Network Identity:
  --host <name>          Local Genera hostname (default: ${HOST_NAME})
  --site <name>          Standalone site pretty name (default: ${SITE_NAME})
  --ip <ipv4>            Local IPv4 address (default: ${IP_ADDR})
  --mask <netmask>       IPv4 subnet mask (default: ${SUBNET_MASK})
  --gw <ipv4>            IPv4 default gateway (default: ${GATEWAY_IP})
  --chaos <octal>        Local Chaosnet octal address (default: ${CHAOS_ADDR})
  --mac <mac>            Hardware Ethernet MAC (Symbolics OUI 08:00:05:xx:xx:xx;
                         default: ${MAC_ADDR})
  --dna <area.node>      Optional DECnet Phase IV address (e.g. 1.10)
  --peer-name <name>     Optional peer Genera hostname (e.g. XL-B)
  --peer-ip <ipv4>       Optional peer IPv4 address (e.g. 10.12.0.11)
  --peer-chaos <octal>   Optional peer Chaosnet octal address (e.g. 0402)
  --peer-mac <mac>       Optional peer Ethernet MAC (e.g. 08:00:05:00:00:11)
  --peer-dna <area.node> Optional peer DECnet Phase IV address (e.g. 1.11)
  --tz <name>            Local timezone (default: ${TIMEZONE})
  --world-name <file>    Override saved incremental world filename on FEP7:
  --record-y4m <path>    Record YUV4MPEG2 (.y4m) video during installation
                         (for --phase all, writes <base>-base.y4m & <base>-personalize.y4m)
  --record-fps <N>       Video recording FPS 1..60 (default: ${RECORD_FPS})
  --no-serial            Disable DUSCC Ch.B script serial telemetry
  -h, --help             Show this help message

Examples:
  # 1. Build reusable patched base disk (with DECnet DNA preloaded):
  $(basename "$0") --phase base --disk /tmp/xl1200-netlab/base.raw --force \\
    --decnet-iso macivory/Symbolics/995863/layered_products01.iso

  # 2. Clone base disk and personalize Node A:
  $(basename "$0") --phase personalize --from-base /tmp/xl1200-netlab/base.raw \\
    --disk /tmp/xl1200-netlab/node-a.raw --force \\
    --host XL-A --site XL-LAB --ip 10.12.0.10 --chaos 0401 --mac 08:00:05:00:00:10 --dna 1.10 \\
    --peer-name XL-B --peer-ip 10.12.0.11 --peer-chaos 0402 --peer-dna 1.11
EOF
}

need_arg() {
    if [[ $# -lt 2 || -z "$2" ]]; then
        echo "error: option '$1' requires an argument" >&2
        exit 2
    fi
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --phase)        need_arg "$@"; PHASE="$2"; shift 2 ;;
        --disk)         need_arg "$@"; DISK_PATH="$2"; shift 2 ;;
        --from-base)    need_arg "$@"; FROM_BASE="$2"; shift 2 ;;
        --size-mb)      need_arg "$@"; SIZE_MB="$2"; shift 2 ;;
        --lmfs-blocks)  need_arg "$@"; LMFS_BLOCKS="$2"; shift 2 ;;
        --ram-mw)       need_arg "$@"; RAM_MW="$2"; shift 2 ;;
        --rom)          need_arg "$@"; ROM_PATH="$2"; shift 2 ;;
        --cdrom)        need_arg "$@"; CDROM_PATH="$2"; shift 2 ;;
        --patches-disk) need_arg "$@"; PATCHES_DISK="$2"; shift 2 ;;
        --decnet-iso)   need_arg "$@"; DECNET_ISO="$2"; shift 2 ;;
        --out-dir)      need_arg "$@"; OUT_DIR="$2"; shift 2 ;;
        --host)         need_arg "$@"; HOST_NAME="$2"; shift 2 ;;
        --site)         need_arg "$@"; SITE_NAME="$2"; shift 2 ;;
        --ip)           need_arg "$@"; IP_ADDR="$2"; shift 2 ;;
        --mask)         need_arg "$@"; SUBNET_MASK="$2"; shift 2 ;;
        --gw)           need_arg "$@"; GATEWAY_IP="$2"; shift 2 ;;
        --chaos)        need_arg "$@"; CHAOS_ADDR="$2"; shift 2 ;;
        --mac)          need_arg "$@"; MAC_ADDR="$2"; shift 2 ;;
        --dna)          need_arg "$@"; DNA_ADDR="$2"; shift 2 ;;
        --peer-name)    need_arg "$@"; PEER_NAME="$2"; shift 2 ;;
        --peer-ip)      need_arg "$@"; PEER_IP="$2"; shift 2 ;;
        --peer-chaos)   need_arg "$@"; PEER_CHAOS="$2"; shift 2 ;;
        --peer-mac)     need_arg "$@"; PEER_MAC="$2"; shift 2 ;;
        --peer-dna)     need_arg "$@"; PEER_DNA="$2"; shift 2 ;;
        --tz)           need_arg "$@"; TIMEZONE="$2"; shift 2 ;;
        --world-name)   need_arg "$@"; WORLD_NAME="$2"; shift 2 ;;
        --record-y4m)   need_arg "$@"; RECORD_Y4M="$2"; shift 2 ;;
        --record-fps)   need_arg "$@"; RECORD_FPS="$2"; shift 2 ;;
        --force)        FORCE_CREATE=1; shift ;;
        --no-serial)    USE_SERIAL=0; shift ;;
        -h|--help)      usage; exit 0 ;;
        *)
            echo "error: unknown option '$1'" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [[ -z "${DISK_PATH}" ]]; then
    echo "error: --disk <path> is required" >&2
    usage >&2
    exit 2
fi
if [[ ! -x "${EMU_BIN}" ]]; then
    echo "error: ivory-xl1200 binary not found at ${EMU_BIN} (build with: nix develop --command make -C emu all)" >&2
    exit 1
fi
if [[ ! -f "${ROM_PATH}" ]]; then
    echo "error: Boot PROM not found at ${ROM_PATH}" >&2
    exit 1
fi
if [[ -n "${DECNET_ISO}" && ! -f "${DECNET_ISO}" ]]; then
    echo "error: DECnet ISO not found at ${DECNET_ISO}" >&2
    exit 1
fi

mkdir -p "$(dirname "${DISK_PATH}")" "${OUT_DIR}"

if [[ -n "${FROM_BASE}" ]]; then
    if [[ ! -f "${FROM_BASE}" ]]; then
        echo "error: --from-base disk not found: ${FROM_BASE}" >&2
        exit 1
    fi
    if [[ -e "${DISK_PATH}" && "${FORCE_CREATE}" -ne 1 ]]; then
        echo "error: target disk already exists: ${DISK_PATH} (pass --force to overwrite)" >&2
        exit 1
    fi
    echo "Cloning base disk ${FROM_BASE} -> ${DISK_PATH}..."
    cp --reflink=auto "${FROM_BASE}" "${DISK_PATH}"
fi

# Auto-build 4-system patch FEP disk if needed by the requested phase
case "${PHASE}" in
    all|base|lmfs-patches)
        if [[ ! -f "${PATCHES_DISK}" ]]; then
            echo "Building 4-system patch FEP disk -> ${PATCHES_DISK}..."
            "${PATCH_BUILDER}" --no-fetch \
                --out-dir "$(dirname "${PATCHES_DISK}")/patch-out" \
                --create-fep-disk "${PATCHES_DISK}"
        fi
        ;;
esac

run_phase() {
    local subphase="$1"
    local y2k_shift="$2"
    local y4m_path="${3:-}"
    local emu_args=(
        --headless
        --no-audio
        --no-debug-sock
        --rom "${ROM_PATH}"
        --ram-mw "${RAM_MW}"
        --vme-ivpv
        --eth-mac "${MAC_ADDR}"
        --script "${SCM_SCRIPT}"
    )
    if (( USE_SERIAL == 1 )); then
        emu_args+=(--serial-b script)
    fi
    if (( y2k_shift == 1 )); then
        emu_args+=(--rtc-y2k-shift)
    fi
    if [[ -n "${y4m_path}" ]]; then
        mkdir -p "$(dirname "${y4m_path}")"
        emu_args+=(--record-y4m "${y4m_path}" --record-fps "${RECORD_FPS}")
    fi

    XL_PHASE="${subphase}" \
    XL_DISK="${DISK_PATH}" \
    XL_DISK_SIZE_MB="${SIZE_MB}" \
    XL_LMFS_BLOCKS="${LMFS_BLOCKS}" \
    XL_CDROM="${CDROM_PATH}" \
    XL_PATCHES_DISK="${PATCHES_DISK}" \
    XL_OUT_DIR="${OUT_DIR}" \
    XL_HOST_NAME="${HOST_NAME}" \
    XL_SITE_NAME="${SITE_NAME}" \
    XL_IP_ADDR="${IP_ADDR}" \
    XL_SUBNET_MASK="${SUBNET_MASK}" \
    XL_GATEWAY_IP="${GATEWAY_IP}" \
    XL_CHAOS_ADDR="${CHAOS_ADDR}" \
    XL_MAC_ADDR="${MAC_ADDR}" \
    XL_PEER_NAME="${PEER_NAME}" \
    XL_PEER_IP="${PEER_IP}" \
    XL_PEER_CHAOS="${PEER_CHAOS}" \
    XL_PEER_MAC="${PEER_MAC}" \
    XL_DECNET_ISO="${DECNET_ISO}" \
    XL_DNA_ADDR="${DNA_ADDR}" \
    XL_PEER_DNA_ADDR="${PEER_DNA}" \
    XL_TIMEZONE="${TIMEZONE}" \
    XL_WORLD_NAME="${WORLD_NAME}" \
    XL_FORCE_CREATE="${FORCE_CREATE}" \
    XL_USE_SERIAL="${USE_SERIAL}" \
        "${EMU_BIN}" "${emu_args[@]}"
}

case "${PHASE}" in
    restore|lmfs-patches|base)
        run_phase "${PHASE}" 1 "${RECORD_Y4M}"
        ;;
    personalize|verify)
        run_phase "${PHASE}" 0 "${RECORD_Y4M}"
        ;;
    all)
        base_y4m=""
        pers_y4m=""
        if [[ -n "${RECORD_Y4M}" ]]; then
            stem="${RECORD_Y4M%.y4m}"
            base_y4m="${stem}-base.y4m"
            pers_y4m="${stem}-personalize.y4m"
        fi
        run_phase "base" 1 "${base_y4m}"
        FORCE_CREATE=0
        run_phase "personalize" 0 "${pers_y4m}"
        ;;
    *)
        echo "error: unknown --phase '${PHASE}' (expected: all|restore|lmfs-patches|base|personalize|verify)" >&2
        exit 2
        ;;
esac

#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# run-genera-autoinstall.sh — Thin CLI launcher for scripts/genera-autoinstall.scm
#
# Drives unmodified Symbolics Boot PROM, Genera 8.3 CD-ROM (995854), our XL1200
# patch FEP disk (XL1200-EMU + XL1200-PATCHES), and optional layered product
# CD-ROMs (995863 Layered Products, 995865 Statice, 995884 CLIM 2.1) via
# ivory-xl1200's embedded s7 Scheme engine + DUSCC Ch.B script serial telemetry.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

pick_first_file() {
    for p in "$@"; do
        if [[ -f "$p" ]]; then
            printf '%s\n' "$p"
            return 0
        fi
    done
    printf '%s\n' "$1"
}

EMU_BIN="${XL1200_EMU_BIN:-$(pick_first_file \
    "${REPO_ROOT}/emu/build/ivory-xl1200" \
    "${REPO_ROOT}/ivory-xl1200" \
    "${REPO_ROOT}/ivory-xl1200.exe")}"
SCM_SCRIPT="${SCRIPT_DIR}/genera-autoinstall.scm"
PATCH_BUILDER="${SCRIPT_DIR}/build-xl1200-patch-tape.sh"

PHASE="all"
PRESET=""
DISK_PATH=""
FROM_BASE=""
SIZE_MB=""
LMFS_BLOCKS=""
PAGING_BLOCKS=""
RAM_MW=""
ROM_PATH="${REPO_ROOT}/ivory-fep-roms/fep330/rom.dump"
CDROM_PATH="${REPO_ROOT}/macivory/macivory_cdrom.iso"
PATCHES_DISK="/tmp/xl1200-netlab/patches-fep.raw"
FETCH_PATCHES=0
EMU_ONLY_PATCHES=0
DECNET_ISO=""
LAYERED_ISO=""
STATICE_ISO=""
CLIM_ISO=""
LAYERED_PRODUCTS=""
LOAD_LAYERED=1
WITH_BASE_SOURCES=0
SKIP_3600_BIN=1
INSTALL_XLIB_PATCHES=0
INSTALL_BIG_LMFS_PATCH=0
LAYERED_WORLD_NAME="Inc-Complete.ilod"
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

Phases & Presets:
  --phase <mode>         all | restore | lmfs-patches | base | layered |
                         personalize | verify | complete (default: ${PHASE})
  --preset <name>        Sizing/product preset: complete-1.2g (1200 MiB disk,
                         450000 LMFS blocks, 160000 paging blocks, 16 MW RAM,
                         all layered products)
  --from-base <path>     Clone an existing base disk (via cp --reflink=auto) into
                         --disk before running --phase layered|personalize

Disk & Media:
  --disk <path>          Target FEPFS SCSI disk image path (required)
  --size-mb <N>          Blank disk size in MiB (default: 512, or 1200 under complete-1.2g)
  --lmfs-blocks <N>      Local LMFS partition size in 1280B FEP blocks
                         (default: 64000 for <1024 MiB, 450000 for >=1024 MiB)
  --paging-blocks <N>    Disk Restore :Paging Space <N> blocks
                         (default: 100000 for <1024 MiB, 160000 for >=1024 MiB)
  --ram-mw <N>           XL1200 RAM size in MegaWords (default: 16; keep <=16 for Genera 8.3 disk-save)
  --rom <path>           IFEP Boot PROM image (default: ${ROM_PATH})
  --cdrom <path>         Genera 8.3 distribution CD-ROM 995854 (.iso/.cue;
                         default: ${CDROM_PATH})
  --patches-disk <path>  XL1200 patch FEPFS disk (auto-built if missing;
                         default: ${PATCHES_DISK})
  --layered-iso <path>   Layered Products CD-ROM 995863 (.iso/.cue; Concordia,
                         DNA, Joshua, KEE)
  --decnet-iso <path>    Legacy alias for --layered-iso (installs DNA only when
                         --layered-products is not set)
  --statice-iso <path>   Statice CD-ROM 995865 (.iso/.cue)
  --clim-iso <path>      CLIM 2.1 CD-ROM 995884 (.iso/.cue)
  --layered-products <L> Comma-separated list or 'all'/'none':
                         color,fpc,c,fortran,pascal,concordia,dna,joshua,kee,
                         statice,clim,hacks,conversion-tools,base-sources
  --restore-only         Restore layered products to LMFS without Load System
  --with-base-sources    Also restore 8_3_SOURCE_DIST_{1,2}.TAPE to local LMFS
  --keep-3600-bin        Also restore 3600-only .BIN files alongside .IBIN
  --xlib-patches         Install optional XL1200-XLIB-PATCHES from patch tape
  --big-lmfs-patch       Install optional XL1200-BIG-LMFS-PATCH from patch tape
  --fetch-patches        Allow build-xl1200-patch-tape.sh to clone external patches
  --emu-only-patches     Build MIT-only XL1200-EMU patch tape (no external repos)
  --layered-world-name F Saved world after Phase 2B (default: ${LAYERED_WORLD_NAME})
  --out-dir <dir>        Directory for panel PPM checkpoints (default: ${OUT_DIR})
  --force                Overwrite existing --disk on restore/base/complete or --from-base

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
        --phase)              need_arg "$@"; PHASE="$2"; shift 2 ;;
        --preset)             need_arg "$@"; PRESET="$2"; shift 2 ;;
        --disk)               need_arg "$@"; DISK_PATH="$2"; shift 2 ;;
        --from-base)          need_arg "$@"; FROM_BASE="$2"; shift 2 ;;
        --size-mb)            need_arg "$@"; SIZE_MB="$2"; shift 2 ;;
        --lmfs-blocks)        need_arg "$@"; LMFS_BLOCKS="$2"; shift 2 ;;
        --paging-blocks)      need_arg "$@"; PAGING_BLOCKS="$2"; shift 2 ;;
        --ram-mw)             need_arg "$@"; RAM_MW="$2"; shift 2 ;;
        --rom)                need_arg "$@"; ROM_PATH="$2"; shift 2 ;;
        --cdrom)              need_arg "$@"; CDROM_PATH="$2"; shift 2 ;;
        --patches-disk)       need_arg "$@"; PATCHES_DISK="$2"; shift 2 ;;
        --decnet-iso)         need_arg "$@"; DECNET_ISO="$2"; shift 2 ;;
        --layered-iso)        need_arg "$@"; LAYERED_ISO="$2"; shift 2 ;;
        --statice-iso)        need_arg "$@"; STATICE_ISO="$2"; shift 2 ;;
        --clim-iso)           need_arg "$@"; CLIM_ISO="$2"; shift 2 ;;
        --layered-products)   need_arg "$@"; LAYERED_PRODUCTS="$2"; shift 2 ;;
        --layered-world-name) need_arg "$@"; LAYERED_WORLD_NAME="$2"; shift 2 ;;
        --restore-only)       LOAD_LAYERED=0; shift ;;
        --with-base-sources)  WITH_BASE_SOURCES=1; shift ;;
        --keep-3600-bin)      SKIP_3600_BIN=0; shift ;;
        --xlib-patches)       INSTALL_XLIB_PATCHES=1; shift ;;
        --big-lmfs-patch)     INSTALL_BIG_LMFS_PATCH=1; shift ;;
        --fetch-patches)      FETCH_PATCHES=1; shift ;;
        --emu-only-patches)   EMU_ONLY_PATCHES=1; shift ;;
        --out-dir)            need_arg "$@"; OUT_DIR="$2"; shift 2 ;;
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

# Resolve preset & sizing defaults cleanly
# Note: Genera 8.3 l-sys/disk-save.lisp uses art-16b MMPT frame indices (max 65,535 = 16 MW RAM).
if [[ "${PRESET}" == "complete-1.2g" ]]; then
    : "${SIZE_MB:=1200}"
    : "${LMFS_BLOCKS:=450000}"
    : "${PAGING_BLOCKS:=160000}"
    : "${RAM_MW:=16}"
    : "${LAYERED_PRODUCTS:=all}"
elif [[ "${PHASE}" == "complete" ]]; then
    : "${SIZE_MB:=1200}"
    : "${LMFS_BLOCKS:=450000}"
    : "${PAGING_BLOCKS:=160000}"
    : "${RAM_MW:=16}"
    : "${LAYERED_PRODUCTS:=all}"
else
    : "${SIZE_MB:=512}"
    if (( SIZE_MB >= 1024 )); then
        : "${LMFS_BLOCKS:=450000}"
        : "${PAGING_BLOCKS:=160000}"
        : "${RAM_MW:=16}"
    else
        : "${LMFS_BLOCKS:=64000}"
        : "${RAM_MW:=16}"
    fi
fi

if [[ -z "${LAYERED_ISO}" && -n "${DECNET_ISO}" ]]; then
    LAYERED_ISO="${DECNET_ISO}"
fi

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
    echo "error: Symbolics IFEP 3.30 Device PROM not found at ${ROM_PATH}" >&2
    echo "       Pass --rom <path/to/fep330/rom.dump> (required for automated Disk Restore menus; bundled prom/custom-rom.dump is for normal boot)." >&2
    exit 1
fi
if [[ -n "${DECNET_ISO}" && ! -f "${DECNET_ISO}" ]]; then
    echo "error: DECnet ISO not found at ${DECNET_ISO}" >&2
    exit 1
fi
if [[ -n "${LAYERED_ISO}" && ! -f "${LAYERED_ISO}" ]]; then
    echo "error: Layered Products ISO not found at ${LAYERED_ISO}" >&2
    exit 1
fi
if [[ -n "${STATICE_ISO}" && ! -f "${STATICE_ISO}" ]]; then
    echo "error: Statice ISO not found at ${STATICE_ISO}" >&2
    exit 1
fi
if [[ -n "${CLIM_ISO}" && ! -f "${CLIM_ISO}" ]]; then
    echo "error: CLIM 2.1 ISO not found at ${CLIM_ISO}" >&2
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
    cp --reflink=auto "${FROM_BASE}" "${DISK_PATH}" 2>/dev/null \
        || cp -c "${FROM_BASE}" "${DISK_PATH}" 2>/dev/null \
        || cp "${FROM_BASE}" "${DISK_PATH}"
fi

# Auto-build XL1200 patch FEP disk if needed by the requested phase
case "${PHASE}" in
    all|base|lmfs-patches|complete)
        if [[ ! -f "${PATCHES_DISK}" ]]; then
            echo "Building XL1200 patch FEP disk -> ${PATCHES_DISK}..."
            patch_args=(
                --out-dir "$(dirname "${PATCHES_DISK}")/patch-out"
                --create-fep-disk "${PATCHES_DISK}"
            )
            if (( EMU_ONLY_PATCHES == 1 )); then
                patch_args+=(--emu-only)
            elif (( FETCH_PATCHES == 1 )); then
                patch_args+=(--fetch)
            else
                patch_args+=(--no-fetch)
            fi
            "${PATCH_BUILDER}" "${patch_args[@]}"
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
    XL_PRESET="${PRESET}" \
    XL_DISK="${DISK_PATH}" \
    XL_DISK_SIZE_MB="${SIZE_MB}" \
    XL_LMFS_BLOCKS="${LMFS_BLOCKS}" \
    XL_PAGING_BLOCKS="${PAGING_BLOCKS}" \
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
    XL_LAYERED_ISO="${LAYERED_ISO}" \
    XL_STATICE_ISO="${STATICE_ISO}" \
    XL_CLIM_ISO="${CLIM_ISO}" \
    XL_LAYERED_PRODUCTS="${LAYERED_PRODUCTS}" \
    XL_LOAD_LAYERED="${LOAD_LAYERED}" \
    XL_WITH_BASE_SOURCES="${WITH_BASE_SOURCES}" \
    XL_SKIP_3600_BIN="${SKIP_3600_BIN}" \
    XL_INSTALL_XLIB_PATCHES="${INSTALL_XLIB_PATCHES}" \
    XL_INSTALL_BIG_LMFS_PATCH="${INSTALL_BIG_LMFS_PATCH}" \
    XL_LAYERED_WORLD_NAME="${LAYERED_WORLD_NAME}" \
    XL_DNA_ADDR="${DNA_ADDR}" \
    XL_PEER_DNA_ADDR="${PEER_DNA}" \
    XL_TIMEZONE="${TIMEZONE}" \
    XL_WORLD_NAME="${WORLD_NAME}" \
    XL_FORCE_CREATE="${FORCE_CREATE}" \
    XL_USE_SERIAL="${USE_SERIAL}" \
        "${EMU_BIN}" "${emu_args[@]}"
}

has_layered_products() {
    [[ -n "${LAYERED_PRODUCTS}" && "${LAYERED_PRODUCTS}" != "none" && "${LAYERED_PRODUCTS}" != "off" ]] || (( WITH_BASE_SOURCES == 1 ))
}

case "${PHASE}" in
    restore|lmfs-patches|base)
        run_phase "${PHASE}" 1 "${RECORD_Y4M}"
        ;;
    layered|personalize|verify)
        run_phase "${PHASE}" 0 "${RECORD_Y4M}"
        ;;
    complete)
        base_y4m=""
        lay_y4m=""
        pers_y4m=""
        if [[ -n "${RECORD_Y4M}" ]]; then
            stem="${RECORD_Y4M%.y4m}"
            base_y4m="${stem}-base.y4m"
            lay_y4m="${stem}-layered.y4m"
            pers_y4m="${stem}-personalize.y4m"
        fi
        run_phase "base" 1 "${base_y4m}"
        FORCE_CREATE=0
        run_phase "layered" 0 "${lay_y4m}"
        run_phase "personalize" 0 "${pers_y4m}"
        echo ""
        echo "========================================================================"
        echo " COMPLETE GENERA 8.3 IMAGE BUILD SUCCEEDED"
        echo "  Disk image : ${DISK_PATH}"
        echo "  Host size  : $(ls -lh "${DISK_PATH}" 2>/dev/null | awk '{print $5}' || echo '?')"
        if [[ -n "${LOG_FILE:-}" && -f "${LOG_FILE}" ]] && grep -q 'XL_SYS:' "${LOG_FILE}"; then
            echo "--- Verified Genera 8.3 Systems ---"
            grep -oE 'XL_SYS:[^[:space:]]+' "${LOG_FILE}" | sort -u | while IFS=: read -r _ sname sver; do
                printf '  %-24s %s\n' "${sname}" "${sver}"
            done
        fi
        if [[ -x "${CONVERT_BIN:-}" && -f "${DISK_PATH}" ]]; then
            echo "--- FEPFS Partition Inventory ---"
            "${CONVERT_BIN}" --info "${DISK_PATH}"
        fi
        echo "========================================================================"
        ;;
    all)
        base_y4m=""
        lay_y4m=""
        pers_y4m=""
        if [[ -n "${RECORD_Y4M}" ]]; then
            stem="${RECORD_Y4M%.y4m}"
            base_y4m="${stem}-base.y4m"
            lay_y4m="${stem}-layered.y4m"
            pers_y4m="${stem}-personalize.y4m"
        fi
        run_phase "base" 1 "${base_y4m}"
        FORCE_CREATE=0
        if has_layered_products; then
            run_phase "layered" 0 "${lay_y4m}"
        fi
        run_phase "personalize" 0 "${pers_y4m}"
        ;;
    *)
        echo "error: unknown --phase '${PHASE}' (expected: all|restore|lmfs-patches|base|layered|personalize|verify|complete)" >&2
        exit 2
        ;;
esac

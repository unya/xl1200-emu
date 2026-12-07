#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# build-complete-genera-image.sh — One-command automated builder for a complete
# patched + all-layered-products-installed Symbolics Genera 8.3 XL1200 disk
# image on a 1.2G (1200 MiB) native FEPFS disk.
#
# Drives unmodified user-supplied Symbolics Boot PROM and CD-ROM media strictly
# through authentic XL1200 hardware interfaces (SLB keyboard, WD33C93A SCSI,
# DUSCC Ch.B serial telemetry, cold reset) via scripts/run-genera-autoinstall.sh
# and scripts/genera-autoinstall.scm. Zero Symbolics media is bundled.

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
CONVERT_BIN="${XL1200_CONVERT_BIN:-$(pick_first_file \
    "${REPO_ROOT}/emu/build/ivory-fep-convert" \
    "${REPO_ROOT}/ivory-fep-convert" \
    "${REPO_ROOT}/ivory-fep-convert.exe")}"
RUNNER="${SCRIPT_DIR}/run-genera-autoinstall.sh"
PATCH_BUILDER="${SCRIPT_DIR}/build-xl1200-patch-tape.sh"

# 1.2G (1200 MiB = 983,040 FEPFS blocks @ 1280B) default sizing budget:
#   - Base Disk Restore + 160,000-block paging : ~205,260 blks (~250.6 MiB)
#   - Local LMFS partition (112,500 records)   :  450,000 blks ( 549.3 MiB)
#   - Free FEPFS headroom for saved worlds     : ~327,780 blks (~400.1 MiB)
if [[ -d "${REPO_ROOT}/emu" ]]; then
    DISK_PATH="${REPO_ROOT}/emu/disks/genera83-complete-1.2g.raw"
else
    DISK_PATH="${REPO_ROOT}/disks/genera83-complete-1.2g.raw"
fi
SIZE_MB="1200"
LMFS_BLOCKS="450000"
PAGING_BLOCKS="160000"
# Genera 8.3 l-sys/disk-save.lisp stores MMPT frame indices in an art-16b array
# (max 65,535 -> 16 MW physical RAM); higher RAM wraps PPN 65536 -> 0 during disk-save.
RAM_MW="16"

ROM_PATH="${REPO_ROOT}/ivory-fep-roms/fep330/rom.dump"
CDROM_995854="$(pick_first_file \
    "${REPO_ROOT}/macivory/macivory_cdrom.iso" \
    "${REPO_ROOT}/macivory/Symbolics/995854/995854.cue")"
CDROM_995863="$(pick_first_file \
    "${REPO_ROOT}/macivory/Symbolics/995863/layered_products01.iso" \
    "${REPO_ROOT}/macivory/Symbolics/995863/995863.cue")"
CDROM_995865="$(pick_first_file \
    "${REPO_ROOT}/macivory/Symbolics/995865/statice01.iso" \
    "${REPO_ROOT}/macivory/Symbolics/995865/995865.cue")"
CDROM_995884="$(pick_first_file \
    "${REPO_ROOT}/macivory/Symbolics/995884/clim2101.iso" \
    "${REPO_ROOT}/macivory/Symbolics/995884/995884.cue")"

PRODUCTS="all"
LOAD_LAYERED=1
WITH_BASE_SOURCES=0
KEEP_3600_BIN=0
INSTALL_XLIB_PATCHES=0
INSTALL_BIG_LMFS_PATCH=0
REBUILD_PATCHES=1
FETCH_PATCHES=0
EMU_ONLY_PATCHES=0
SKIP_PERSONALIZE=0

OUT_DIR="/tmp/xl1200-complete-build"
PATCHES_DISK=""
HOST_NAME="XL1200"
SITE_NAME="XL-SITE"
IP_ADDR="10.12.0.10"
SUBNET_MASK="255.255.255.0"
GATEWAY_IP="10.12.0.1"
CHAOS_ADDR="0401"
MAC_ADDR="08:00:05:00:00:10"
DNA_ADDR="1.10"
TIMEZONE="UTC"
WORLD_NAME=""
LAYERED_WORLD_NAME="Inc-Complete.ilod"

FORCE=0
USE_SERIAL=1
RECORD_Y4M=""
RECORD_FPS="10"

usage() {
    cat <<EOF
Usage: $(basename "$0") [OPTIONS]

Build a complete patched + all-layered-products-installed Genera 8.3 XL1200
system disk image on a 1.2G (1200 MiB) native FEPFS disk, then cold-boot verify
it standalone (zero CD-ROMs / zero patch disk attached).

Default 1.2G Disk Layout (983,040 FEPFS blocks @ 1280 bytes):
  Base Disk Restore + Paging (160,000 blks) : ~205,260 blks (~250.6 MiB)
  Local LMFS (FEP7:>lmfs.file.1)            :  450,000 blks ( 549.3 MiB, 112,500 records)
  Free FEPFS headroom for saved worlds      : ~327,780 blks (~400.1 MiB)

Default Installed Products (--products all):
  XL1200 Patch Tape : XL1200-Emu (IVPV/IVFB/RPC/HOST:) + XL1200-Patches (Tier 1+2)
  CD 995854 (Master): Color, FrameThrower, Color-Editor, Images, Color-Demo,
                      C, Fortran, Pascal, Hacks, Conversion-Tools
  CD 995863 (Layer) : Concordia, Graphic-Editor, Bitmap-Editor, Postscript,
                      DECnet (DNA 434.0), Metering, Joshua, Jericho,
                      Joshua-Metering, KEE, KEE-Rule-Compiler
  CD 995865 (Statice): Statice-Runtime, Statice, Statice-Browser, DBFS-Utilities
                       (CLOS Statice loaded; Flavors-Statice* restored to LMFS)
  CD 995884 (CLIM)  : CLIM 2.1 (Ivory), Genera-CLIM, CLX-CLIM, PostScript-CLIM,
                      CLIM-Demo, CLIM-Doc

Options:
  --disk <path>          Output FEPFS disk image (default: ${DISK_PATH})
  --size-mb <N>          Disk size in MiB (default: ${SIZE_MB})
  --lmfs-blocks <N>      LMFS size in 1280B FEP blocks (default: ${LMFS_BLOCKS})
  --paging-blocks <N>    Disk Restore :Paging Space blocks (default: ${PAGING_BLOCKS})
  --ram-mw <N>           XL1200 RAM in MegaWords during build (default: ${RAM_MW}; keep <=16 for Genera 8.3 disk-save)
  --force                Overwrite existing --disk image

User-Supplied Media Overrides:
  --rom <path>           IFEP Boot PROM image (default: ${ROM_PATH})
  --cdrom <path>         Genera 8.3 Master CD 995854 .iso/.cue (default: ${CDROM_995854})
  --layered-iso <path>   Layered Products CD 995863 .iso/.cue (default: ${CDROM_995863})
  --statice-iso <path>   Statice CD 995865 .iso/.cue (default: ${CDROM_995865})
  --clim-iso <path>      CLIM 2.1 CD 995884 .iso/.cue (default: ${CDROM_995884})
  --patches-disk <path>  Patch FEPFS disk path (default: <out-dir>/patches-fep.raw)

Product & Patch Selection:
  --products <csv|all>   Comma-separated subset or 'all' (default: ${PRODUCTS})
                         Items: color,fpc,c,fortran,pascal,concordia,dna,joshua,
                                kee,statice,clim,hacks,conversion-tools,base-sources
  --with-base-sources    Also restore 8_3_SOURCE_DIST_{1,2}.TAPE to local LMFS
                         (100% CD-ROM-free SYS: with full sources & online DOC)
  --restore-only         Restore layered products to LMFS without Load System
  --keep-3600-bin        Also restore 3600-only .BIN files alongside .IBIN
  --xlib-patches         Also install optional XL1200-XLIB-PATCHES
  --big-lmfs-patch       Also install optional XL1200-BIG-LMFS-PATCH
  --no-rebuild-patches   Reuse existing --patches-disk instead of rebuilding
  --fetch-patches        Allow build-xl1200-patch-tape.sh to clone external patches
  --emu-only-patches     Build MIT-only XL1200-EMU patch tape (no external repos)

Standalone Site & World Identity:
  --host <name>          Local Genera hostname (default: ${HOST_NAME})
  --site <name>          Standalone site pretty name (default: ${SITE_NAME})
  --ip <ipv4>            IPv4 address (default: ${IP_ADDR})
  --mask <netmask>       IPv4 netmask (default: ${SUBNET_MASK})
  --gw <ipv4>            IPv4 gateway (default: ${GATEWAY_IP})
  --chaos <octal>        Chaosnet octal address (default: ${CHAOS_ADDR})
  --mac <mac>            Hardware Ethernet MAC (Symbolics OUI; default: ${MAC_ADDR})
  --dna <area.node>      DECnet Phase IV address (default: ${DNA_ADDR}; "" to disable)
  --tz <name>            Timezone (default: ${TIMEZONE})
  --world-name <file>    Final personalized world filename (default: Inc-<HOST>.ilod)
  --layered-world <file> Intermediate un-personalized complete world (default: ${LAYERED_WORLD_NAME})
  --skip-personalize     Stop after Phase 2B (Inc-Complete.ilod) + standalone verify
                         (useful for reusable multi-node base images)

Output & Diagnostics:
  --out-dir <dir>        Logs, screenshots, and temp patch disk dir (default: ${OUT_DIR})
  --record-y4m <path>    Record YUV4MPEG2 video of each build phase
  --record-fps <N>       Video FPS 1..60 (default: ${RECORD_FPS})
  --no-serial            Disable DUSCC Ch.B script serial telemetry
  -h, --help             Show this help message

Examples:
  # Full 1.2G patched + all layered products image (default settings):
  $(basename "$0") --force

  # Build into /tmp with full Genera 8.3 sources & DOC on local LMFS:
  $(basename "$0") --disk /tmp/xl1200-verify/complete-1.2g.raw --with-base-sources --force

  # Build a subset (Color + C/Fortran/Pascal + CLIM 2.1):
  $(basename "$0") --disk /tmp/genera-dev-1.2g.raw --products color,fpc,clim --force
EOF
}

need_arg() {
    if [[ $# -lt 2 ]]; then
        echo "error: option '$1' requires an argument" >&2
        exit 2
    fi
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --disk)               need_arg "$@"; DISK_PATH="$2"; shift 2 ;;
        --size-mb)            need_arg "$@"; SIZE_MB="$2"; shift 2 ;;
        --lmfs-blocks)        need_arg "$@"; LMFS_BLOCKS="$2"; shift 2 ;;
        --paging-blocks)      need_arg "$@"; PAGING_BLOCKS="$2"; shift 2 ;;
        --ram-mw)             need_arg "$@"; RAM_MW="$2"; shift 2 ;;
        --rom)                need_arg "$@"; ROM_PATH="$2"; shift 2 ;;
        --cdrom)              need_arg "$@"; CDROM_995854="$2"; shift 2 ;;
        --layered-iso)        need_arg "$@"; CDROM_995863="$2"; shift 2 ;;
        --statice-iso)        need_arg "$@"; CDROM_995865="$2"; shift 2 ;;
        --clim-iso)           need_arg "$@"; CDROM_995884="$2"; shift 2 ;;
        --patches-disk)       need_arg "$@"; PATCHES_DISK="$2"; shift 2 ;;
        --products)           need_arg "$@"; PRODUCTS="$2"; shift 2 ;;
        --with-base-sources)  WITH_BASE_SOURCES=1; shift ;;
        --restore-only)       LOAD_LAYERED=0; shift ;;
        --keep-3600-bin)      KEEP_3600_BIN=1; shift ;;
        --xlib-patches)       INSTALL_XLIB_PATCHES=1; shift ;;
        --big-lmfs-patch)     INSTALL_BIG_LMFS_PATCH=1; shift ;;
        --no-rebuild-patches) REBUILD_PATCHES=0; shift ;;
        --fetch-patches)      FETCH_PATCHES=1; shift ;;
        --emu-only-patches)   EMU_ONLY_PATCHES=1; shift ;;
        --skip-personalize)   SKIP_PERSONALIZE=1; shift ;;
        --host)               need_arg "$@"; HOST_NAME="$2"; shift 2 ;;
        --site)               need_arg "$@"; SITE_NAME="$2"; shift 2 ;;
        --ip)                 need_arg "$@"; IP_ADDR="$2"; shift 2 ;;
        --mask)               need_arg "$@"; SUBNET_MASK="$2"; shift 2 ;;
        --gw)                 need_arg "$@"; GATEWAY_IP="$2"; shift 2 ;;
        --chaos)              need_arg "$@"; CHAOS_ADDR="$2"; shift 2 ;;
        --mac)                need_arg "$@"; MAC_ADDR="$2"; shift 2 ;;
        --dna)                need_arg "$@"; DNA_ADDR="$2"; shift 2 ;;
        --tz)                 need_arg "$@"; TIMEZONE="$2"; shift 2 ;;
        --world-name)         need_arg "$@"; WORLD_NAME="$2"; shift 2 ;;
        --layered-world)      need_arg "$@"; LAYERED_WORLD_NAME="$2"; shift 2 ;;
        --out-dir)            need_arg "$@"; OUT_DIR="$2"; shift 2 ;;
        --record-y4m)         need_arg "$@"; RECORD_Y4M="$2"; shift 2 ;;
        --record-fps)         need_arg "$@"; RECORD_FPS="$2"; shift 2 ;;
        --force)              FORCE=1; shift ;;
        --no-serial)          USE_SERIAL=0; shift ;;
        -h|--help)            usage; exit 0 ;;
        *)
            echo "error: unknown option '$1'" >&2
            usage >&2
            exit 2
            ;;
    esac
done

# ---------------------------------------------------------------------------
# 1. Preflight checks: binaries, sizing math, and user-supplied media
# ---------------------------------------------------------------------------
if [[ ! -x "${EMU_BIN}" || ! -x "${CONVERT_BIN}" ]]; then
    echo "error: emulator binaries not found (${EMU_BIN} / ${CONVERT_BIN})" >&2
    echo "       Build them first with: nix develop --command make -C emu all" >&2
    exit 1
fi

if [[ -e "${DISK_PATH}" && "${FORCE}" -ne 1 ]]; then
    echo "error: target disk already exists: ${DISK_PATH} (pass --force to overwrite)" >&2
    exit 1
fi

for pair in "size-mb:${SIZE_MB}" "lmfs-blocks:${LMFS_BLOCKS}" "paging-blocks:${PAGING_BLOCKS}" "ram-mw:${RAM_MW}"; do
    k="${pair%%:*}"; v="${pair#*:}"
    if ! [[ "$v" =~ ^[0-9]+$ ]] || (( v <= 0 )); then
        echo "error: --${k} must be a positive integer (got '${v}')" >&2
        exit 2
    fi
done

if (( RAM_MW > 16 )); then
    echo "warning: --ram-mw ${RAM_MW} exceeds 16 MW (65,536 physical frames); stock Genera 8.3 si:disk-save uses art-16b MMPT indices and can corrupt PPN 0 on large worlds. Recommended: --ram-mw 16." >&2
fi

TOTAL_BLOCKS=$(( (SIZE_MB * 1024 * 1024 / 1280) / 16 * 16 ))
BASE_EST_BLOCKS=$(( 46000 + PAGING_BLOCKS ))
FREE_FEPFS_EST=$(( TOTAL_BLOCKS - BASE_EST_BLOCKS - LMFS_BLOCKS ))
if (( FREE_FEPFS_EST < 100000 )); then
    echo "error: insufficient FEPFS headroom on ${SIZE_MB} MiB disk (${TOTAL_BLOCKS} blocks):" >&2
    echo "       base+paging (~${BASE_EST_BLOCKS}) + lmfs (${LMFS_BLOCKS}) leaves only ${FREE_FEPFS_EST} blocks (<100000 required for worlds)." >&2
    echo "       Increase --size-mb (recommended: 1200) or reduce --lmfs-blocks." >&2
    exit 2
fi

prod_csv=",$(printf '%s' "${PRODUCTS}" | tr '[:upper:]' '[:lower:]' | tr -d ' '),"
need_prod() {
    [[ "${prod_csv}" == *",all,"* || "${prod_csv}" == *",$1,"* ]]
}

missing_media=0
check_media() {
    local label="$1" flag="$2" path="$3"
    if [[ ! -f "${path}" ]]; then
        echo "error: missing user-supplied ${label}: ${path}" >&2
        echo "       Supply it locally or pass ${flag} <path>" >&2
        missing_media=1
    fi
}

check_media "Symbolics IFEP 3.30 Device PROM (required for Disk Restore menus; not prom/custom-rom.dump)" "--rom" "${ROM_PATH}"
check_media "Genera 8.3 Distribution CD-ROM (P.N. 995854)" "--cdrom" "${CDROM_995854}"

if need_prod "concordia" || need_prod "dna" || need_prod "decnet" || need_prod "joshua" || need_prod "kee"; then
    check_media "Genera 8.3 Layered Products CD-ROM (P.N. 995863)" "--layered-iso" "${CDROM_995863}"
else
    CDROM_995863=""
fi
if need_prod "statice"; then
    check_media "Genera 8.3 Statice CD-ROM (P.N. 995865)" "--statice-iso" "${CDROM_995865}"
else
    CDROM_995865=""
fi
if need_prod "clim" || need_prod "clim21" || need_prod "clim2" || need_prod "clim-2.1"; then
    check_media "CLIM 2.1 CD-ROM (P.N. 995884)" "--clim-iso" "${CDROM_995884}"
else
    CDROM_995884=""
fi

if (( missing_media != 0 )); then
    exit 1
fi

# If DNA is not being installed, clear default DNA_ADDR so Local.boot does not force a DNA MAC
if ! need_prod "dna" && ! need_prod "decnet"; then
    DNA_ADDR=""
fi

mkdir -p "$(dirname "${DISK_PATH}")" "${OUT_DIR}"
if [[ -z "${PATCHES_DISK}" ]]; then
    PATCHES_DISK="${OUT_DIR}/patches-fep.raw"
fi
LOG_FILE="${OUT_DIR}/build-complete.log"

echo "========================================================================"
echo " Symbolics Genera 8.3 Complete Patched + All-Layered-Products Builder"
echo "========================================================================"
echo "  Target disk    : ${DISK_PATH} (${SIZE_MB} MiB = ${TOTAL_BLOCKS} FEPFS blocks)"
echo "  Paging space   : ${PAGING_BLOCKS} blocks (~$(( PAGING_BLOCKS * 1280 / 1048576 )) MiB)"
echo "  Local LMFS     : ${LMFS_BLOCKS} blocks (~$(( LMFS_BLOCKS * 1280 / 1048576 )) MiB, $(( LMFS_BLOCKS / 4 )) records)"
echo "  Free FEPFS est : ~${FREE_FEPFS_EST} blocks (~$(( FREE_FEPFS_EST * 1280 / 1048576 )) MiB for worlds)"
echo "  Build RAM      : ${RAM_MW} MW ($(( RAM_MW * 4 )) MiB)"
echo "  Boot PROM      : ${ROM_PATH}"
echo "  CD 995854      : ${CDROM_995854}"
[[ -n "${CDROM_995863}" ]] && echo "  CD 995863      : ${CDROM_995863}"
[[ -n "${CDROM_995865}" ]] && echo "  CD 995865      : ${CDROM_995865}"
[[ -n "${CDROM_995884}" ]] && echo "  CD 995884      : ${CDROM_995884}"
echo "  Products       : ${PRODUCTS} (load=${LOAD_LAYERED}, base-sources=${WITH_BASE_SOURCES})"
echo "  Host / Site    : ${HOST_NAME} / ${SITE_NAME} (IP ${IP_ADDR}, Chaos ${CHAOS_ADDR}${DNA_ADDR:+, DNA ${DNA_ADDR}})"
echo "  Log file       : ${LOG_FILE}"
echo "========================================================================"

# ---------------------------------------------------------------------------
# 2. Rebuild XL1200 Patch Tape FEP Disk (XL1200-EMU + XL1200-PATCHES)
# ---------------------------------------------------------------------------
if (( REBUILD_PATCHES == 1 )) || [[ ! -f "${PATCHES_DISK}" ]]; then
    echo ">>> Step 1/4: Building XL1200 patch tape FEP disk -> ${PATCHES_DISK}"
    patch_args=(
        --out-dir "${OUT_DIR}/patch-out"
        --create-fep-disk "${PATCHES_DISK}"
        --fep-convert "${CONVERT_BIN}"
    )
    if (( EMU_ONLY_PATCHES == 1 )); then
        patch_args+=(--emu-only)
    elif (( FETCH_PATCHES == 1 )); then
        patch_args+=(--fetch)
    else
        patch_args+=(--no-fetch)
    fi
    "${PATCH_BUILDER}" "${patch_args[@]}"
else
    echo ">>> Step 1/4: Reusing existing XL1200 patch tape FEP disk: ${PATCHES_DISK}"
fi

# ---------------------------------------------------------------------------
# 3. Assemble common run-genera-autoinstall.sh arguments
# ---------------------------------------------------------------------------
common_args=(
    --disk "${DISK_PATH}"
    --size-mb "${SIZE_MB}"
    --lmfs-blocks "${LMFS_BLOCKS}"
    --paging-blocks "${PAGING_BLOCKS}"
    --ram-mw "${RAM_MW}"
    --rom "${ROM_PATH}"
    --cdrom "${CDROM_995854}"
    --patches-disk "${PATCHES_DISK}"
    --layered-products "${PRODUCTS}"
    --layered-world-name "${LAYERED_WORLD_NAME}"
    --out-dir "${OUT_DIR}"
    --host "${HOST_NAME}"
    --site "${SITE_NAME}"
    --ip "${IP_ADDR}"
    --mask "${SUBNET_MASK}"
    --gw "${GATEWAY_IP}"
    --chaos "${CHAOS_ADDR}"
    --mac "${MAC_ADDR}"
    --tz "${TIMEZONE}"
)
[[ -n "${CDROM_995863}" ]] && common_args+=(--layered-iso "${CDROM_995863}")
[[ -n "${CDROM_995865}" ]] && common_args+=(--statice-iso "${CDROM_995865}")
[[ -n "${CDROM_995884}" ]] && common_args+=(--clim-iso "${CDROM_995884}")
[[ -n "${DNA_ADDR}" ]]     && common_args+=(--dna "${DNA_ADDR}")
[[ -n "${WORLD_NAME}" ]]   && common_args+=(--world-name "${WORLD_NAME}")
(( LOAD_LAYERED == 0 ))          && common_args+=(--restore-only)
(( WITH_BASE_SOURCES == 1 ))     && common_args+=(--with-base-sources)
(( KEEP_3600_BIN == 1 ))         && common_args+=(--keep-3600-bin)
(( INSTALL_XLIB_PATCHES == 1 ))  && common_args+=(--xlib-patches)
(( INSTALL_BIG_LMFS_PATCH == 1 )) && common_args+=(--big-lmfs-patch)
(( USE_SERIAL == 0 ))            && common_args+=(--no-serial)
if [[ -n "${RECORD_Y4M}" ]]; then
    common_args+=(--record-y4m "${RECORD_Y4M}" --record-fps "${RECORD_FPS}")
fi

: > "${LOG_FILE}"
START_TS="$(date +%s)"

if (( SKIP_PERSONALIZE == 1 )); then
    echo ">>> Step 2/4: Base Disk Restore + LMFS + XL1200 Patch Tape..."
    base_extra=()
    (( FORCE == 1 )) && base_extra+=(--force)
    "${RUNNER}" --phase base "${base_extra[@]}" "${common_args[@]}" 2>&1 | tee -a "${LOG_FILE}"

    echo ">>> Step 3/4: Multi-CD-ROM Layered Products Install -> ${LAYERED_WORLD_NAME}..."
    "${RUNNER}" --phase layered "${common_args[@]}" 2>&1 | tee -a "${LOG_FILE}"

    echo ">>> Step 4/4: Standalone Cold-Boot Verification (zero CD-ROMs)..."
    "${RUNNER}" --phase verify "${common_args[@]}" 2>&1 | tee -a "${LOG_FILE}"
else
    echo ">>> Steps 2-4/4: Running complete pipeline (base -> layered -> personalize -> verify)..."
    comp_extra=()
    (( FORCE == 1 )) && comp_extra+=(--force)
    "${RUNNER}" --phase complete "${comp_extra[@]}" "${common_args[@]}" 2>&1 | tee -a "${LOG_FILE}"
fi

END_TS="$(date +%s)"
ELAPSED=$(( END_TS - START_TS ))

# ---------------------------------------------------------------------------
# 4. Print clear summary of installed systems & disk usage
# ---------------------------------------------------------------------------
echo ""
echo "========================================================================"
echo " COMPLETE GENERA 8.3 IMAGE BUILD SUCCEEDED (${ELAPSED}s)"
echo "========================================================================"
echo "  Disk image : ${DISK_PATH}"
DISK_BYTES="$(stat -c '%s' "${DISK_PATH}" 2>/dev/null || stat -f '%z' "${DISK_PATH}" 2>/dev/null || wc -c < "${DISK_PATH}" | tr -d ' ')"
echo "  Host size  : $(ls -lh "${DISK_PATH}" | awk '{print $5}') (${DISK_BYTES} bytes)"
echo ""
echo "--- Verified Genera 8.3 Systems (from standalone cold-boot check) ---"
if grep -q 'XL_SYS:' "${LOG_FILE}"; then
    grep -oE 'XL_SYS:[^[:space:]]+' "${LOG_FILE}" | sort -u | while IFS=: read -r _ sname sver; do
        printf '  %-24s %s\n' "${sname}" "${sver}"
    done
else
    echo "  (serial telemetry disabled or no XL_SYS lines recorded; check ${LOG_FILE})"
fi

lmfs_line="$(grep -oE 'XL_LMFS_STATUS=[^[:cntrl:]]+' "${LOG_FILE}" | tail -n 1 || true)"
if [[ -n "${lmfs_line}" ]]; then
    echo ""
    echo "--- Local LMFS Status ---"
    echo "  ${lmfs_line#XL_LMFS_STATUS=}"
fi

echo ""
echo "--- FEPFS Partition Inventory (ivory-fep-convert --info) ---"
"${CONVERT_BIN}" --info "${DISK_PATH}"

echo ""
echo "--- Boot Your Complete Genera 8.3 Image (Non-Destructive Overlay) ---"
echo "  ${EMU_BIN} --rom ${ROM_PATH} --ram-mw ${RAM_MW} --vme-ivpv --eth-mac ${MAC_ADDR} --disk-overlay ${DISK_PATH} --autostart"
echo "========================================================================"

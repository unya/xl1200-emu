#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Automated unattended fresh installation of Symbolics Genera 8.3 from CD-ROM
# onto a native XL1200 Initial FEPFS SCSI disk image.
#
# Drives unmodified ivory-fep-roms/fep330/rom.dump and macivory/macivory_cdrom.iso
# exclusively via hardware keyboard/SCSI/AF_UNIX control (zero synthetic guest code).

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

EMU_DIR="${REPO_ROOT}/emu"
EMU_BIN="${XL1200_EMU_BIN:-$(pick_first_file \
    "${EMU_DIR}/build/ivory-xl1200" \
    "${REPO_ROOT}/ivory-xl1200" \
    "${REPO_ROOT}/ivory-xl1200.exe")}"
CONVERT_BIN="${XL1200_CONVERT_BIN:-$(pick_first_file \
    "${EMU_DIR}/build/ivory-fep-convert" \
    "${REPO_ROOT}/ivory-fep-convert" \
    "${REPO_ROOT}/ivory-fep-convert.exe")}"
CTL_BIN="${XL1200_CTL_BIN:-${SCRIPT_DIR}/xl1200-ctl.sh}"

if [[ -d "${EMU_DIR}" ]]; then
    DISK_PATH="${XL1200_DISK:-${EMU_DIR}/disks/xl1200_clean_fep0.raw}"
else
    DISK_PATH="${XL1200_DISK:-${REPO_ROOT}/disks/xl1200_clean_fep0.raw}"
fi
ROM_PATH="${XL1200_ROM:-${REPO_ROOT}/ivory-fep-roms/fep330/rom.dump}"
CDROM_PATH="${XL1200_CDROM:-${REPO_ROOT}/macivory/macivory_cdrom.iso}"

SIZE_MB="512"
FORCE=0
NETWORK_ADDR="CHAOS|52525"
PAGING_BLOCKS=""
STANDALONE="yes"
WITH_LMFS=0
LMFS_BLOCKS=""
VERIFY=1
OUT_DIR=""
OUT_DIR_EXPLICIT=0
KEEP_LOGS=0
REBUILD=0
RESTORE_TIMEOUT_S="900"

print_help() {
    cat <<EOF
Usage: $(basename "$0") [OPTIONS]

Perform an automated unattended fresh install of Genera 8.3 from the distribution
CD-ROM onto a newly formatted native XL1200 Initial FEPFS SCSI disk image.

Options:
  --disk <path>            Target disk image path (default: ${DISK_PATH})
  --size-mb <N>            Target disk size in MiB, 200..16384 (default: ${SIZE_MB})
  --force                  Overwrite existing --disk image if present
  --rom <path>             IFEP Boot PROM image (default: ${ROM_PATH})
  --cdrom <path>           Genera 8.3 ISO9660 CD-ROM (default: ${CDROM_PATH})
  --network <addr>         Primary network address for Disk Restore (default: ${NETWORK_ADDR})
  --paging-blocks <N>      Override :Paging Space <N> blocks in Disk Restore
  --standalone <yes|no>    Configure :Standalone Site (default: ${STANDALONE})
  --with-lmfs              Also boot Genera 8.3, create local LMFS, copy SYS:SITE;
                           and standalone namespace files, configure CD-ROM SYS: host,
                           and fix Local.boot standalone namespace path
  --lmfs-blocks <N>        Explicit LMFS partition size in FEP blocks (implies --with-lmfs)
  --no-verify              Skip Stage 3 standalone read-only auto-boot verification
  --out-dir <dir>          Directory for emulator logs and .ppm stage screenshots
  --keep-logs              Keep temporary --out-dir artifacts on success
  --rebuild                Force rebuild of ivory-xl1200 and ivory-fep-convert
  --timeout <sec>          Timeout in seconds for Disk Restore (default: ${RESTORE_TIMEOUT_S})
  -h, --help               Show this help message

Examples:
  # Create a fresh 512 MiB disk with Genera 8.3 installed via Disk Restore:
  $(basename "$0") --disk emu/disks/genera83.raw --size-mb 512

  # Full install including local LMFS, Standalone site, and CD-ROM SYS: host:
  $(basename "$0") --disk emu/disks/genera83.raw --size-mb 512 --with-lmfs
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help)
            print_help
            exit 0
            ;;
        --disk)
            [[ $# -ge 2 ]] || { echo "error: --disk requires a path" >&2; exit 1; }
            DISK_PATH="$2"
            shift 2
            ;;
        --size-mb)
            [[ $# -ge 2 ]] || { echo "error: --size-mb requires an integer" >&2; exit 1; }
            SIZE_MB="$2"
            shift 2
            ;;
        --force)
            FORCE=1
            shift
            ;;
        --rom)
            [[ $# -ge 2 ]] || { echo "error: --rom requires a path" >&2; exit 1; }
            ROM_PATH="$2"
            shift 2
            ;;
        --cdrom)
            [[ $# -ge 2 ]] || { echo "error: --cdrom requires a path" >&2; exit 1; }
            CDROM_PATH="$2"
            shift 2
            ;;
        --network)
            [[ $# -ge 2 ]] || { echo "error: --network requires an address" >&2; exit 1; }
            NETWORK_ADDR="$2"
            shift 2
            ;;
        --paging-blocks)
            [[ $# -ge 2 ]] || { echo "error: --paging-blocks requires an integer" >&2; exit 1; }
            PAGING_BLOCKS="$2"
            shift 2
            ;;
        --standalone)
            [[ $# -ge 2 ]] || { echo "error: --standalone requires yes or no" >&2; exit 1; }
            STANDALONE="$(printf '%s' "$2" | tr '[:upper:]' '[:lower:]')"
            shift 2
            ;;
        --with-lmfs)
            WITH_LMFS=1
            shift
            ;;
        --lmfs-blocks)
            [[ $# -ge 2 ]] || { echo "error: --lmfs-blocks requires an integer" >&2; exit 1; }
            LMFS_BLOCKS="$2"
            WITH_LMFS=1
            shift 2
            ;;
        --no-verify)
            VERIFY=0
            shift
            ;;
        --out-dir)
            [[ $# -ge 2 ]] || { echo "error: --out-dir requires a directory" >&2; exit 1; }
            OUT_DIR="$2"
            OUT_DIR_EXPLICIT=1
            KEEP_LOGS=1
            shift 2
            ;;
        --keep-logs)
            KEEP_LOGS=1
            shift
            ;;
        --rebuild)
            REBUILD=1
            shift
            ;;
        --timeout)
            [[ $# -ge 2 ]] || { echo "error: --timeout requires an integer" >&2; exit 1; }
            RESTORE_TIMEOUT_S="$2"
            shift 2
            ;;
        *)
            echo "error: unknown option '$1'" >&2
            print_help >&2
            exit 1
            ;;
    esac
done

if ! [[ "${SIZE_MB}" =~ ^[0-9]+$ ]] || (( SIZE_MB < 200 || SIZE_MB > 16384 )); then
    echo "error: --size-mb must be an integer between 200 and 16384 (got '${SIZE_MB}')" >&2
    exit 1
fi
if [[ "${STANDALONE}" != "yes" && "${STANDALONE}" != "no" ]]; then
    echo "error: --standalone must be 'yes' or 'no' (got '${STANDALONE}')" >&2
    exit 1
fi
if [[ -n "${PAGING_BLOCKS}" ]] && { ! [[ "${PAGING_BLOCKS}" =~ ^[0-9]+$ ]] || (( PAGING_BLOCKS < 1000 )); }; then
    echo "error: --paging-blocks must be an integer >= 1000 (got '${PAGING_BLOCKS}')" >&2
    exit 1
fi
if ! [[ "${RESTORE_TIMEOUT_S}" =~ ^[0-9]+$ ]] || (( RESTORE_TIMEOUT_S < 60 )); then
    echo "error: --timeout must be an integer >= 60 (got '${RESTORE_TIMEOUT_S}')" >&2
    exit 1
fi

TOTAL_DISK_BLOCKS=$(( (SIZE_MB * 1024 * 1024 / 1280) / 16 * 16 ))
PAGING_TOTAL="${PAGING_BLOCKS:-100000}"
USED_BLOCKS_EST=$(( 46000 + PAGING_TOTAL ))
FREE_BLOCKS_EST=$(( TOTAL_DISK_BLOCKS - USED_BLOCKS_EST ))

if (( WITH_LMFS == 1 )); then
    if [[ -z "${LMFS_BLOCKS}" ]]; then
        if (( SIZE_MB >= 384 )); then
            LMFS_BLOCKS="64000"
        else
            LMFS_BLOCKS="32000"
        fi
    fi
    if ! [[ "${LMFS_BLOCKS}" =~ ^[0-9]+$ ]] || (( LMFS_BLOCKS < 4000 )); then
        echo "error: --lmfs-blocks must be an integer >= 4000 (got '${LMFS_BLOCKS}')" >&2
        exit 1
    fi
    if (( LMFS_BLOCKS > FREE_BLOCKS_EST - 10000 )); then
        echo "error: --lmfs-blocks ${LMFS_BLOCKS} exceeds estimated free space (~${FREE_BLOCKS_EST} blocks, keeping 10000 block margin)" >&2
        exit 1
    fi
fi

if [[ -e "${DISK_PATH}" && "${FORCE}" -ne 1 ]]; then
    echo "error: target disk already exists: ${DISK_PATH} (pass --force to overwrite)" >&2
    exit 1
fi
if [[ ! -f "${ROM_PATH}" ]]; then
    echo "error: Symbolics IFEP 3.30 Device PROM not found: ${ROM_PATH}" >&2
    echo "       Pass --rom <path/to/fep330/rom.dump> (required for automated Disk Restore menus; bundled prom/custom-rom.dump is for normal boot)." >&2
    exit 1
fi
if [[ ! -f "${CDROM_PATH}" ]]; then
    echo "error: Genera 8.3 CD-ROM ISO not found: ${CDROM_PATH}" >&2
    exit 1
fi
if [[ ! -x "${CTL_BIN}" ]]; then
    echo "error: control helper not found or not executable: ${CTL_BIN}" >&2
    exit 1
fi
if ! command -v python3 >/dev/null 2>&1; then
    echo "error: python3 is required for FEPFS verification" >&2
    exit 1
fi

run_in_env() {
    if [[ -n "${IN_NIX_SHELL:-}" ]] || ! command -v nix >/dev/null 2>&1 || [[ ! -f "${REPO_ROOT}/flake.nix" ]]; then
        "$@"
    else
        nix develop "${REPO_ROOT}" --command "$@"
    fi
}

if (( REBUILD == 1 )) || [[ ! -x "${EMU_BIN}" || ! -x "${CONVERT_BIN}" ]]; then
    if [[ ! -d "${EMU_DIR}" ]]; then
        echo "error: emulator binaries not found (${EMU_BIN} / ${CONVERT_BIN}) and no source tree at ${EMU_DIR}" >&2
        exit 1
    fi
    echo "Building XL1200 emulator and converter..."
    run_in_env make -C "${EMU_DIR}" all
fi

if [[ -z "${OUT_DIR}" ]]; then
    OUT_DIR="/tmp/genera-8-3-install-$$"
fi
mkdir -p "${OUT_DIR}" "$(dirname "${DISK_PATH}")"

TMP_DISK="${DISK_PATH}.installing.$$"
SOCK="/tmp/genera-install-$$.sock"
EMU_PID=""
INSTALL_DONE=0
LAST_STATE_LINE=""

cleanup() {
    local rc=$?
    set +e
    if [[ -n "${EMU_PID}" ]] && kill -0 "${EMU_PID}" 2>/dev/null; then
        if [[ -S "${SOCK}" ]]; then
            "${CTL_BIN}" --sock "${SOCK}" quit >/dev/null 2>&1 || true
            for _ in $(seq 1 25); do
                kill -0 "${EMU_PID}" 2>/dev/null || break
                sleep 0.2
            done
        fi
        if kill -0 "${EMU_PID}" 2>/dev/null; then
            kill "${EMU_PID}" 2>/dev/null || true
            for _ in $(seq 1 15); do
                kill -0 "${EMU_PID}" 2>/dev/null || break
                sleep 0.2
            done
        fi
        if kill -0 "${EMU_PID}" 2>/dev/null; then
            kill -9 "${EMU_PID}" 2>/dev/null || true
        fi
        wait "${EMU_PID}" 2>/dev/null || true
    fi
    rm -f "${SOCK}"
    if (( INSTALL_DONE == 0 )); then
        rm -f "${TMP_DISK}"
    fi
    if (( rc == 0 && KEEP_LOGS == 0 && OUT_DIR_EXPLICIT == 0 )); then
        rm -rf "${OUT_DIR}"
    fi
    exit "${rc}"
}
trap cleanup EXIT

ctl() {
    "${CTL_BIN}" --sock "${SOCK}" "$@"
}

extract_field() {
    local line="$1"
    local key="$2"
    printf '%s\n' "${line}" | awk -v k="${key}=" '{
        for (i = 1; i <= NF; i++) {
            if (index($i, k) == 1) {
                print substr($i, length(k) + 1);
                exit;
            }
        }
    }'
}

abort_with_diagnostics() {
    local stage="$1"
    local reason="$2"
    echo "FAIL [${stage}]: ${reason}" >&2
    if [[ -n "${EMU_PID}" ]] && kill -0 "${EMU_PID}" 2>/dev/null && [[ -S "${SOCK}" ]]; then
        echo "--- live state ---" >&2
        ctl state >&2 || true
        echo "--- live hw ---" >&2
        ctl hw >&2 || true
        ctl dump-panel "${OUT_DIR}/failure_${stage}.ppm" >/dev/null 2>&1 || true
        echo "  (captured failure panel: ${OUT_DIR}/failure_${stage}.ppm)" >&2
    fi
    exit 1
}

check_running() {
    local stage="$1"
    if ! kill -0 "${EMU_PID}" 2>/dev/null; then
        abort_with_diagnostics "${stage}" "emulator process (pid ${EMU_PID}) exited unexpectedly"
    fi
    local st_out st_line halted
    if ! st_out="$(ctl state 2>&1)"; then
        abort_with_diagnostics "${stage}" "failed to query state: ${st_out}"
    fi
    st_line="$(printf '%s\n' "${st_out}" | grep -E '^OK state ' | tail -n 1 || true)"
    if [[ -z "${st_line}" ]]; then
        abort_with_diagnostics "${stage}" "malformed state reply: ${st_out}"
    fi
    halted="$(extract_field "${st_line}" "halted" || true)"
    if [[ "${halted}" != "false" ]]; then
        abort_with_diagnostics "${stage}" "guest CPU halted (${st_line})"
    fi
    LAST_STATE_LINE="${st_line}"
}

start_emu() {
    local log_file="$1"
    shift
    rm -f "${SOCK}"
    "${EMU_BIN}" "$@" >"${log_file}" 2>&1 &
    EMU_PID="$!"

    for _ in $(seq 1 100); do
        if ! kill -0 "${EMU_PID}" 2>/dev/null; then
            echo "--- ${log_file} ---" >&2
            tail -n 40 "${log_file}" >&2 || true
            abort_with_diagnostics "startup" "emulator exited before debug socket became ready"
        fi
        if [[ -S "${SOCK}" ]] && ctl state >/dev/null 2>&1; then
            return 0
        fi
        sleep 0.2
    done
    abort_with_diagnostics "startup" "timed out waiting for debug socket ${SOCK}"
}

stop_emu() {
    if [[ -n "${EMU_PID}" ]] && kill -0 "${EMU_PID}" 2>/dev/null; then
        ctl quit >/dev/null 2>&1 || true
        wait "${EMU_PID}" || true
    fi
    EMU_PID=""
    rm -f "${SOCK}"
}

wait_settle() {
    local secs="$1"
    local stage="$2"
    local elapsed=0
    while (( elapsed < secs )); do
        sleep 1
        elapsed=$((elapsed + 1))
        check_running "${stage}"
    done
}

send_line() {
    local stage="$1"
    local text="$2"
    check_running "${stage}"
    ctl type "${text}" >/dev/null
    ctl key Return >/dev/null
}

dump_shot() {
    local stage="$1"
    local stem="$2"
    local ppm="${OUT_DIR}/${stem}.ppm"
    check_running "${stage}"
    local out
    out="$(ctl dump-panel "${ppm}")"
    printf '%s\n' "${out}" | grep -q '^OK dump-panel ' || \
        abort_with_diagnostics "${stage}" "dump-panel failed: ${out}"
    echo "  [shot] ${ppm}"
}

wait_vram_change_from() {
    local stage="$1"
    local old_hash="$2"
    local timeout_s="$3"
    local elapsed=0
    while (( elapsed < timeout_s * 5 )); do
        check_running "${stage}"
        local h
        h="$(extract_field "${LAST_STATE_LINE}" "vram_hash" || true)"
        if [[ -n "${h}" && "${h}" != "${old_hash}" ]]; then
            return 0
        fi
        sleep 0.2
        elapsed=$((elapsed + 1))
    done
    abort_with_diagnostics "${stage}" "VRAM did not change from ${old_hash} within ${timeout_s}s"
}

wait_for_prom_banner_and_space() {
    local stage="stage1-prom-menu"
    local elapsed=0
    local ready=0
    while (( elapsed < 30 )); do
        check_running "${stage}"
        local instr leds
        instr="$(extract_field "${LAST_STATE_LINE}" "instr" || true)"
        leds="$(extract_field "${LAST_STATE_LINE}" "leds" || true)"
        if [[ "${instr}" =~ ^[0-9]+$ ]] && (( instr > 2000000 )) && [[ "${leds}" == "0x00000004" ]]; then
            ready=1
            break
        fi
        sleep 0.2
        elapsed=$((elapsed + 1))
    done
    if (( ready == 0 )); then
        abort_with_diagnostics "${stage}" "Device PROM did not reach POST banner"
    fi

    # Allow ~1s into the 7s countdown so keyboard polling is active, then interrupt with Space.
    wait_settle 1 "${stage}"
    local h_before
    h_before="$(extract_field "${LAST_STATE_LINE}" "vram_hash" || true)"
    ctl key Space >/dev/null
    wait_vram_change_from "${stage}" "${h_before}" 10
    wait_settle 1 "${stage}"
}

wait_for_fep_prompt() {
    local stage="$1"
    local min_scsi="$2"
    local timeout_s="$3"
    local prev_scsi=""
    local prev_hash=""
    local stable=0
    local elapsed=0

    while (( elapsed < timeout_s )); do
        check_running "${stage}"
        local pc scsi_act vhash
        pc="$(extract_field "${LAST_STATE_LINE}" "pc" || true)"
        scsi_act="$(extract_field "${LAST_STATE_LINE}" "scsi_act" || true)"
        vhash="$(extract_field "${LAST_STATE_LINE}" "vram_hash" || true)"

        if [[ "${pc}" =~ ^(EVEN|ODD):0xF80[12][0-9A-F]{4}$ ]] && \
           [[ "${scsi_act}" =~ ^[0-9]+$ ]] && (( scsi_act >= min_scsi )); then
            if [[ "${scsi_act}" == "${prev_scsi}" && "${vhash}" == "${prev_hash}" ]]; then
                stable=$((stable + 1))
                if (( stable >= 3 )); then
                    echo "  [fep] Prompt ready (${LAST_STATE_LINE})"
                    return 0
                fi
            else
                stable=0
            fi
        else
            stable=0
        fi
        prev_scsi="${scsi_act}"
        prev_hash="${vhash}"
        sleep 1
        elapsed=$((elapsed + 1))
    done
    abort_with_diagnostics "${stage}" "timed out after ${timeout_s}s waiting for FEP Command: prompt (last: ${LAST_STATE_LINE})"
}

wait_for_genera_login() {
    local stage="stage2-genera-boot"
    local timeout_s="${1:-240}"
    local elapsed=0
    local saw_run=0
    local prev_scsi=0
    local stable=0

    while (( elapsed < timeout_s )); do
        check_running "${stage}"
        local hw_out merlin_line run_light run_seen scsi_act
        hw_out="$(ctl hw)"
        merlin_line="$(printf '%s\n' "${hw_out}" | grep -E '^  merlin  :' | tail -n 1 || true)"
        run_light="$(extract_field "${merlin_line}" "run_light" || true)"
        run_seen="$(extract_field "${merlin_line}" "run_seen" || true)"
        scsi_act="$(extract_field "${LAST_STATE_LINE}" "scsi_act" || true)"

        if [[ "${run_seen}" == "1" || "${run_light}" == "1" ]]; then
            saw_run=1
        fi

        if (( saw_run == 1 )) && [[ "${scsi_act}" =~ ^[0-9]+$ ]] && (( scsi_act > 100 )); then
            if (( scsi_act == prev_scsi )); then
                stable=$((stable + 1))
                if (( stable >= 5 )); then
                    echo "  [genera] Genera 8.3 cold-booted (${merlin_line})"
                    wait_settle 4 "${stage}"
                    return 0
                fi
            else
                stable=0
            fi
        else
            stable=0
        fi
        prev_scsi="${scsi_act:-0}"
        if (( elapsed > 0 && elapsed % 15 == 0 )); then
            echo "  [genera] ${elapsed}s: ${LAST_STATE_LINE}"
        fi
        sleep 1
        elapsed=$((elapsed + 1))
    done
    abort_with_diagnostics "${stage}" "timed out waiting for Genera 8.3 cold boot"
}

wait_scsi_settle() {
    local stage="$1"
    local min_delta="$2"
    local stable_needed="$3"
    local timeout_s="$4"
    local base_scsi="$5"

    local prev_scsi=""
    local prev_hash=""
    local stable=0
    local elapsed=0

    while (( elapsed < timeout_s )); do
        check_running "${stage}"
        local scsi_act vhash
        scsi_act="$(extract_field "${LAST_STATE_LINE}" "scsi_act" || true)"
        vhash="$(extract_field "${LAST_STATE_LINE}" "vram_hash" || true)"

        if [[ "${scsi_act}" =~ ^[0-9]+$ ]] && (( scsi_act >= base_scsi + min_delta )); then
            if [[ "${scsi_act}" == "${prev_scsi}" && "${vhash}" == "${prev_hash}" ]]; then
                stable=$((stable + 1))
                if (( stable >= stable_needed )); then
                    return 0
                fi
            else
                stable=0
            fi
        else
            stable=0
        fi
        prev_scsi="${scsi_act}"
        prev_hash="${vhash}"
        if (( elapsed > 0 && elapsed % 20 == 0 )); then
            echo "  [${stage}] ${elapsed}s: scsi_act=${scsi_act} ${LAST_STATE_LINE}"
        fi
        sleep 2
        elapsed=$((elapsed + 2))
    done
    abort_with_diagnostics "${stage}" "timed out after ${timeout_s}s (last: ${LAST_STATE_LINE})"
}

# In Genera Lisp, the who-line clock/idle status updates vram_hash continuously,
# so wait on SCSI activity + hardware process run-light (Merlin LED bit 1, U1) == 0.
wait_genera_cmd_idle() {
    local stage="$1"
    local min_delta="$2"
    local stable_needed="$3"
    local timeout_s="$4"
    local base_scsi="$5"

    local prev_scsi=""
    local stable=0
    local elapsed=0

    while (( elapsed < timeout_s )); do
        check_running "${stage}"
        local scsi_act leds_hex run_bit
        scsi_act="$(extract_field "${LAST_STATE_LINE}" "scsi_act" || true)"
        leds_hex="$(extract_field "${LAST_STATE_LINE}" "leds" || true)"
        run_bit=$(( (${leds_hex:-0} & 2) ))

        if [[ "${scsi_act}" =~ ^[0-9]+$ ]] && (( scsi_act >= base_scsi + min_delta )); then
            if [[ "${scsi_act}" == "${prev_scsi}" ]] && (( run_bit == 0 )); then
                stable=$((stable + 1))
                if (( stable >= stable_needed )); then
                    return 0
                fi
            else
                stable=0
            fi
        else
            stable=0
        fi
        prev_scsi="${scsi_act}"
        if (( elapsed > 0 && elapsed % 20 == 0 )); then
            echo "  [${stage}] ${elapsed}s: scsi_act=${scsi_act} run=${run_bit} ${LAST_STATE_LINE}"
        fi
        sleep 2
        elapsed=$((elapsed + 2))
    done
    abort_with_diagnostics "${stage}" "timed out after ${timeout_s}s (last: ${LAST_STATE_LINE})"
}

verify_fepfs_python() {
    local disk="$1"
    local check_lmfs="$2"
    python3 - "${disk}" "${check_lmfs}" <<'PY'
import struct, sys

disk_path = sys.argv[1]
check_lmfs = sys.argv[2] == "1"

with open(disk_path, "rb") as f:
    f.seek(0)
    labl = f.read(1280)
    if labl[:4] != b"LABL":
        raise SystemExit(f"bad LABL magic: {labl[:4]!r}")
    fep_dpn = struct.unpack_from("<I", labl, 53 * 4)[0]
    if fep_dpn == 0:
        raise SystemExit("LABL fep_dpn is 0 (kernel not installed)")

    f.seek(64 * 1280)
    fepd = f.read(1280)
    if fepd[:4] != b"FEPD":
        raise SystemExit(f"bad FEPD magic: {fepd[:4]!r}")
    nentries = struct.unpack_from("<I", fepd, 13 * 4)[0]
    entries = {}
    for idx in range(nentries):
        off = 56 + idx * 44
        if off + 44 > 1280:
            break
        name = fepd[off:off + 32].split(b"\x00", 1)[0].decode("ascii", "replace").upper()
        ftype = fepd[off + 32:off + 36].split(b"\x00", 1)[0].decode("ascii", "replace").upper()
        ver, hdr_dpn = struct.unpack_from("<II", fepd, off + 36)
        entries[f"{name}.{ftype}"] = (ver, hdr_dpn)

required = [
    "I328-KERNEL.FEP",
    "I328-INFO.FLOD",
    "I328-LISP.FLOD",
    "I328-LOADERS.FLOD",
    "I328-DEBUG.FLOD",
    "I328-DISK.FLOD",
    "I328-TESTS.FLOD",
    "NETBOOT-CORE-FROM-GENERA-8-3.ILOD",
    "GENERA-8-3.ILOD",
    "PAGING-1.PAGE",
    "HELLO.BOOT",
    "I328.BOOT",
    "LOCAL.BOOT",
    "BOOT.BOOT",
]
missing = [r for r in required if r not in entries]
if missing:
    raise SystemExit(f"missing FEPFS entries after Disk Restore: {missing} (found: {sorted(entries)})")

if check_lmfs:
    for req in ("LMFS.FILE", "FSPT.FSPT"):
        if req not in entries:
            raise SystemExit(f"missing LMFS metadata entry '{req}' (found: {sorted(entries)})")

print(f"FEPFS verified: fep_dpn={fep_dpn}, {len(entries)} entries ({', '.join(sorted(entries))})")
PY
}

echo "=== Symbolics Genera 8.3 Unattended CD-ROM Installer ==="
echo "  target_disk : ${DISK_PATH} (${SIZE_MB} MiB)"
echo "  rom         : ${ROM_PATH}"
echo "  cdrom       : ${CDROM_PATH}"
echo "  network     : ${NETWORK_ADDR}"
echo "  standalone  : ${STANDALONE}"
echo "  with_lmfs   : ${WITH_LMFS}${LMFS_BLOCKS:+ (${LMFS_BLOCKS} blocks)}"
echo "  out_dir     : ${OUT_DIR}"
echo "=========================================================="

echo "=== Preflight: Creating empty XL1200 Initial FEPFS disk ==="
"${CONVERT_BIN}" --create-fepfs "${TMP_DISK}" --size-mb "${SIZE_MB}"

# ------------------------------------------------------------------------------
# Stage 1: Boot CD-ROM IFEP Kernel & run Disk Restore
# ------------------------------------------------------------------------------
echo "=== Stage 1: Booting CD-ROM IFEP Kernel and running Disk Restore ==="
start_emu "${OUT_DIR}/stage1.log" \
    --headless \
    --rom "${ROM_PATH}" \
    --disk-rw "${TMP_DISK}" \
    --cdrom "${CDROM_PATH}" \
    --clock realtime \
    --no-idle-yield \
    --debug-sock "${SOCK}"

wait_for_prom_banner_and_space

h="$(extract_field "${LAST_STATE_LINE}" "vram_hash" || true)"
send_line "stage1-choice-1" "1"
wait_vram_change_from "stage1-choice-1" "${h}" 15
wait_settle 1 "stage1-choice-1-settle"

h="$(extract_field "${LAST_STATE_LINE}" "vram_hash" || true)"
send_line "stage1-scsi-4" "4"
wait_vram_change_from "stage1-scsi-4" "${h}" 15
wait_settle 2 "stage1-scsi-4-probe"

h="$(extract_field "${LAST_STATE_LINE}" "vram_hash" || true)"
send_line "stage1-confirm-1" "Y"
wait_vram_change_from "stage1-confirm-1" "${h}" 15
wait_settle 1 "stage1-confirm-1-settle"

send_line "stage1-confirm-2" "Y"
wait_for_fep_prompt "stage1-cdrom-fep" 20 60
dump_shot "stage1-cdrom-fep" "01_cdrom_fep_prompt"

PRE_SCSI="$(extract_field "${LAST_STATE_LINE}" "scsi_act" || true)"
RESTORE_CMD="Disk Restore 7 \"${NETWORK_ADDR}\" :Source CART11: :Query No"
if [[ -n "${PAGING_BLOCKS}" ]]; then
    RESTORE_CMD="${RESTORE_CMD} :Paging Space ${PAGING_BLOCKS}"
fi
if [[ "${STANDALONE}" == "no" ]]; then
    RESTORE_CMD="${RESTORE_CMD} :Standalone Site No"
fi

echo "  [restore] Running: ${RESTORE_CMD}"
send_line "stage1-disk-restore" "${RESTORE_CMD}"

wait_scsi_settle "stage1-disk-restore" 500 3 "${RESTORE_TIMEOUT_S}" "${PRE_SCSI}"
echo "  [restore] Disk Restore completed (${LAST_STATE_LINE})"

send_line "stage1-show-dir" "Show Directory FEP7:"
wait_settle 4 "stage1-show-dir"
dump_shot "stage1-post-restore" "02_post_disk_restore"

send_line "stage1-shutdown" "Shutdown"
wait_settle 1 "stage1-shutdown"
stop_emu

verify_fepfs_python "${TMP_DISK}" "0"

# ------------------------------------------------------------------------------
# Stage 2 (Optional): Create Local LMFS, Copy SYS:SITE; & Fix Standalone Config
# ------------------------------------------------------------------------------
if (( WITH_LMFS == 1 )); then
    echo "=== Stage 2: Creating LMFS (${LMFS_BLOCKS} blocks) & configuring SYS:/Standalone ==="
    start_emu "${OUT_DIR}/stage2.log" \
        --headless \
        --rom "${ROM_PATH}" \
        --disk-rw "${TMP_DISK}" \
        --cdrom "${CDROM_PATH}" \
        --clock realtime \
        --no-idle-yield \
        --debug-sock "${SOCK}"

    wait_for_fep_prompt "stage2-fep-boot" 50 60
    send_line "stage2-hello" "Hello"
    wait_settle 3 "stage2-hello"
    send_line "stage2-load-world" "Load World"
    wait_settle 4 "stage2-load-world"
    send_line "stage2-start" "Start"

    wait_for_genera_login 240
    dump_shot "stage2-genera-time-prompt" "03_genera_time_prompt"

    # Unpatched CD-ROM Genera-8-3.ilod.1 prompts for date/time when host RTC year >= 2000
    NOW_DATE="$(date '+%m/%d/%Y %H:%M:%S')"
    echo "  [genera] Answering date/time prompt (${NOW_DATE})..."
    send_line "stage2-date-time" "${NOW_DATE}"
    wait_settle 15 "stage2-after-date-time"
    dump_shot "stage2-genera-login" "03b_genera_login"

    send_line "stage2-login" "Login Lisp-Machine"
    wait_settle 5 "stage2-login"

    echo "  [lmfs] Allocating and initializing FEP7:>lmfs.file.1 (${LMFS_BLOCKS} blocks)..."
    PRE_SCSI="$(extract_field "${LAST_STATE_LINE}" "scsi_act" || true)"
    LMFS_LISP="(progn (with-open-file (f \"FEP7:>lmfs.file.1\" :direction :block) (send f :allocate ${LMFS_BLOCKS}) (si:using-resource (a si:disk-array) (send f :block-out 0 1 a))) (lmfs::make-initial-hierarchy (lmfs::init-any-file-part \"FEP7:>lmfs.file.1\")) (send (fs:make-pathname :host net:*local-host* :directory :root) :create-directory))"
    send_line "stage2-init-lmfs" "${LMFS_LISP}"
    wait_genera_cmd_idle "stage2-init-lmfs" 50 3 300 "${PRE_SCSI}"

    echo "  [sys] Creating SYS:SITE; and standalone-site directories & copying CD-ROM templates..."
    PRE_SCSI="$(extract_field "${LAST_STATE_LINE}" "scsi_act" || true)"
    SYS_SETUP_LISP="(progn (dolist (d '(\"LOCAL:>sys>\" \"LOCAL:>sys>site>\" \"LOCAL:>sys>standalone-site>\" \"LOCAL:>sys>standalone-site>XL1200>\")) (ignore-errors (fs:create-directory d))) (dolist (pair '((\"LOCAL|CDROM4:>SYS>SITE>*.*;*\" \"LOCAL:>sys>site>\") (\"LOCAL|CDROM4:>SYS>STANDALONE_SITE>XL1200>*.*;*\" \"LOCAL:>sys>standalone-site>XL1200>\"))) (dolist (e (cdr (fs:directory-list (first pair)))) (when (first e) (let* ((src (first e)) (dst (fs:merge-pathnames (fs:parse-pathname (second pair)) (make-pathname :name (send src :name) :type (send src :type) :version :newest)))) (zl:copyf src dst :create-directories t :if-exists :new-version))))) (unless (probe-file \"LOCAL:>sys>standalone-site>XL1200>standalone-namespace-changes.text\") (with-open-file (c \"LOCAL:>sys>standalone-site>XL1200>standalone-namespace-changes.text\" :direction :output :if-exists :new-version) (format c \"TIMESTAMP 1~%\"))) (with-open-file (s \"LOCAL:>sys>site>sys.translations\" :direction :output :if-exists :new-version) (format s \";;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER -*-~%(fs:set-logical-pathname-host ~S :translations '~S)~%\" \"SYS\" '((\"sys:**;*.*.*\" \"LOCAL|CDROM4:>SYS>**>*.*;*\")))))"
    send_line "stage2-copy-sys" "${SYS_SETUP_LISP}"
    wait_genera_cmd_idle "stage2-copy-sys" 10 3 300 "${PRE_SCSI}"

    if [[ "${STANDALONE}" == "yes" ]]; then
        echo "  [boot] Updating FEP7:>Local.boot for CD-ROM standalone-namespace path..."
        LOCAL_BOOT_LISP="(with-open-file (s \"FEP7:>Local.boot\" :direction :output :if-exists :new-version) (format s \"Declare Paging Files Paging-1,Paging-2~%Set Network Address ${NETWORK_ADDR}~%Set Boot Options :Site Name Standalone :Namespace Descriptor File LOCAL:>sys>standalone-site>XL1200>standalone-namespace.text~%Set Boot Options :IDS Enable~%\"))"
        send_line "stage2-local-boot" "${LOCAL_BOOT_LISP}"
        wait_settle 3 "stage2-local-boot"
    fi

    echo "  [lmfs] Flushing LMFS free buffer and halting cleanly..."
    send_line "stage2-shutwarm" "(lmfs:shutwarm)"
    wait_settle 3 "stage2-shutwarm"
    send_line "stage2-logout" "Logout"
    wait_settle 3 "stage2-logout"
    dump_shot "stage2-post-lmfs" "04_post_lmfs"

    send_line "stage2-halt" "Halt Machine :Query No"
    wait_settle 3 "stage2-halt"
    stop_emu

    verify_fepfs_python "${TMP_DISK}" "1"
fi

# ------------------------------------------------------------------------------
# Stage 3 (Default): Verify Standalone Auto-Boot Without CD-ROM
# ------------------------------------------------------------------------------
if (( VERIFY == 1 )); then
    echo "=== Stage 3: Verifying standalone auto-boot without CD-ROM ==="
    start_emu "${OUT_DIR}/stage3.log" \
        --headless \
        --rom "${ROM_PATH}" \
        --disk "${TMP_DISK}" \
        --clock realtime \
        --no-idle-yield \
        --debug-sock "${SOCK}"

    wait_for_fep_prompt "stage3-standalone-fep" 50 60
    send_line "stage3-hello" "Hello"
    wait_settle 3 "stage3-hello"
    send_line "stage3-show-dir" "Show Directory FEP7:"
    wait_settle 3 "stage3-show-dir"
    dump_shot "stage3-verify-fep" "05_verify_standalone_fep"
    stop_emu
fi

mv -f "${TMP_DISK}" "${DISK_PATH}"
INSTALL_DONE=1

echo ""
echo "=== Genera 8.3 Fresh Installation Complete ==="
echo "  Installed disk : ${DISK_PATH}"
if (( KEEP_LOGS == 1 )); then
    echo "  Logs & shots   : ${OUT_DIR}"
fi
echo "  Next steps:"
echo "    \"${EMU_BIN}\" --rom \"${ROM_PATH}\" --disk-overlay \"${DISK_PATH}\" --autostart"
echo "=============================================="

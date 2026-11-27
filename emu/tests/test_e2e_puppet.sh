#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# End-to-end hardware puppet regression test suite for XL1200 emulator.
# Runs unmodified FEP 3.30 Boot PROM (115988-e.bin + 115989-e.bin or rom.dump) in --headless mode with zero
# synthetic guest code.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
EMU_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
REPO_ROOT="$(cd "${EMU_DIR}/.." && pwd)"

EMU_BIN="${EMU_BIN:-${EMU_DIR}/build/ivory-xl1200}"
CONVERT_BIN="${CONVERT_BIN:-${EMU_DIR}/build/ivory-fep-convert}"
ROM_DIR="${IVORY_FEP_ROM_DIR:-${REPO_ROOT}/ivory-fep-roms/fep330}"
CDROM_PATH="${CDROM_PATH:-${REPO_ROOT}/macivory/macivory_cdrom.iso}"

HEADLESS_ARGS=(--headless)
if [[ "${XL1200_SHOW_GUI:-0}" == "1" ]]; then
    HEADLESS_ARGS=()
fi

if [[ ! -x "${EMU_BIN}" ]]; then
    echo "FAIL: emulator binary not found or not executable: ${EMU_BIN}" >&2
    exit 1
fi

ROM_ARGS=()
if [[ -n "${ROM_PATH:-}" ]]; then
    if [[ ! -f "${ROM_PATH}" ]]; then
        echo "SKIP: authentic Boot PROM not found at ROM_PATH=${ROM_PATH} (supply your own 115988/115989 .bin or rom.dump; see README.md)"
        exit 77
    fi
    ROM_ARGS=(--rom "${ROM_PATH}")
    if [[ -n "${ROM_HI_PATH:-}" ]]; then
        ROM_ARGS+=(--rom-hi "${ROM_HI_PATH}")
    fi
elif [[ -f "${ROM_DIR}/115988-e.bin" && -f "${ROM_DIR}/115989-e.bin" ]]; then
    ROM_ARGS=(--rom "${ROM_DIR}/115988-e.bin" --rom-hi "${ROM_DIR}/115989-e.bin")
elif [[ -f "${ROM_DIR}/rom.dump" ]]; then
    ROM_ARGS=(--rom "${ROM_DIR}/rom.dump")
else
    echo "SKIP: authentic FEP 3.30 Boot PROM not found in ${ROM_DIR} (supply 115988-e.bin + 115989-e.bin or rom.dump; see README.md)"
    exit 77
fi

extract_field() {
    local line="$1"
    local key="$2"
    printf '%s\n' "${line}" | awk -v k="${key}=" '
        {
            for (i = 1; i <= NF; i++) {
                if (index($i, k) == 1) {
                    print substr($i, length(k) + 1)
                    exit 0
                }
            }
            exit 1
        }
    '
}

fail_with_output() {
    local check="$1"
    local msg="$2"
    local out="$3"
    echo "FAIL [${check}]: ${msg}" >&2
    echo "--- emulator output ---" >&2
    printf '%s\n' "${out}" >&2
    echo "-----------------------" >&2
    exit 1
}

# ==============================================================================
# Check 1: Unattended boot past ESDI disk controller initialization
# (At 4 MIPS / IVORY_INSTRS_PER_US=4U, 45M steps = 11.25s simulated time,
#  clearing FEP Device PROM's ~7s auto-boot countdown.)
# ==============================================================================
echo "=== E2E Check 1: Unattended boot past ESDI init (45M steps) ==="
OUT1="$("${EMU_BIN}" \
    "${ROM_ARGS[@]}" \
    ${HEADLESS_ARGS[@]+"${HEADLESS_ARGS[@]}"} \
    --puppet "step 45000000; state")"

STATE1="$(printf '%s\n' "${OUT1}" | grep -E '^OK state ' | tail -n 1 || true)"
if [[ -z "${STATE1}" ]]; then
    fail_with_output "Check 1" "missing 'OK state' line" "${OUT1}"
fi

HALTED1="$(extract_field "${STATE1}" "halted" || true)"
LEDS1="$(extract_field "${STATE1}" "leds" || true)"
NONBG1="$(extract_field "${STATE1}" "vram_nonbg" || true)"
INSTR1="$(extract_field "${STATE1}" "instr" || true)"

if [[ "${HALTED1}" != "false" ]]; then
    fail_with_output "Check 1" "expected halted=false, got '${HALTED1}'" "${OUT1}"
fi
if [[ "${LEDS1}" != "0x00000004" ]]; then
    fail_with_output "Check 1" "expected leds=0x00000004, got '${LEDS1}'" "${OUT1}"
fi
if ! [[ "${NONBG1}" =~ ^[0-9]+$ ]] || (( NONBG1 <= 2000 )); then
    fail_with_output "Check 1" "expected vram_nonbg > 2000, got '${NONBG1}'" "${OUT1}"
fi
if ! [[ "${INSTR1}" =~ ^[0-9]+$ ]] || (( INSTR1 < 45000000 )); then
    fail_with_output "Check 1" "expected instr >= 45000000, got '${INSTR1}'" "${OUT1}"
fi
echo "PASS [Check 1]: instr=${INSTR1} leds=${LEDS1} vram_nonbg=${NONBG1} halted=${HALTED1}"

# ==============================================================================
# Check 2: Interactive Device PROM menu via authentic SLB + 8237 DMA
# ==============================================================================
echo "=== E2E Check 2: Interactive Device PROM menu (SLB + 8237 RX DMA) ==="
OUT2="$("${EMU_BIN}" \
    "${ROM_ARGS[@]}" \
    ${HEADLESS_ARGS[@]+"${HEADLESS_ARGS[@]}"} \
    --puppet 'step 3100000; key Space; wait-vram 1000000 50000; state; type 0\r; wait-vram 20000000 50000; state')"

WAIT_LINES="$(printf '%s\n' "${OUT2}" | grep -E '^OK wait-vram ' || true)"
WAIT_COUNT="$(printf '%s\n' "${WAIT_LINES}" | grep -c '^OK wait-vram ' || true)"
if (( WAIT_COUNT != 2 )); then
    fail_with_output "Check 2" "expected 2 'OK wait-vram' lines, got ${WAIT_COUNT}" "${OUT2}"
fi

WAIT2_1="$(printf '%s\n' "${WAIT_LINES}" | sed -n '1p')"
WAIT2_2="$(printf '%s\n' "${WAIT_LINES}" | sed -n '2p')"

CHANGED2_1="$(extract_field "${WAIT2_1}" "changed" || true)"
CHANGED2_2="$(extract_field "${WAIT2_2}" "changed" || true)"
if [[ "${CHANGED2_1}" != "true" ]]; then
    fail_with_output "Check 2" "first wait-vram expected changed=true, got '${CHANGED2_1}'" "${OUT2}"
fi
if [[ "${CHANGED2_2}" != "true" ]]; then
    fail_with_output "Check 2" "second wait-vram expected changed=true, got '${CHANGED2_2}'" "${OUT2}"
fi

STATE_LINES="$(printf '%s\n' "${OUT2}" | grep -E '^OK state ' || true)"
STATE_COUNT="$(printf '%s\n' "${STATE_LINES}" | grep -c '^OK state ' || true)"
if (( STATE_COUNT != 2 )); then
    fail_with_output "Check 2" "expected 2 'OK state' lines, got ${STATE_COUNT}" "${OUT2}"
fi

STATE2_1="$(printf '%s\n' "${STATE_LINES}" | sed -n '1p')"
STATE2_2="$(printf '%s\n' "${STATE_LINES}" | sed -n '2p')"

STEP2_LINE="$(printf '%s\n' "${OUT2}" | grep -E '^OK step ' | head -n 1 || true)"
NONBG2_PRE="$(extract_field "${STEP2_LINE}" "vram_nonbg" || true)"
NONBG2_1="$(extract_field "${STATE2_1}" "vram_nonbg" || true)"
NONBG2_2="$(extract_field "${STATE2_2}" "vram_nonbg" || true)"
HASH2_1="$(extract_field "${STATE2_1}" "vram_hash" || true)"
HASH2_2="$(extract_field "${STATE2_2}" "vram_hash" || true)"
HALTED2_1="$(extract_field "${STATE2_1}" "halted" || true)"
HALTED2_2="$(extract_field "${STATE2_2}" "halted" || true)"
LEDS2_1="$(extract_field "${STATE2_1}" "leds" || true)"
LEDS2_2="$(extract_field "${STATE2_2}" "leds" || true)"

if [[ "${HALTED2_1}" != "false" || "${HALTED2_2}" != "false" ]]; then
    fail_with_output "Check 2" "expected halted=false on both states, got '${HALTED2_1}', '${HALTED2_2}'" "${OUT2}"
fi
if [[ "${LEDS2_1}" != "0x00000004" || "${LEDS2_2}" != "0x00000004" ]]; then
    fail_with_output "Check 2" "expected leds=0x00000004 on both states, got '${LEDS2_1}', '${LEDS2_2}'" "${OUT2}"
fi
if ! [[ "${NONBG2_PRE}" =~ ^[0-9]+$ && "${NONBG2_1}" =~ ^[0-9]+$ && "${NONBG2_2}" =~ ^[0-9]+$ ]]; then
    fail_with_output "Check 2" "invalid vram_nonbg values: pre='${NONBG2_PRE}' menu='${NONBG2_1}' choice0='${NONBG2_2}'" "${OUT2}"
fi
if (( NONBG2_1 <= NONBG2_PRE )); then
    fail_with_output "Check 2" "expected menu vram_nonbg (${NONBG2_1}) > pre-menu (${NONBG2_PRE})" "${OUT2}"
fi
if (( NONBG2_2 <= NONBG2_1 )); then
    fail_with_output "Check 2" "expected choice-0 prompt vram_nonbg (${NONBG2_2}) > menu (${NONBG2_1})" "${OUT2}"
fi
if [[ "${HASH2_1}" == "${HASH2_2}" ]]; then
    fail_with_output "Check 2" "expected vram_hash to change after typing 0\\r (${HASH2_1})" "${OUT2}"
fi
echo "PASS [Check 2]: vram_nonbg progression ${NONBG2_PRE} -> ${NONBG2_1} -> ${NONBG2_2} (hashes ${HASH2_1} -> ${HASH2_2})"

# ==============================================================================
# Check 3: --puppet-stdio interactive line protocol
# ==============================================================================
echo "=== E2E Check 3: --puppet-stdio interactive line protocol ==="
OUT3="$(printf 'state\nstep 100000\nmouse 5 -3 1\nstate\nquit\n' | \
    "${EMU_BIN}" \
    "${ROM_ARGS[@]}" \
    ${HEADLESS_ARGS[@]+"${HEADLESS_ARGS[@]}"} \
    --puppet-stdio)"

if printf '%s\n' "${OUT3}" | grep -qE '^ERR '; then
    fail_with_output "Check 3" "unexpected ERR response in --puppet-stdio output" "${OUT3}"
fi

OK_LINES="$(printf '%s\n' "${OUT3}" | grep -E '^OK ' || true)"
OK_COUNT="$(printf '%s\n' "${OK_LINES}" | grep -c '^OK ' || true)"
if (( OK_COUNT != 5 )); then
    fail_with_output "Check 3" "expected 5 'OK ...' responses, got ${OK_COUNT}" "${OUT3}"
fi

L1="$(printf '%s\n' "${OK_LINES}" | sed -n '1p')"
L2="$(printf '%s\n' "${OK_LINES}" | sed -n '2p')"
L3="$(printf '%s\n' "${OK_LINES}" | sed -n '3p')"
L4="$(printf '%s\n' "${OK_LINES}" | sed -n '4p')"
L5="$(printf '%s\n' "${OK_LINES}" | sed -n '5p')"

[[ "${L1}" == "OK state "* ]] || fail_with_output "Check 3" "line 1 not 'OK state': ${L1}" "${OUT3}"
[[ "${L2}" == "OK step "* ]]  || fail_with_output "Check 3" "line 2 not 'OK step': ${L2}" "${OUT3}"
[[ "${L3}" == "OK mouse dx=5 dy=-3 buttons=0x01" ]] || fail_with_output "Check 3" "line 3 unexpected mouse response: ${L3}" "${OUT3}"
[[ "${L4}" == "OK state "* ]] || fail_with_output "Check 3" "line 4 not 'OK state': ${L4}" "${OUT3}"
[[ "${L5}" == "OK quit" ]]    || fail_with_output "Check 3" "line 5 not 'OK quit': ${L5}" "${OUT3}"

INSTR3_0="$(extract_field "${L1}" "instr" || true)"
INSTR3_1="$(extract_field "${L4}" "instr" || true)"
HALTED3="$(extract_field "${L4}" "halted" || true)"
if [[ "${INSTR3_0}" != "0" || "${INSTR3_1}" != "100000" || "${HALTED3}" != "false" ]]; then
    fail_with_output "Check 3" "unexpected state progression: instr0='${INSTR3_0}' instr1='${INSTR3_1}' halted='${HALTED3}'" "${OUT3}"
fi
echo "PASS [Check 3]: --puppet-stdio returned 5/5 OK responses (instr ${INSTR3_0} -> ${INSTR3_1}, mouse dx=5 dy=-3 buttons=0x01)"

# ==============================================================================
# Check 4: Live CD-ROM IFEP Kernel boot -> FEP Command: prompt + Help key
# ==============================================================================
if [[ -f "${CDROM_PATH}" ]]; then
    echo "=== E2E Check 4: Live CD-ROM IFEP Kernel boot -> FEP Command: + Help ==="
    OUT4="$("${EMU_BIN}" \
        "${ROM_ARGS[@]}" \
        --cdrom "${CDROM_PATH}" \
        ${HEADLESS_ARGS[@]+"${HEADLESS_ARGS[@]}"} \
        --puppet 'step 3100000; key Space; wait-vram 1000000 50000; type 1\r; wait-vram 20000000 50000; type 4\r; wait-vram 2000000 50000; wait-vram 5000000 50000; wait-vram 2000000 50000; type Y\r; step 6000000; type Y\r; step 25000000; state; key Help; step 4000000; state')"

    if printf '%s\n' "${OUT4}" | grep -qE '^ERR '; then
        fail_with_output "Check 4" "unexpected ERR response during CD-ROM FEP Kernel boot" "${OUT4}"
    fi

    STATE4_LINES="$(printf '%s\n' "${OUT4}" | grep -E '^OK state ' || true)"
    STATE4_COUNT="$(printf '%s\n' "${STATE4_LINES}" | grep -c '^OK state ' || true)"
    if (( STATE4_COUNT != 2 )); then
        fail_with_output "Check 4" "expected 2 'OK state' lines, got ${STATE4_COUNT}" "${OUT4}"
    fi

    STATE4_1="$(printf '%s\n' "${STATE4_LINES}" | sed -n '1p')"
    STATE4_2="$(printf '%s\n' "${STATE4_LINES}" | sed -n '2p')"

    HALTED4_1="$(extract_field "${STATE4_1}" "halted" || true)"
    HALTED4_2="$(extract_field "${STATE4_2}" "halted" || true)"
    LEDS4_1="$(extract_field "${STATE4_1}" "leds" || true)"
    LEDS4_2="$(extract_field "${STATE4_2}" "leds" || true)"
    NONBG4_1="$(extract_field "${STATE4_1}" "vram_nonbg" || true)"
    NONBG4_2="$(extract_field "${STATE4_2}" "vram_nonbg" || true)"
    HASH4_1="$(extract_field "${STATE4_1}" "vram_hash" || true)"
    HASH4_2="$(extract_field "${STATE4_2}" "vram_hash" || true)"

    if [[ "${HALTED4_1}" != "false" || "${HALTED4_2}" != "false" ]]; then
        fail_with_output "Check 4" "expected halted=false at FEP prompt and after Help, got '${HALTED4_1}', '${HALTED4_2}'" "${OUT4}"
    fi
    if [[ "${LEDS4_1}" != "0x00000004" || "${LEDS4_2}" != "0x00000004" ]]; then
        fail_with_output "Check 4" "expected leds=0x00000004 at FEP prompt and after Help, got '${LEDS4_1}', '${LEDS4_2}'" "${OUT4}"
    fi
    if ! [[ "${NONBG4_1}" =~ ^[0-9]+$ && "${NONBG4_2}" =~ ^[0-9]+$ ]]; then
        fail_with_output "Check 4" "invalid vram_nonbg values: prompt='${NONBG4_1}' help='${NONBG4_2}'" "${OUT4}"
    fi
    if (( NONBG4_1 <= 1600 )); then
        fail_with_output "Check 4" "expected FEP prompt vram_nonbg > 1600, got '${NONBG4_1}'" "${OUT4}"
    fi
    if (( NONBG4_2 <= 2500 || NONBG4_2 <= NONBG4_1 + 500 )); then
        fail_with_output "Check 4" "expected Help output vram_nonbg > 2500 and > prompt+500, got prompt='${NONBG4_1}' help='${NONBG4_2}'" "${OUT4}"
    fi
    if [[ "${HASH4_1}" == "${HASH4_2}" ]]; then
        fail_with_output "Check 4" "expected vram_hash to change after Help key (${HASH4_1})" "${OUT4}"
    fi
    echo "PASS [Check 4]: CD-ROM FEP Kernel booted to FEP Command: and Help expanded vram_nonbg ${NONBG4_1} -> ${NONBG4_2} (hashes ${HASH4_1} -> ${HASH4_2})"

    # ==========================================================================
    # Check 5: --create-fepfs + --disk-overlay immutability + mixed-case Show Directory FEP7:
    # ==========================================================================
    echo "=== E2E Check 5: --create-fepfs 16MB + --disk-overlay + mixed-case Show Directory FEP7: ==="
    if [[ ! -x "${CONVERT_BIN}" ]]; then
        echo "FAIL [Check 5]: converter binary not found or not executable: ${CONVERT_BIN}" >&2
        exit 1
    fi

    TMP_FEPFS="/tmp/xl1200_e2e_fepfs_$$.raw"
    TMP_OVL="/tmp/xl1200_e2e_fepfs_$$.overlay"
    cleanup_check5() {
        rm -f "${TMP_FEPFS}" "${TMP_OVL}"
    }
    trap cleanup_check5 EXIT

    "${CONVERT_BIN}" --create-fepfs "${TMP_FEPFS}" --size-mb 16 >/dev/null
    SHA5_BEFORE="$(sha256sum "${TMP_FEPFS}" | awk '{print $1}')"

    OUT5="$("${EMU_BIN}" \
        "${ROM_ARGS[@]}" \
        --cdrom "${CDROM_PATH}" \
        --disk-overlay "${TMP_FEPFS}" \
        --overlay-file "${TMP_OVL}" \
        ${HEADLESS_ARGS[@]+"${HEADLESS_ARGS[@]}"} \
        --puppet 'step 3100000; key Space; wait-vram 1000000 50000; type 1\r; wait-vram 20000000 50000; type 4\r; wait-vram 2000000 50000; wait-vram 5000000 50000; wait-vram 2000000 50000; type Y\r; step 6000000; type Y\r; step 25000000; state; type Show Directory FEP7:\r; step 35000000; state')"

    SHA5_AFTER="$(sha256sum "${TMP_FEPFS}" | awk '{print $1}')"
    if [[ "${SHA5_BEFORE}" != "${SHA5_AFTER}" ]]; then
        fail_with_output "Check 5" "base disk SHA-256 mutated under --disk-overlay (${SHA5_BEFORE} != ${SHA5_AFTER})" "${OUT5}"
    fi
    if printf '%s\n' "${OUT5}" | grep -qE '^ERR '; then
        fail_with_output "Check 5" "unexpected ERR response during Check 5" "${OUT5}"
    fi

    STATE5_LINES="$(printf '%s\n' "${OUT5}" | grep -E '^OK state ' || true)"
    STATE5_COUNT="$(printf '%s\n' "${STATE5_LINES}" | grep -c '^OK state ' || true)"
    if (( STATE5_COUNT != 2 )); then
        fail_with_output "Check 5" "expected 2 'OK state' lines, got ${STATE5_COUNT}" "${OUT5}"
    fi

    STATE5_1="$(printf '%s\n' "${STATE5_LINES}" | sed -n '1p')"
    STATE5_2="$(printf '%s\n' "${STATE5_LINES}" | sed -n '2p')"

    HALTED5_1="$(extract_field "${STATE5_1}" "halted" || true)"
    HALTED5_2="$(extract_field "${STATE5_2}" "halted" || true)"
    LEDS5_1="$(extract_field "${STATE5_1}" "leds" || true)"
    LEDS5_2="$(extract_field "${STATE5_2}" "leds" || true)"
    NONBG5_1="$(extract_field "${STATE5_1}" "vram_nonbg" || true)"
    NONBG5_2="$(extract_field "${STATE5_2}" "vram_nonbg" || true)"
    HASH5_1="$(extract_field "${STATE5_1}" "vram_hash" || true)"
    HASH5_2="$(extract_field "${STATE5_2}" "vram_hash" || true)"

    if [[ "${HALTED5_1}" != "false" || "${HALTED5_2}" != "false" ]]; then
        fail_with_output "Check 5" "expected halted=false, got '${HALTED5_1}', '${HALTED5_2}'" "${OUT5}"
    fi
    if [[ "${LEDS5_1}" != "0x00000004" || "${LEDS5_2}" != "0x00000004" ]]; then
        fail_with_output "Check 5" "expected leds=0x00000004, got '${LEDS5_1}', '${LEDS5_2}'" "${OUT5}"
    fi
    if ! [[ "${NONBG5_1}" =~ ^[0-9]+$ && "${NONBG5_2}" =~ ^[0-9]+$ ]]; then
        fail_with_output "Check 5" "invalid vram_nonbg values: prompt='${NONBG5_1}' dir='${NONBG5_2}'" "${OUT5}"
    fi
    if (( NONBG5_2 <= NONBG5_1 + 500 )); then
        fail_with_output "Check 5" "expected Show Directory FEP7: to expand vram_nonbg by >500, got ${NONBG5_1} -> ${NONBG5_2}" "${OUT5}"
    fi
    if [[ "${HASH5_1}" == "${HASH5_2}" ]]; then
        fail_with_output "Check 5" "expected vram_hash to change after Show Directory FEP7: (${HASH5_1})" "${OUT5}"
    fi

    cleanup_check5
    trap - EXIT
    echo "PASS [Check 5]: --create-fepfs 16MB + --disk-overlay immutable (${SHA5_BEFORE:0:12}...) and Show Directory FEP7: expanded vram_nonbg ${NONBG5_1} -> ${NONBG5_2}"
    CDROM_CHECKS_RAN=1
else
    echo "SKIP [Check 4 & Check 5]: CD-ROM image not present at ${CDROM_PATH}"
    CDROM_CHECKS_RAN=0
fi

# ==============================================================================
# Check 6: Live AF_UNIX debug & puppet server (--debug-sock + scripts/xl1200-ctl.sh)
# ==============================================================================
echo "=== E2E Check 6: Live AF_UNIX debug & puppet control (--debug-sock + xl1200-ctl.sh) ==="
CTL_BIN="${REPO_ROOT}/scripts/xl1200-ctl.sh"
if [[ ! -x "${CTL_BIN}" ]]; then
    echo "FAIL [Check 6]: control helper not found or not executable: ${CTL_BIN}" >&2
    exit 1
fi

DBG_SOCK="/tmp/e2e_xl1200_dbg_$$.sock"
TMP_PANEL="/tmp/e2e_xl1200_panel_$$.ppm"
TMP_DISK6="/tmp/e2e_xl1200_disk6_$$.raw"
TMP_TAPE6="/tmp/e2e_xl1200_tape6_$$.tap"
EMU_PID=""
cleanup_check6() {
    if [[ -n "${EMU_PID}" ]] && kill -0 "${EMU_PID}" 2>/dev/null; then
        kill "${EMU_PID}" 2>/dev/null || true
        wait "${EMU_PID}" 2>/dev/null || true
    fi
    rm -f "${DBG_SOCK}" "${TMP_PANEL}" "${TMP_DISK6}" "${TMP_TAPE6}"
}
trap cleanup_check6 EXIT

# Prepare tiny authentic blank disk + SIMH .tap file for multi-SCSI + --eth-mac check
dd if=/dev/zero of="${TMP_DISK6}" bs=1280 count=16 status=none
printf '\xff\xff\xff\xff' > "${TMP_TAPE6}"

"${EMU_BIN}" ${HEADLESS_ARGS[@]+"${HEADLESS_ARGS[@]}"} --debug-sock "${DBG_SOCK}" "${ROM_ARGS[@]}" \
    --eth-mac 08:00:05:34:56:78 \
    --scsi-disk "2:${TMP_DISK6}:ro" \
    --scsi-tape "5:${TMP_TAPE6}:rw" >/tmp/e2e_xl1200_dbg_$$.log 2>&1 &
EMU_PID=$!

SOCK_READY=0
for _ in $(seq 1 100); do
    if [[ -S "${DBG_SOCK}" ]]; then
        SOCK_READY=1
        break
    fi
    if ! kill -0 "${EMU_PID}" 2>/dev/null; then
        break
    fi
    sleep 0.05
done
if (( SOCK_READY != 1 )); then
    LOG6="$(cat "/tmp/e2e_xl1200_dbg_$$.log" 2>/dev/null || true)"
    rm -f "/tmp/e2e_xl1200_dbg_$$.log"
    fail_with_output "Check 6" "debug socket ${DBG_SOCK} never appeared" "${LOG6}"
fi

OUT6_STATE="$("${CTL_BIN}" --sock "${DBG_SOCK}" state)"
[[ "${OUT6_STATE}" == *"OK state "* ]] || fail_with_output "Check 6" "unexpected state output" "${OUT6_STATE}"

OUT6_SAMPLE="$("${CTL_BIN}" --sock "${DBG_SOCK}" sample 20000)"
[[ "${OUT6_SAMPLE}" == *"OK sample executed=20000"* ]] || fail_with_output "Check 6" "unexpected sample output" "${OUT6_SAMPLE}"

OUT6_REGS="$("${CTL_BIN}" --sock "${DBG_SOCK}" regs)"
[[ "${OUT6_REGS}" == *"OK regs"* && "${OUT6_REGS}" == *"PC           ="* ]] || fail_with_output "Check 6" "unexpected regs output" "${OUT6_REGS}"

OUT6_BT="$("${CTL_BIN}" --sock "${DBG_SOCK}" bt)"
[[ "${OUT6_BT}" == *"OK bt frames="* ]] || fail_with_output "Check 6" "unexpected bt output" "${OUT6_BT}"

OUT6_HW="$("${CTL_BIN}" --sock "${DBG_SOCK}" hw)"
[[ "${OUT6_HW}" == *"OK hw"* && "${OUT6_HW}" == *"merlin"* && \
   "${OUT6_HW}" == *"pit c0="* && \
   "${OUT6_HW}" == *"mac=08:00:05:34:56:78"* && \
   "${OUT6_HW}" == *"target2 : kind=disk"* && \
   "${OUT6_HW}" == *"target5 : kind=tape"* ]] || \
    fail_with_output "Check 6" "unexpected hw output (missing eth-mac/pit/multi-scsi fields)" "${OUT6_HW}"

# Wait for PROM to arm 8237 DMAC Ch.0 (mode=0x54 auto-init, mask=0x0E), then stream
# >1,200 bytes of mouse packets across the 1,024-byte ring and verify post-wrap keyboard DMA.
DMAC_READY=0
for _ in $(seq 1 80); do
    OUT6_HW="$("${CTL_BIN}" --sock "${DBG_SOCK}" hw)"
    if [[ "${OUT6_HW}" == *"dmac0_mode=0x54"* && "${OUT6_HW}" == *"mask=0x0E"* ]]; then
        DMAC_READY=1
        break
    fi
    sleep 0.05
done
if (( DMAC_READY != 1 )); then
    fail_with_output "Check 6" "8237 DMAC Ch.0 never reached dmac0_mode=0x54 mask=0x0E" "${OUT6_HW}"
fi

for _ in 1 2 3 4 5 6; do
    OUT6_MOUSE="$("${CTL_BIN}" --sock "${DBG_SOCK}" mouse 200 0 0)"
    [[ "${OUT6_MOUSE}" == *"OK mouse dx=200 dy=0 buttons=0x00"* ]] || fail_with_output "Check 6" "unexpected mouse output" "${OUT6_MOUSE}"
    "${CTL_BIN}" --sock "${DBG_SOCK}" sample 5000 >/dev/null
done

OUT6_HW_WRAP="$("${CTL_BIN}" --sock "${DBG_SOCK}" hw)"
[[ "${OUT6_HW_WRAP}" == *"dmac0_mode=0x54"* && "${OUT6_HW_WRAP}" == *"mask=0x0E"* && "${OUT6_HW_WRAP}" == *"rx_fifo=0"* ]] || \
    fail_with_output "Check 6" "8237 DMAC Ch.0 failed auto-init wraparound (>1200B)" "${OUT6_HW_WRAP}"

DMAC_ADDR_PRE="$(printf '%s\n' "${OUT6_HW_WRAP}" | awk '/console :/ { for (i=1; i<=NF; i++) if ($i ~ /^dmac0_addr=/) { sub(/^dmac0_addr=/, "", $i); print $i; exit } }')"
OUT6_KEY="$("${CTL_BIN}" --sock "${DBG_SOCK}" key Space)"
[[ "${OUT6_KEY}" == *"OK key "* && "${OUT6_KEY}" == *"halted=false"* ]] || fail_with_output "Check 6" "unexpected post-wrap key Space output" "${OUT6_KEY}"

OUT6_HW_KEY="$("${CTL_BIN}" --sock "${DBG_SOCK}" hw)"
DMAC_ADDR_POST="$(printf '%s\n' "${OUT6_HW_KEY}" | awk '/console :/ { for (i=1; i<=NF; i++) if ($i ~ /^dmac0_addr=/) { sub(/^dmac0_addr=/, "", $i); print $i; exit } }')"
if [[ "${OUT6_HW_KEY}" != *"dmac0_mode=0x54"* || "${OUT6_HW_KEY}" != *"mask=0x0E"* || "${OUT6_HW_KEY}" != *"rx_fifo=0"* ]]; then
    fail_with_output "Check 6" "8237 DMAC Ch.0 lost auto-init or stuck rx_fifo after post-wrap key Space" "${OUT6_HW_KEY}"
fi
if [[ -z "${DMAC_ADDR_PRE}" || -z "${DMAC_ADDR_POST}" || "${DMAC_ADDR_PRE}" == "${DMAC_ADDR_POST}" ]]; then
    fail_with_output "Check 6" "dmac0_addr did not advance after post-wrap key Space (${DMAC_ADDR_PRE} -> ${DMAC_ADDR_POST})" "${OUT6_HW_KEY}"
fi

OUT6_PAUSE="$("${CTL_BIN}" --sock "${DBG_SOCK}" pause)"
[[ "${OUT6_PAUSE}" == *"OK pause paused=true "* ]] || fail_with_output "Check 6" "unexpected pause output" "${OUT6_PAUSE}"

OUT6_DUMP="$("${CTL_BIN}" --sock "${DBG_SOCK}" dump-panel "${TMP_PANEL}")"
[[ "${OUT6_DUMP}" == *"OK dump-panel path=${TMP_PANEL}"* ]] || fail_with_output "Check 6" "unexpected dump-panel output" "${OUT6_DUMP}"

if [[ ! -f "${TMP_PANEL}" ]]; then
    fail_with_output "Check 6" "dump-panel did not create ${TMP_PANEL}" "${OUT6_DUMP}"
fi
PPM_HDR="$(head -n 2 "${TMP_PANEL}" | tr '\n' ' ')"
if [[ "${PPM_HDR}" != "P6 1084 840 "* ]]; then
    fail_with_output "Check 6" "unexpected PPM header '${PPM_HDR}' (expected 'P6 1084 840 ')" "${OUT6_DUMP}"
fi

# Verify --overscan full produces full 1152x924 composite panel PPM
TMP_PANEL_FULL="/tmp/e2e_xl1200_panel_full_$$.ppm"
"${EMU_BIN}" ${HEADLESS_ARGS[@]+"${HEADLESS_ARGS[@]}"} "${ROM_ARGS[@]}" \
    --overscan full --steps 1 --dump-panel-ppm "${TMP_PANEL_FULL}" >/dev/null 2>&1
PPM_FULL_HDR="$(head -n 2 "${TMP_PANEL_FULL}" | tr '\n' ' ')"
rm -f "${TMP_PANEL_FULL}"
if [[ "${PPM_FULL_HDR}" != "P6 1152 924 "* ]]; then
    fail_with_output "Check 6" "unexpected --overscan full PPM header '${PPM_FULL_HDR}' (expected 'P6 1152 924 ')" "${OUT6_DUMP}"
fi

OUT6_RESET="$("${CTL_BIN}" --sock "${DBG_SOCK}" reset)"
[[ "${OUT6_RESET}" == *"OK reset pc=EVEN:0xFFFE0040 halted=false"* ]] || fail_with_output "Check 6" "unexpected reset output" "${OUT6_RESET}"

OUT6_QUIT="$("${CTL_BIN}" --sock "${DBG_SOCK}" quit)"
[[ "${OUT6_QUIT}" == *"OK quit"* ]] || fail_with_output "Check 6" "unexpected quit output" "${OUT6_QUIT}"

set +e
wait "${EMU_PID}"
EMU_RC=$?
set -e
EMU_PID=""
LOG6="$(cat "/tmp/e2e_xl1200_dbg_$$.log" 2>/dev/null || true)"
rm -f "/tmp/e2e_xl1200_dbg_$$.log"

if (( EMU_RC != 0 )); then
    fail_with_output "Check 6" "emulator exited non-zero (${EMU_RC}) after live quit" "${LOG6}"
fi
if [[ -e "${DBG_SOCK}" ]]; then
    fail_with_output "Check 6" "debug socket ${DBG_SOCK} was not cleanly unlinked on exit" "${LOG6}"
fi

# Verify SIGINT while paused also wakes immediately and cleanly unlinks socket
"${EMU_BIN}" ${HEADLESS_ARGS[@]+"${HEADLESS_ARGS[@]}"} --debug-sock "${DBG_SOCK}" "${ROM_ARGS[@]}" >/tmp/e2e_xl1200_dbg_$$.log 2>&1 &
EMU_PID=$!
SOCK_READY=0
for _ in $(seq 1 100); do
    if [[ -S "${DBG_SOCK}" ]]; then
        SOCK_READY=1
        break
    fi
    if ! kill -0 "${EMU_PID}" 2>/dev/null; then
        break
    fi
    sleep 0.05
done
if (( SOCK_READY != 1 )); then
    LOG6="$(cat "/tmp/e2e_xl1200_dbg_$$.log" 2>/dev/null || true)"
    rm -f "/tmp/e2e_xl1200_dbg_$$.log"
    fail_with_output "Check 6" "second debug socket ${DBG_SOCK} never appeared" "${LOG6}"
fi

OUT6_PAUSE2="$("${CTL_BIN}" --sock "${DBG_SOCK}" pause)"
[[ "${OUT6_PAUSE2}" == *"OK pause paused=true "* ]] || fail_with_output "Check 6" "unexpected second pause output" "${OUT6_PAUSE2}"

kill -INT "${EMU_PID}"
EXITED_INT=0
for _ in $(seq 1 40); do
    if ! kill -0 "${EMU_PID}" 2>/dev/null; then
        EXITED_INT=1
        break
    fi
    sleep 0.05
done
if (( EXITED_INT != 1 )); then
    LOG6="$(cat "/tmp/e2e_xl1200_dbg_$$.log" 2>/dev/null || true)"
    rm -f "/tmp/e2e_xl1200_dbg_$$.log"
    fail_with_output "Check 6" "paused emulator did not exit promptly on SIGINT" "${LOG6}"
fi
set +e
wait "${EMU_PID}"
EMU_RC=$?
set -e
EMU_PID=""
LOG6="$(cat "/tmp/e2e_xl1200_dbg_$$.log" 2>/dev/null || true)"
rm -f "/tmp/e2e_xl1200_dbg_$$.log"

if (( EMU_RC != 0 )); then
    fail_with_output "Check 6" "paused emulator exited non-zero (${EMU_RC}) on SIGINT" "${LOG6}"
fi
if [[ -e "${DBG_SOCK}" ]]; then
    fail_with_output "Check 6" "debug socket ${DBG_SOCK} was not unlinked after SIGINT while paused" "${LOG6}"
fi

rm -f "${TMP_PANEL}" "${TMP_DISK6}" "${TMP_TAPE6}"
trap - EXIT
echo "PASS [Check 6]: live --debug-sock + xl1200-ctl.sh (state/sample/regs/bt/hw/eth-mac/multi-scsi/tape + 8237 DMAC >1200B wraparound (${DMAC_ADDR_PRE} -> ${DMAC_ADDR_POST}) + pause/dump-panel/reset/quit + SIGINT-while-paused clean unlink)"

if (( CDROM_CHECKS_RAN == 1 )); then
    echo "ALL E2E PUPPET CHECKS PASSED (6/6)"
else
    echo "ALL E2E PUPPET CHECKS PASSED (4/4; Checks 4-5 skipped)"
fi

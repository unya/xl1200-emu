#!/usr/bin/env bash
# End-to-end headless cold-boot Genera 8.3 tour with built-in Y4M video recording,
# MP4 transcoding, PNG screenshot capture, and 1:1 absolute mouse verification.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

EMU_BIN="${XL1200_EMU_BIN:-${REPO_ROOT}/emu/build/ivory-xl1200}"
CTL_BIN="${XL1200_CTL_BIN:-${REPO_ROOT}/scripts/xl1200-ctl.sh}"
ROM_PATH="${GENERA_TOUR_ROM:-${REPO_ROOT}/ivory-fep-roms/fep330/rom.dump}"
DISK_PATH="${GENERA_TOUR_DISK:-${REPO_ROOT}/emu/disks/xl1200_macivory_fep0.raw}"
OUT_DIR="${GENERA_TOUR_OUT_DIR:-/tmp/genera-tour}"
MP4_PATH="${GENERA_TOUR_MP4:-}"
FPS="${GENERA_TOUR_FPS:-15}"
FEP_TIMEOUT_S="${GENERA_TOUR_FEP_TIMEOUT:-60}"
LOGIN_TIMEOUT_S="${GENERA_TOUR_LOGIN_TIMEOUT:-180}"
KEEP_TEMP=0

print_usage() {
    cat <<EOF
Usage: $(basename "$0") [OPTIONS]

Run an automated headless cold-boot Genera 8.3 application tour on ivory-xl1200,
capturing PNG screenshots and a Y4M->MP4 video recording.

Options:
  --out-dir <dir>    Output directory for PNGs & MP4 (default: ${OUT_DIR})
  --mp4 <path>       MP4 output path (default: <out-dir>/genera-tour.mp4)
  --fps <N>          Y4M capture frame rate 1..60 (default: ${FPS})
  --rom <path>       IFEP Boot PROM path (default: ${ROM_PATH})
  --disk <path>      XL1200 FEP0/Genera disk image (default: ${DISK_PATH})
  --keep-temp        Keep temporary .y4m and .ppm files after MP4 encoding
  -h, --help         Show this help message
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help)
            print_usage
            exit 0
            ;;
        --out-dir)
            [[ $# -ge 2 ]] || { echo "error: --out-dir requires a path" >&2; exit 1; }
            OUT_DIR="$2"
            shift 2
            ;;
        --mp4)
            [[ $# -ge 2 ]] || { echo "error: --mp4 requires a path" >&2; exit 1; }
            MP4_PATH="$2"
            shift 2
            ;;
        --fps)
            [[ $# -ge 2 ]] || { echo "error: --fps requires an integer" >&2; exit 1; }
            FPS="$2"
            shift 2
            ;;
        --rom)
            [[ $# -ge 2 ]] || { echo "error: --rom requires a path" >&2; exit 1; }
            ROM_PATH="$2"
            shift 2
            ;;
        --disk)
            [[ $# -ge 2 ]] || { echo "error: --disk requires a path" >&2; exit 1; }
            DISK_PATH="$2"
            shift 2
            ;;
        --keep-temp)
            KEEP_TEMP=1
            shift
            ;;
        *)
            echo "error: unknown option '$1'" >&2
            print_usage >&2
            exit 1
            ;;
    esac
done

if [[ -z "${MP4_PATH}" ]]; then
    MP4_PATH="${OUT_DIR}/genera-tour.mp4"
fi

if ! [[ "${FPS}" =~ ^[0-9]+$ ]] || (( FPS < 1 || FPS > 60 )); then
    echo "error: --fps must be 1..60 (got '${FPS}')" >&2
    exit 1
fi

for req_bin in "${EMU_BIN}" "${CTL_BIN}"; do
    if [[ ! -x "${req_bin}" ]]; then
        echo "error: required executable not found: ${req_bin}" >&2
        exit 1
    fi
done
for req_file in "${ROM_PATH}" "${DISK_PATH}"; do
    if [[ ! -f "${req_file}" ]]; then
        echo "error: required image not found: ${req_file}" >&2
        exit 1
    fi
done
for req_cmd in ffmpeg ffprobe; do
    if ! command -v "${req_cmd}" >/dev/null 2>&1; then
        echo "error: required tool '${req_cmd}' not found on PATH" >&2
        exit 1
    fi
done

mkdir -p "${OUT_DIR}" "$(dirname "${MP4_PATH}")"

SOCK="/tmp/genera-tour-$$.sock"
Y4M="${OUT_DIR}/genera-tour-$$.y4m"
EMU_LOG="${OUT_DIR}/emulator.log"
EMU_PID=""
MP4_OK=0
PPM_LIST=()

ctl() {
    "${CTL_BIN}" --sock "${SOCK}" "$@"
}

cleanup() {
    local rc=$?
    set +e
    if [[ -n "${EMU_PID}" ]] && kill -0 "${EMU_PID}" 2>/dev/null; then
        if [[ -S "${SOCK}" ]]; then
            "${CTL_BIN}" --sock "${SOCK}" quit >/dev/null 2>&1 || true
            for _ in $(seq 1 25); do
                if ! kill -0 "${EMU_PID}" 2>/dev/null; then
                    break
                fi
                sleep 0.2
            done
        fi
        if kill -0 "${EMU_PID}" 2>/dev/null; then
            kill "${EMU_PID}" 2>/dev/null || true
            for _ in $(seq 1 15); do
                if ! kill -0 "${EMU_PID}" 2>/dev/null; then
                    break
                fi
                sleep 0.2
            done
        fi
        if kill -0 "${EMU_PID}" 2>/dev/null; then
            kill -9 "${EMU_PID}" 2>/dev/null || true
        fi
        wait "${EMU_PID}" 2>/dev/null || true
    fi

    rm -f "${SOCK}"
    if (( MP4_OK == 1 && KEEP_TEMP == 0 )); then
        rm -f "${Y4M}"
        for ppm in "${PPM_LIST[@]+"${PPM_LIST[@]}"}"; do
            rm -f "${ppm}"
        done
    fi
    exit "${rc}"
}
trap cleanup EXIT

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
        echo "--- live regs ---" >&2
        ctl regs >&2 || true
        echo "--- live bt 16 ---" >&2
        ctl bt 16 >&2 || true
        echo "--- live hw ---" >&2
        ctl hw >&2 || true
    fi
    if [[ -f "${EMU_LOG}" ]]; then
        echo "--- emulator log (tail 40) ---" >&2
        tail -n 40 "${EMU_LOG}" >&2 || true
    fi
    exit 1
}

check_running() {
    local stage="$1"
    if ! kill -0 "${EMU_PID}" 2>/dev/null; then
        abort_with_diagnostics "${stage}" "emulator process (pid ${EMU_PID}) exited unexpectedly"
    fi
    local st_out
    if ! st_out="$(ctl state 2>&1)"; then
        abort_with_diagnostics "${stage}" "failed to query state: ${st_out}"
    fi
    local st_line
    st_line="$(printf '%s\n' "${st_out}" | grep -E '^OK state ' | tail -n 1 || true)"
    if [[ -z "${st_line}" ]]; then
        abort_with_diagnostics "${stage}" "malformed state reply: ${st_out}"
    fi
    local halted
    halted="$(extract_field "${st_line}" "halted" || true)"
    if [[ "${halted}" != "false" ]]; then
        abort_with_diagnostics "${stage}" "guest CPU halted (${st_line})"
    fi
    LAST_STATE_LINE="${st_line}"
}

wait_settle() {
    local secs="$1"
    local stage="$2"
    local elapsed=0
    while (( elapsed < secs )); do
        sleep 1
        elapsed=$((elapsed + 1))
        if (( elapsed % 2 == 0 || elapsed == secs )); then
            check_running "${stage}"
        fi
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
    PPM_LIST+=("${ppm}")
    echo "  [shot] ${stem}.ppm (${LAST_STATE_LINE})"
    printf '%s\n' "${out}" | grep -q '^OK dump-panel ' || \
        abort_with_diagnostics "${stage}" "dump-panel failed: ${out}"
}

move_and_verify_mouse() {
    local stage="$1"
    local tx="$2"
    local ty="$3"
    check_running "${stage}"
    local m_out
    m_out="$(ctl mouse_abs "${tx}" "${ty}")"
    printf '%s\n' "${m_out}" | grep -q '^OK mouse_abs ' || \
        abort_with_diagnostics "${stage}" "mouse_abs ${tx} ${ty} failed: ${m_out}"

    local gx=""
    local gy=""
    local pending=""
    local valid=""
    local pos_line=""
    for _ in $(seq 1 30); do
        sleep 0.2
        pos_line="$(ctl mouse_pos | grep -E '^OK ' | tail -n 1 || true)"
        valid="$(extract_field "${pos_line}" "valid" || true)"
        pending="$(extract_field "${pos_line}" "pending" || true)"
        local gpair
        gpair="$(extract_field "${pos_line}" "guest" || true)"
        if [[ "${gpair}" =~ ^\((-?[0-9]+),(-?[0-9]+)\)$ ]]; then
            gx="${BASH_REMATCH[1]}"
            gy="${BASH_REMATCH[2]}"
            local dx=$(( gx - tx ))
            local dy=$(( gy - ty ))
            (( dx < 0 )) && dx=$(( -dx ))
            (( dy < 0 )) && dy=$(( -dy ))
            if [[ "${valid}" == "true" && "${pending}" == "false" ]] && (( dx <= 1 && dy <= 1 )); then
                echo "  [mouse] target=(${tx},${ty}) -> guest=(${gx},${gy}) OK"
                return 0
            fi
        fi
    done

    abort_with_diagnostics "${stage}" \
        "mouse_abs (${tx},${ty}) did not converge within <=1 px (last: ${pos_line})"
}

wait_for_socket() {
    for _ in $(seq 1 75); do
        if ! kill -0 "${EMU_PID}" 2>/dev/null; then
            abort_with_diagnostics "startup" "emulator exited before debug socket became ready"
        fi
        if [[ -S "${SOCK}" ]] && ctl state >/dev/null 2>&1; then
            return 0
        fi
        sleep 0.2
    done
    abort_with_diagnostics "startup" "timed out waiting for debug socket ${SOCK}"
}

wait_for_fep_prompt() {
    echo "=== Stage 1: Cold boot -> FEP Command: prompt ==="
    local prev_hash=""
    local stable_count=0
    local saw_kernel=0
    local elapsed=0

    while (( elapsed < FEP_TIMEOUT_S )); do
        check_running "stage1-fep-boot"
        local pc scsi_act vhash
        pc="$(extract_field "${LAST_STATE_LINE}" "pc" || true)"
        scsi_act="$(extract_field "${LAST_STATE_LINE}" "scsi_act" || true)"
        vhash="$(extract_field "${LAST_STATE_LINE}" "vram_hash" || true)"

        if [[ "${scsi_act}" =~ ^[0-9]+$ ]] && (( scsi_act > 0 )) && \
           [[ "${pc}" =~ ^(EVEN|ODD):0xF80[12][0-9A-F]{4}$ ]]; then
            saw_kernel=1
        fi

        if (( saw_kernel == 1 )); then
            if [[ -n "${prev_hash}" && "${vhash}" == "${prev_hash}" ]]; then
                stable_count=$((stable_count + 1))
                if (( stable_count >= 2 )); then
                    echo "  [boot] FEP Kernel ready (${LAST_STATE_LINE})"
                    return 0
                fi
            else
                stable_count=0
            fi
            prev_hash="${vhash}"
        fi

        sleep 1
        elapsed=$((elapsed + 1))
    done

    abort_with_diagnostics "stage1-fep-boot" \
        "timed out after ${FEP_TIMEOUT_S}s waiting for FEP prompt (last: ${LAST_STATE_LINE})"
}

wait_for_genera_login() {
    echo "=== Stage 3: Waiting for Genera 8.3 cold boot -> Login prompt ==="
    local elapsed=0
    local valid_ticks=0

    while (( elapsed < LOGIN_TIMEOUT_S )); do
        check_running "stage3-genera-boot"
        local pos_line valid
        pos_line="$(ctl mouse_pos | grep -E '^OK ' | tail -n 1 || true)"
        valid="$(extract_field "${pos_line}" "valid" || true)"

        if [[ "${valid}" == "true" ]]; then
            valid_ticks=$((valid_ticks + 1))
            if (( valid_ticks >= 3 )); then
                echo "  [boot] Genera window system & WIRED-MOUSE live (${pos_line})"
                ctl hw | grep -E 'pit |merlin|scsi' || true
                wait_settle 6 "stage3-login-settle"
                return 0
            fi
        else
            valid_ticks=0
        fi

        if (( elapsed % 10 == 0 && elapsed > 0 )); then
            echo "  [boot] ${elapsed}s: ${LAST_STATE_LINE}"
        fi
        sleep 1
        elapsed=$((elapsed + 1))
    done

    abort_with_diagnostics "stage3-genera-boot" \
        "timed out after ${LOGIN_TIMEOUT_S}s waiting for Genera Login prompt (last: ${LAST_STATE_LINE})"
}

echo "=== Starting Symbolics XL1200 Genera 8.3 Headless App Tour ==="
echo "  out_dir = ${OUT_DIR}"
echo "  mp4     = ${MP4_PATH}"
echo "  fps     = ${FPS}"
echo "  rom     = ${ROM_PATH}"
echo "  disk    = ${DISK_PATH}"

"${EMU_BIN}" \
    --headless \
    --rom "${ROM_PATH}" \
    --disk-overlay "${DISK_PATH}" \
    --clock realtime \
    --record-y4m "${Y4M}" \
    --record-fps "${FPS}" \
    --debug-sock "${SOCK}" \
    >"${EMU_LOG}" 2>&1 &
EMU_PID="$!"

wait_for_socket

# Stage 1: Cold boot to FEP prompt
wait_for_fep_prompt
wait_settle 2 "stage1-fep-settle"
dump_shot "stage1-fep-prompt" "01_fep_prompt"

# Stage 2: FEP Hello -> Load World -> Start
echo "=== Stage 2: FEP Hello -> Load World -> Start ==="
send_line "stage2-hello" "Hello"
wait_settle 3 "stage2-hello-settle"
dump_shot "stage2-hello" "02_fep_hello"

send_line "stage2-load-world" "Load World"
wait_settle 4 "stage2-load-world-settle"

send_line "stage2-start" "Start"

# Stage 3: Wait for Genera Login prompt (zero FPA / cache warnings)
wait_for_genera_login
dump_shot "stage3-login-screen" "03_login_screen"

# Stage 4: Login + Lisp Listener FPA/cache checks + 1:1 mouse verification
echo "=== Stage 4: Login Lisp-Machine, FPA/Cache eval & 1:1 mouse sync ==="
send_line "stage4-login" "Login Lisp-Machine"
wait_settle 5 "stage4-login-settle"

send_line "stage4-lisp-eval" \
    "(list (cli::fp-coprocessor-enabled-p) (sys:merlin-ii-cache-control.mode) (+ 1.5 2.25) (* 3.5d0 2.0d0) (sqrt 2.0) (* 100000 100000))"
wait_settle 3 "stage4-lisp-eval-settle"

echo "  [mouse] initial: $(ctl mouse_pos | tr '\n' ' ')"
move_and_verify_mouse "stage4-mouse-center" 576 448
move_and_verify_mouse "stage4-mouse-tl"     200 150
move_and_verify_mouse "stage4-mouse-mid"    700 350
dump_shot "stage4-lisp-fpa-cache-mouse" "04_lisp_fpa_cache_mouse"

# Stage 5: Peek (Processes & Areas)
echo "=== Stage 5: Peek (Processes & Areas) ==="
ctl key Select >/dev/null
ctl key p >/dev/null
wait_settle 4 "stage5-peek-open"

ctl key p >/dev/null
wait_settle 3 "stage5-peek-processes"
dump_shot "stage5-peek-processes" "05_peek_processes"

ctl key a >/dev/null
wait_settle 3 "stage5-peek-areas"
dump_shot "stage5-peek-areas" "06_peek_areas"

# Stage 6: ZMacs
echo "=== Stage 6: ZMacs ==="
ctl key Select >/dev/null
ctl key e >/dev/null
wait_settle 4 "stage6-zmacs-open"
dump_shot "stage6-zmacs" "07_zmacs"

# Stage 7: Document Examiner
echo "=== Stage 7: Document Examiner ==="
ctl key Select >/dev/null
ctl key d >/dev/null
wait_settle 4 "stage7-doc-open"

send_line "stage7-doc-overview" "Show Overview Genera Concepts"
wait_settle 4 "stage7-doc-overview-settle"
dump_shot "stage7-doc-overview" "08_doc_overview"

send_line "stage7-doc-toc" "Show Table of Contents Genera Workbook"
wait_settle 4 "stage7-doc-toc-settle"
dump_shot "stage7-doc-toc" "09_doc_toc"

# Stage 8: Namespace Editor
echo "=== Stage 8: Namespace Editor ==="
ctl key Select >/dev/null
ctl key l >/dev/null
wait_settle 3 "stage8-listener-for-ns"

send_line "stage8-select-ns" "Select Activity Namespace Editor"
wait_settle 4 "stage8-ns-open"
dump_shot "stage8-namespace" "10_namespace"

ctl key Help >/dev/null
wait_settle 3 "stage8-ns-help"
dump_shot "stage8-namespace-active" "11_namespace_active"

# Stage 9: Return to Lisp Listener
echo "=== Stage 9: Return to Lisp Listener ==="
ctl key Select >/dev/null
ctl key l >/dev/null
wait_settle 3 "stage9-listener-return"

send_line "stage9-final-eval" "(+ 40 2)"
wait_settle 2 "stage9-final-eval-settle"
dump_shot "stage9-lisp-final" "12_lisp_final"

# Stage 10: Stop recording, cleanly exit emulator, convert PPM->PNG, encode MP4
echo "=== Stage 10: Stop recording, transcode MP4 & PNGs ==="
ctl record status
ctl record stop
check_running "stage10-final-state"
echo "  [final] ${LAST_STATE_LINE}"
ctl quit >/dev/null

wait "${EMU_PID}"
EMU_PID=""

echo "=== Converting ${#PPM_LIST[@]} PPM screenshots to PNG ==="
for ppm in "${PPM_LIST[@]}"; do
    png="${ppm%.ppm}.png"
    ffmpeg -loglevel error -y -i "${ppm}" "${png}"
done

echo "=== Transcoding ${Y4M} -> ${MP4_PATH} ==="
ffmpeg -loglevel warning -y -i "${Y4M}" \
    -c:v libx264 -pix_fmt yuv420p -crf 18 -movflags +faststart \
    "${MP4_PATH}"
MP4_OK=1

echo "=== ffprobe Summary ==="
ffprobe -v error \
    -show_entries format=filename,duration,size,bit_rate \
    -show_entries stream=codec_name,width,height,r_frame_rate,nb_frames,pix_fmt \
    -of default=noprint_wrappers=1 \
    "${MP4_PATH}"

echo "=== Genera 8.3 Tour Complete ==="
echo "  MP4 : ${MP4_PATH}"
echo "  PNGs: ${OUT_DIR}/01_fep_prompt.png .. ${OUT_DIR}/12_lisp_final.png"

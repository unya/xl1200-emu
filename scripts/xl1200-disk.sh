#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Disk and tape image management tool for Symbolics XL1200 emulator.
# Wraps ivory-fep-convert to create, batch-provision, list, and inspect
# XL1200 Initial FEPFS disks, blank 1280B-sector disks, and SIMH .tap tapes.

set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EMU_DIR="${REPO_ROOT}/emu"
CONVERT_BIN="${EMU_DIR}/build/ivory-fep-convert"
DEFAULT_DIR="${EMU_DIR}/disks"

run_in_env() {
    if [[ -n "${IN_NIX_SHELL:-}" ]]; then
        "$@"
    else
        nix develop "${REPO_ROOT}" --command "$@"
    fi
}

ensure_converter() {
    if [[ ! -x "${CONVERT_BIN}" ]]; then
        echo "Building ivory-fep-convert..." >&2
        run_in_env make -C "${EMU_DIR}" build/ivory-fep-convert
    fi
}

print_help() {
    cat <<EOF
Usage: $(basename "$0") <subcommand> [OPTIONS]

Create, batch-provision, list, and inspect XL1200 SCSI disk and SIMH .tap tape images.

Subcommands:
  create <name-or-path> [--size-mb <N>] [--type fepfs|blank|tape] [--dir <dir>] [--force]
      Create a single disk or tape image (default: 256 MiB fepfs in ${DEFAULT_DIR}/).
      Bare names automatically get .raw (fepfs/blank) or .tap (tape); paths containing '/'
      are used verbatim. Refuses to overwrite existing files unless --force is passed.

  batch <spec> [<spec> ...] [--start-id <1>] [--dir <dir>] [--force]
      Create multiple images in one pass and print copy-pasteable --extra-disk / --tape
      flags (auto-skipping SCSI ID 4 reserved for CD-ROM; IDs validated in 0..6).
      <spec> format: <name>[:<size-mb>][:<fepfs|blank|tape>]
      Defaults when omitted: size=256 MiB, type=fepfs (e.g. 'backup:tape' -> 256/tape).

  set <prefix> --count <N> --size-mb <M> [--start-id <1>] [--type fepfs|blank] [--dir <dir>] [--force]
      Create a numbered disk set <prefix>_1.raw .. <prefix>_N.raw and print matching
      --extra-disk <id>:<path>:rw flags (auto-skipping SCSI ID 4).

  list [--dir <dir>]
      List disk/tape images in <dir> (default: ${DEFAULT_DIR}/).

  info <path>
      Inspect an XL1200/MacIvory FEPFS disk or SIMH .tap tape via ivory-fep-convert --info.

  -h, --help
      Show this help message and examples.

Examples:
  # Create a single 2 GiB clean Initial FEPFS extra disk in emu/disks/work.raw
  ./scripts/xl1200-disk.sh create work --size-mb 2048

  # Create a blank SIMH .tap tape image in emu/disks/backup.tap
  ./scripts/xl1200-disk.sh create backup --type tape

  # Batch-create extra disks + tape starting at SCSI ID 1 (auto-skips ID 4 CD-ROM)
  ./scripts/xl1200-disk.sh batch scratch:512 data:2048 backup:tape

  # Create a 3-disk set (pool_1.raw..pool_3.raw) of 4 GiB FEPFS volumes
  ./scripts/xl1200-disk.sh set pool --count 3 --size-mb 4096

  # Inspect any disk or tape image
  ./scripts/xl1200-disk.sh info emu/disks/xl1200_clean_fep0.raw
  ./scripts/xl1200-disk.sh list
EOF
}

is_uint() {
    [[ "$1" =~ ^[0-9]+$ ]]
}

validate_size_mb() {
    local val="$1"
    if ! is_uint "${val}"; then
        echo "error: --size-mb must be a positive integer in 1..16384 (got '${val}')" >&2
        exit 1
    fi
    local n=$((10#${val}))
    if (( n < 1 || n > 16384 )); then
        echo "error: --size-mb must be in 1..16384 (got '${val}')" >&2
        exit 1
    fi
}

validate_scsi_start_id() {
    local val="$1"
    if ! is_uint "${val}"; then
        echo "error: --start-id must be an integer in 0..6 (got '${val}')" >&2
        exit 1
    fi
    local n=$((10#${val}))
    if (( n < 0 || n > 6 )); then
        echo "error: --start-id must be in 0..6 (got '${val}')" >&2
        exit 1
    fi
}

next_scsi_id() {
    local id="$1"
    while (( id == 4 )); do
        id=$((id + 1))
    done
    echo "${id}"
}

resolve_output_path() {
    local name_or_path="$1"
    local img_type="$2"
    local dir="$3"

    if [[ "${name_or_path}" == */* ]]; then
        echo "${name_or_path}"
        return
    fi

    if [[ "${img_type}" == "tape" ]]; then
        if [[ "${name_or_path}" == *.tap ]]; then
            echo "${dir}/${name_or_path}"
        else
            echo "${dir}/${name_or_path}.tap"
        fi
    else
        if [[ "${name_or_path}" == *.raw ]]; then
            echo "${dir}/${name_or_path}"
        else
            echo "${dir}/${name_or_path}.raw"
        fi
    fi
}

create_one_image() {
    local out_path="$1"
    local img_type="$2"
    local size_mb="$3"
    local force="$4"

    if [[ -e "${out_path}" && "${force}" -eq 0 ]]; then
        echo "error: target already exists: ${out_path} (pass --force to overwrite)" >&2
        exit 1
    fi

    mkdir -p "$(dirname "${out_path}")"

    case "${img_type}" in
        fepfs)
            "${CONVERT_BIN}" --create-fepfs "${out_path}" --size-mb "${size_mb}"
            ;;
        blank)
            "${CONVERT_BIN}" --create-blank "${out_path}" --size-mb "${size_mb}"
            ;;
        tape)
            "${CONVERT_BIN}" --create-tape "${out_path}"
            ;;
        *)
            echo "error: invalid image type '${img_type}' (expected fepfs, blank, or tape)" >&2
            exit 1
            ;;
    esac
}

cmd_create() {
    local target=""
    local size_mb="256"
    local img_type="fepfs"
    local dir="${DEFAULT_DIR}"
    local force=0

    while [[ $# -gt 0 ]]; do
        case "$1" in
            -h|--help)
                print_help
                exit 0
                ;;
            --size-mb)
                [[ $# -ge 2 ]] || { echo "error: --size-mb requires an integer" >&2; exit 1; }
                size_mb="$2"
                shift 2
                ;;
            --size-mb=*)
                size_mb="${1#--size-mb=}"
                shift
                ;;
            --type)
                [[ $# -ge 2 ]] || { echo "error: --type requires fepfs|blank|tape" >&2; exit 1; }
                img_type="$2"
                shift 2
                ;;
            --type=*)
                img_type="${1#--type=}"
                shift
                ;;
            --dir)
                [[ $# -ge 2 ]] || { echo "error: --dir requires a directory path" >&2; exit 1; }
                dir="$2"
                shift 2
                ;;
            --dir=*)
                dir="${1#--dir=}"
                shift
                ;;
            --force)
                force=1
                shift
                ;;
            -*)
                echo "error: unknown option '$1' for create" >&2
                exit 1
                ;;
            *)
                if [[ -n "${target}" ]]; then
                    echo "error: unexpected extra argument '$1' for create" >&2
                    exit 1
                fi
                target="$1"
                shift
                ;;
        esac
    done

    if [[ -z "${target}" ]]; then
        echo "error: create requires <name-or-path>" >&2
        exit 1
    fi
    case "${img_type}" in
        fepfs|blank)
            validate_size_mb "${size_mb}"
            size_mb=$((10#${size_mb}))
            ;;
        tape)
            ;;
        *)
            echo "error: invalid --type '${img_type}' (expected fepfs, blank, or tape)" >&2
            exit 1
            ;;
    esac

    local out_path
    out_path="$(resolve_output_path "${target}" "${img_type}" "${dir}")"

    ensure_converter
    create_one_image "${out_path}" "${img_type}" "${size_mb}" "${force}"

    if [[ "${img_type}" == "tape" ]]; then
        echo "Attach flag: --tape 5:${out_path}:rw"
    else
        echo "Attach flag: --extra-disk 1:${out_path}:rw"
    fi
}

cmd_batch() {
    local specs=()
    local start_id="1"
    local dir="${DEFAULT_DIR}"
    local force=0

    while [[ $# -gt 0 ]]; do
        case "$1" in
            -h|--help)
                print_help
                exit 0
                ;;
            --start-id)
                [[ $# -ge 2 ]] || { echo "error: --start-id requires an integer in 0..6" >&2; exit 1; }
                start_id="$2"
                shift 2
                ;;
            --start-id=*)
                start_id="${1#--start-id=}"
                shift
                ;;
            --dir)
                [[ $# -ge 2 ]] || { echo "error: --dir requires a directory path" >&2; exit 1; }
                dir="$2"
                shift 2
                ;;
            --dir=*)
                dir="${1#--dir=}"
                shift
                ;;
            --force)
                force=1
                shift
                ;;
            -*)
                echo "error: unknown option '$1' for batch" >&2
                exit 1
                ;;
            *)
                specs+=("$1")
                shift
                ;;
        esac
    done

    if (( ${#specs[@]} == 0 )); then
        echo "error: batch requires at least one <spec> (<name>[:<size-mb>][:<fepfs|blank|tape>])" >&2
        exit 1
    fi

    validate_scsi_start_id "${start_id}"
    local cur_id
    cur_id=$((10#${start_id}))

    local plan_paths=()
    local plan_types=()
    local plan_sizes=()
    local plan_ids=()

    for spec in "${specs[@]}"; do
        IFS=':' read -r -a parts <<< "${spec}"
        local name=""
        local size_mb="256"
        local img_type="fepfs"

        if (( ${#parts[@]} == 1 )); then
            name="${parts[0]}"
        elif (( ${#parts[@]} == 2 )); then
            name="${parts[0]}"
            case "${parts[1]}" in
                fepfs|blank|tape)
                    img_type="${parts[1]}"
                    ;;
                *)
                    size_mb="${parts[1]}"
                    ;;
            esac
        elif (( ${#parts[@]} == 3 )); then
            name="${parts[0]}"
            size_mb="${parts[1]}"
            img_type="${parts[2]}"
        else
            echo "error: invalid batch spec '${spec}' (expected <name>[:<size-mb>][:<fepfs|blank|tape>])" >&2
            exit 1
        fi

        if [[ -z "${name}" ]]; then
            echo "error: empty image name in batch spec '${spec}'" >&2
            exit 1
        fi

        case "${img_type}" in
            fepfs|blank)
                validate_size_mb "${size_mb}"
                size_mb=$((10#${size_mb}))
                ;;
            tape)
                ;;
            *)
                echo "error: invalid type '${img_type}' in batch spec '${spec}' (expected fepfs|blank|tape)" >&2
                exit 1
                ;;
        esac

        cur_id="$(next_scsi_id "${cur_id}")"
        if (( cur_id > 6 )); then
            echo "error: batch exceeds maximum SCSI target ID 6 (ID 4 is reserved for CD-ROM)" >&2
            exit 1
        fi

        local out_path
        out_path="$(resolve_output_path "${name}" "${img_type}" "${dir}")"

        for prev in "${plan_paths[@]}"; do
            if [[ "${prev}" == "${out_path}" ]]; then
                echo "error: duplicate target path in batch: ${out_path}" >&2
                exit 1
            fi
        done

        if [[ -e "${out_path}" && "${force}" -eq 0 ]]; then
            echo "error: target already exists: ${out_path} (pass --force to overwrite)" >&2
            exit 1
        fi

        plan_paths+=("${out_path}")
        plan_types+=("${img_type}")
        plan_sizes+=("${size_mb}")
        plan_ids+=("${cur_id}")
        cur_id=$((cur_id + 1))
    done

    ensure_converter

    local flags=()
    for idx in "${!plan_paths[@]}"; do
        create_one_image "${plan_paths[$idx]}" "${plan_types[$idx]}" "${plan_sizes[$idx]}" "${force}"
        if [[ "${plan_types[$idx]}" == "tape" ]]; then
            flags+=(--tape "${plan_ids[$idx]}:${plan_paths[$idx]}:rw")
        else
            flags+=(--extra-disk "${plan_ids[$idx]}:${plan_paths[$idx]}:rw")
        fi
    done

    echo ""
    echo "Launcher flags:"
    for ((i = 0; i < ${#flags[@]}; i += 2)); do
        echo "  ${flags[$i]} ${flags[$((i + 1))]}"
    done
    echo "Combined:"
    printf " "
    printf " %q" "${flags[@]}"
    echo ""
}

cmd_set() {
    local prefix=""
    local count=""
    local size_mb=""
    local start_id="1"
    local img_type="fepfs"
    local dir="${DEFAULT_DIR}"
    local force=0

    while [[ $# -gt 0 ]]; do
        case "$1" in
            -h|--help)
                print_help
                exit 0
                ;;
            --count)
                [[ $# -ge 2 ]] || { echo "error: --count requires an integer" >&2; exit 1; }
                count="$2"
                shift 2
                ;;
            --count=*)
                count="${1#--count=}"
                shift
                ;;
            --size-mb)
                [[ $# -ge 2 ]] || { echo "error: --size-mb requires an integer" >&2; exit 1; }
                size_mb="$2"
                shift 2
                ;;
            --size-mb=*)
                size_mb="${1#--size-mb=}"
                shift
                ;;
            --start-id)
                [[ $# -ge 2 ]] || { echo "error: --start-id requires an integer in 0..6" >&2; exit 1; }
                start_id="$2"
                shift 2
                ;;
            --start-id=*)
                start_id="${1#--start-id=}"
                shift
                ;;
            --type)
                [[ $# -ge 2 ]] || { echo "error: --type requires fepfs|blank" >&2; exit 1; }
                img_type="$2"
                shift 2
                ;;
            --type=*)
                img_type="${1#--type=}"
                shift
                ;;
            --dir)
                [[ $# -ge 2 ]] || { echo "error: --dir requires a directory path" >&2; exit 1; }
                dir="$2"
                shift 2
                ;;
            --dir=*)
                dir="${1#--dir=}"
                shift
                ;;
            --force)
                force=1
                shift
                ;;
            -*)
                echo "error: unknown option '$1' for set" >&2
                exit 1
                ;;
            *)
                if [[ -n "${prefix}" ]]; then
                    echo "error: unexpected extra argument '$1' for set" >&2
                    exit 1
                fi
                prefix="$1"
                shift
                ;;
        esac
    done

    if [[ -z "${prefix}" ]]; then
        echo "error: set requires <prefix>" >&2
        exit 1
    fi
    if [[ -z "${count}" ]] || ! is_uint "${count}" || (( 10#${count} < 1 )); then
        echo "error: set requires --count <N> with N >= 1 (got '${count}')" >&2
        exit 1
    fi
    count=$((10#${count}))

    if [[ -z "${size_mb}" ]]; then
        echo "error: set requires --size-mb <M>" >&2
        exit 1
    fi
    validate_size_mb "${size_mb}"
    size_mb=$((10#${size_mb}))

    if [[ "${img_type}" != "fepfs" && "${img_type}" != "blank" ]]; then
        echo "error: set --type must be fepfs or blank (got '${img_type}')" >&2
        exit 1
    fi

    validate_scsi_start_id "${start_id}"
    local cur_id=$((10#${start_id}))

    local plan_paths=()
    local plan_ids=()
    for ((i = 1; i <= count; i++)); do
        cur_id="$(next_scsi_id "${cur_id}")"
        if (( cur_id > 6 )); then
            echo "error: disk set exceeds maximum SCSI target ID 6 (ID 4 is reserved for CD-ROM)" >&2
            exit 1
        fi
        local out_path
        if [[ "${prefix}" == */* ]]; then
            out_path="${prefix}_${i}.raw"
        else
            out_path="${dir}/${prefix}_${i}.raw"
        fi
        if [[ -e "${out_path}" && "${force}" -eq 0 ]]; then
            echo "error: target already exists: ${out_path} (pass --force to overwrite)" >&2
            exit 1
        fi
        plan_paths+=("${out_path}")
        plan_ids+=("${cur_id}")
        cur_id=$((cur_id + 1))
    done

    ensure_converter

    local flags=()
    for idx in "${!plan_paths[@]}"; do
        create_one_image "${plan_paths[$idx]}" "${img_type}" "${size_mb}" "${force}"
        flags+=(--extra-disk "${plan_ids[$idx]}:${plan_paths[$idx]}:rw")
    done

    echo ""
    echo "Launcher flags:"
    for ((i = 0; i < ${#flags[@]}; i += 2)); do
        echo "  ${flags[$i]} ${flags[$((i + 1))]}"
    done
    echo "Combined:"
    printf " "
    printf " %q" "${flags[@]}"
    echo ""
}

cmd_list() {
    local dir="${DEFAULT_DIR}"
    while [[ $# -gt 0 ]]; do
        case "$1" in
            -h|--help)
                print_help
                exit 0
                ;;
            --dir)
                [[ $# -ge 2 ]] || { echo "error: --dir requires a directory path" >&2; exit 1; }
                dir="$2"
                shift 2
                ;;
            --dir=*)
                dir="${1#--dir=}"
                shift
                ;;
            *)
                echo "error: unknown argument '$1' for list" >&2
                exit 1
                ;;
        esac
    done

    if [[ ! -d "${dir}" ]]; then
        echo "Directory does not exist: ${dir}"
        return 0
    fi

    echo "Images in ${dir}:"
    local found=0
    local entries=()
    while IFS= read -r entry; do
        entries+=("${entry}")
    done < <(find "${dir}" -maxdepth 1 -type f | LC_ALL=C sort)

    for f in "${entries[@]}"; do
        found=1
        local sz_bytes
        sz_bytes="$(stat -c%s "${f}")"
        local sz_mib
        sz_mib="$(awk -v b="${sz_bytes}" 'BEGIN { printf "%.2f", b / 1048576.0 }')"
        printf "  %-40s %14s bytes (%s MiB)\n" "$(basename "${f}")" "${sz_bytes}" "${sz_mib}"
    done

    if (( found == 0 )); then
        echo "  (none)"
    fi
}

cmd_info() {
    local target=""
    while [[ $# -gt 0 ]]; do
        case "$1" in
            -h|--help)
                print_help
                exit 0
                ;;
            -*)
                echo "error: unknown option '$1' for info" >&2
                exit 1
                ;;
            *)
                if [[ -n "${target}" ]]; then
                    echo "error: unexpected extra argument '$1' for info" >&2
                    exit 1
                fi
                target="$1"
                shift
                ;;
        esac
    done

    if [[ -z "${target}" ]]; then
        echo "error: info requires <path>" >&2
        exit 1
    fi

    if [[ ! -e "${target}" && "${target}" != */* && -e "${DEFAULT_DIR}/${target}" ]]; then
        target="${DEFAULT_DIR}/${target}"
    fi

    ensure_converter
    "${CONVERT_BIN}" --info "${target}"
}

if [[ $# -eq 0 ]]; then
    print_help
    exit 0
fi

subcmd="$1"
shift
case "${subcmd}" in
    -h|--help|help)
        print_help
        ;;
    create)
        cmd_create "$@"
        ;;
    batch)
        cmd_batch "$@"
        ;;
    set)
        cmd_set "$@"
        ;;
    list)
        cmd_list "$@"
        ;;
    info)
        cmd_info "$@"
        ;;
    *)
        echo "error: unknown subcommand '${subcmd}' (try --help)" >&2
        exit 1
        ;;
esac

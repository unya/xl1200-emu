#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# bundle-macos-dylibs.sh — Make a staged macOS ivory-xl1200 directory fully
# self-contained by copying all non-system dylibs (SDL3, libslirp, glib, etc.)
# into <stage>/lib/, rewriting Mach-O install names to @rpath/<name>, adding
# @executable_path/lib / @loader_path RPATHs, and ad-hoc signing every Mach-O.

set -euo pipefail

if [ "$#" -ne 1 ] || [ ! -d "$1" ]; then
    echo "Usage: $0 <stage_dir>" >&2
    exit 2
fi

STAGE_DIR="$(cd "$1" && pwd)"
LIB_DIR="${STAGE_DIR}/lib"
mkdir -p "${LIB_DIR}"

is_system_lib() {
    case "$1" in
        /System/Library/*|/usr/lib/*)
            return 0
            ;;
        *)
            return 1
            ;;
    esac
}

is_relocatable_ref() {
    case "$1" in
        @rpath/*|@executable_path/*|@loader_path/*)
            return 0
            ;;
        *)
            return 1
            ;;
    esac
}

list_deps() {
    local target="$1"
    local self_id=""
    case "$target" in
        *.dylib|*.so)
            self_id="$(otool -D "$target" 2>/dev/null | tail -n +2 | head -n 1 || true)"
            ;;
    esac
    otool -L "$target" | tail -n +2 | awk -v id="$self_id" '$1 != "" && $1 != id { print $1 }'
}

list_rpaths() {
    otool -l "$1" | awk '
        /cmd LC_RPATH/ { in_rpath = 1; next }
        in_rpath && /path / { print $2; in_rpath = 0 }
    '
}

# Resolve @rpath / @loader_path / @executable_path entries back to their source
# dylib on the build host (including symlinked Homebrew opt/ and Cellar/ kegs).
resolve_relocatable_dep() {
    local dep="$1"
    local target="$2"
    local base="${dep##*/}"

    # 1. For @loader_path/<rel>, check relative to the recorded original source dir of $target first
    case "$dep" in
        @loader_path/*)
            local rel="${dep#@loader_path/}"
            local target_base
            target_base="$(basename "$target")"
            local orig_dir=""
            if [ -f "${SRC_MAP_FILE}" ]; then
                orig_dir="$(awk -F'\t' -v k="$target_base" '$1 == k { print $2; exit }' "${SRC_MAP_FILE}")"
            fi
            if [ -n "$orig_dir" ] && [ -f "${orig_dir}/${rel}" ]; then
                printf '%s\n' "${orig_dir}/${rel}"
                return 0
            fi
            ;;
    esac

    # 2. Check existing LC_RPATH directories embedded in $target
    local rp
    while IFS= read -r rp; do
        [ -n "$rp" ] || continue
        case "$rp" in
            @*) continue ;;
        esac
        if [ -f "${rp}/${base}" ]; then
            printf '%s\n' "${rp}/${base}"
            return 0
        fi
    done < <(list_rpaths "$target")

    # 3. Search Homebrew prefixes (with find -L so symlinked opt/<keg> dirs are traversed)
    local prefix
    for prefix in "${HOMEBREW_PREFIX:-}" /opt/homebrew /usr/local; do
        [ -n "$prefix" ] || continue
        if [ -f "${prefix}/lib/${base}" ]; then
            printf '%s\n' "${prefix}/lib/${base}"
            return 0
        fi
        if [ -d "${prefix}/opt" ]; then
            local found
            found="$(find -L "${prefix}/opt" -maxdepth 3 -name "${base}" \( -type f -o -type l \) 2>/dev/null | head -n 1 || true)"
            if [ -n "$found" ]; then
                printf '%s\n' "$found"
                return 0
            fi
        fi
    done
    return 1
}

BINS=()
for cand in "${STAGE_DIR}/ivory-xl1200" "${STAGE_DIR}/ivory-fep-convert" "${STAGE_DIR}/libivory_core.so"; do
    if [ -f "$cand" ]; then
        chmod u+w "$cand"
        BINS+=("$cand")
    fi
done

if [ "${#BINS[@]}" -eq 0 ]; then
    echo "bundle-macos-dylibs: no binaries found in ${STAGE_DIR}" >&2
    exit 1
fi

SRC_MAP_FILE="$(mktemp)"
trap 'rm -f "${SRC_MAP_FILE}"' EXIT

copy_dylib_into_lib() {
    local src="$1"
    local base="$2"
    local real_dir
    real_dir="$(cd "$(dirname "$src")" && pwd -P)"
    cp -L "$src" "${LIB_DIR}/${base}"
    chmod u+w "${LIB_DIR}/${base}"
    printf '%s\t%s\n' "$base" "$real_dir" >> "${SRC_MAP_FILE}"
}

# 1. Recursively collect all non-system dylibs (absolute, @rpath, @loader_path, @executable_path) into lib/
changed=1
while [ "$changed" -eq 1 ]; do
    changed=0
    for target in "${BINS[@]}" "${LIB_DIR}"/*.dylib; do
        [ -f "$target" ] || continue
        while IFS= read -r dep; do
            [ -n "$dep" ] || continue
            if is_system_lib "$dep"; then
                continue
            fi
            base="$(basename "$dep")"
            if [ -f "${LIB_DIR}/${base}" ]; then
                continue
            fi
            if is_relocatable_ref "$dep"; then
                src="$(resolve_relocatable_dep "$dep" "$target" || true)"
                if [ -z "$src" ] || [ ! -f "$src" ]; then
                    echo "bundle-macos-dylibs: unresolved relocatable dependency '$dep' referenced by '$target'" >&2
                    exit 1
                fi
                copy_dylib_into_lib "$src" "$base"
                changed=1
            else
                if [ ! -f "$dep" ]; then
                    echo "bundle-macos-dylibs: missing dependency '$dep' referenced by '$target'" >&2
                    exit 1
                fi
                copy_dylib_into_lib "$dep" "$base"
                changed=1
            fi
        done < <(list_deps "$target")
    done
done

# Strip any host-specific Homebrew / /usr/local LC_RPATH entries so dyld cannot
# silently fall back to host libraries during smoke-testing or runtime.
strip_external_rpaths() {
    local f="$1"
    local rp
    while IFS= read -r rp; do
        [ -n "$rp" ] || continue
        case "$rp" in
            /opt/homebrew*|/usr/local*)
                install_name_tool -delete_rpath "$rp" "$f" 2>/dev/null || true
                ;;
        esac
    done < <(list_rpaths "$f")
}

# 2. Rewrite install names and RPATHs on every bundled dylib
for dylib in "${LIB_DIR}"/*.dylib; do
    [ -f "$dylib" ] || continue
    base="$(basename "$dylib")"
    strip_external_rpaths "$dylib"
    install_name_tool -id "@rpath/${base}" "$dylib"
    install_name_tool -add_rpath "@loader_path" "$dylib" 2>/dev/null || true
    while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        if is_system_lib "$dep"; then
            continue
        fi
        dep_base="$(basename "$dep")"
        if [ "$dep" != "@rpath/${dep_base}" ]; then
            install_name_tool -change "$dep" "@rpath/${dep_base}" "$dylib"
        fi
    done < <(list_deps "$dylib")
done

# 3. Rewrite install names and RPATHs on executables (never add unnecessary deps to libivory_core.so)
for bin in "${BINS[@]}"; do
    base="$(basename "$bin")"
    strip_external_rpaths "$bin"
    if [ "$base" != "libivory_core.so" ]; then
        install_name_tool -add_rpath "@executable_path/lib" "$bin" 2>/dev/null || true
    fi
    while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        if is_system_lib "$dep"; then
            continue
        fi
        dep_base="$(basename "$dep")"
        if [ "$dep" != "@rpath/${dep_base}" ]; then
            install_name_tool -change "$dep" "@rpath/${dep_base}" "$bin"
        fi
    done < <(list_deps "$bin")
done

# 4. Ad-hoc re-sign all modified Mach-O files (required on Apple Silicon)
for f in "${LIB_DIR}"/*.dylib "${BINS[@]}"; do
    [ -f "$f" ] || continue
    codesign --force --sign - "$f"
done

# 5. Verify zero external Homebrew / /usr/local deps or RPATHs and all @rpath/@loader_path targets exist in lib/
for f in "${BINS[@]}" "${LIB_DIR}"/*.dylib; do
    [ -f "$f" ] || continue
    if otool -L "$f" | tail -n +2 | grep -E '/opt/homebrew|/usr/local'; then
        echo "ERROR: unbundled dependency left in $f" >&2
        exit 1
    fi
    if list_rpaths "$f" | grep -E '^(/opt/homebrew|/usr/local)'; then
        echo "ERROR: external LC_RPATH left in $f" >&2
        exit 1
    fi
    while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        if is_system_lib "$dep"; then
            continue
        fi
        dep_base="$(basename "$dep")"
        if [ ! -f "${LIB_DIR}/${dep_base}" ]; then
            echo "ERROR: relocatable dependency '$dep' referenced by '$f' is missing from ${LIB_DIR}" >&2
            exit 1
        fi
    done < <(list_deps "$f")
done

echo "Bundled macOS dylibs in ${LIB_DIR}:"
ls -la "${LIB_DIR}"

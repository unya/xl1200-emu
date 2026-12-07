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
        /System/Library/*|/usr/lib/*|@rpath/*|@executable_path/*|@loader_path/*)
            return 0
            ;;
        *)
            return 1
            ;;
    esac
}

list_deps() {
    otool -L "$1" | tail -n +2 | awk '{ print $1 }'
}

# Resolve @rpath / @loader_path entries back to their Homebrew source path when
# recursing through copied dylibs.
resolve_rpath_dep() {
    local dep="$1"
    local base="${dep##*/}"
    local prefix
    for prefix in "${HOMEBREW_PREFIX:-}" /opt/homebrew /usr/local; do
        [ -n "$prefix" ] || continue
        if [ -f "${prefix}/lib/${base}" ]; then
            printf '%s\n' "${prefix}/lib/${base}"
            return 0
        fi
        local found
        found="$(find "${prefix}/opt" -maxdepth 3 -name "${base}" \( -type f -o -type l \) 2>/dev/null | head -n 1 || true)"
        if [ -n "$found" ]; then
            printf '%s\n' "$found"
            return 0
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

# 1. Recursively collect non-system dylibs into lib/
changed=1
while [ "$changed" -eq 1 ]; do
    changed=0
    for target in "${BINS[@]}" "${LIB_DIR}"/*.dylib; do
        [ -f "$target" ] || continue
        while IFS= read -r dep; do
            [ -n "$dep" ] || continue
            base="$(basename "$dep")"
            if is_system_lib "$dep"; then
                case "$dep" in
                    @rpath/*)
                        if [ ! -f "${LIB_DIR}/${base}" ]; then
                            src="$(resolve_rpath_dep "$dep" || true)"
                            if [ -n "$src" ] && [ -f "$src" ]; then
                                cp -L "$src" "${LIB_DIR}/${base}"
                                chmod u+w "${LIB_DIR}/${base}"
                                changed=1
                            fi
                        fi
                        ;;
                esac
                continue
            fi
            if [ ! -f "${LIB_DIR}/${base}" ]; then
                if [ ! -f "$dep" ]; then
                    echo "bundle-macos-dylibs: missing dependency '$dep' referenced by '$target'" >&2
                    exit 1
                fi
                cp -L "$dep" "${LIB_DIR}/${base}"
                chmod u+w "${LIB_DIR}/${base}"
                changed=1
            fi
        done < <(list_deps "$target")
    done
done

# 2. Rewrite install names and RPATHs on every bundled dylib
for dylib in "${LIB_DIR}"/*.dylib; do
    [ -f "$dylib" ] || continue
    base="$(basename "$dylib")"
    install_name_tool -id "@rpath/${base}" "$dylib"
    install_name_tool -add_rpath "@loader_path" "$dylib" 2>/dev/null || true
    while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        if is_system_lib "$dep"; then
            continue
        fi
        dep_base="$(basename "$dep")"
        install_name_tool -change "$dep" "@rpath/${dep_base}" "$dylib"
    done < <(list_deps "$dylib")
done

# 3. Rewrite install names and RPATHs on executables (never add unnecessary deps to libivory_core.so)
for bin in "${BINS[@]}"; do
    base="$(basename "$bin")"
    if [ "$base" != "libivory_core.so" ]; then
        install_name_tool -add_rpath "@executable_path/lib" "$bin" 2>/dev/null || true
    fi
    while IFS= read -r dep; do
        [ -n "$dep" ] || continue
        if is_system_lib "$dep"; then
            continue
        fi
        dep_base="$(basename "$dep")"
        install_name_tool -change "$dep" "@rpath/${dep_base}" "$bin"
    done < <(list_deps "$bin")
done

# 4. Ad-hoc re-sign all modified Mach-O files (required on Apple Silicon)
for f in "${LIB_DIR}"/*.dylib "${BINS[@]}"; do
    [ -f "$f" ] || continue
    codesign --force --sign - "$f"
done

# 5. Verify zero external Homebrew / /usr/local dependencies remain
for f in "${BINS[@]}" "${LIB_DIR}"/*.dylib; do
    [ -f "$f" ] || continue
    if otool -L "$f" | tail -n +2 | grep -E '/opt/homebrew|/usr/local'; then
        echo "ERROR: unbundled dependency left in $f" >&2
        exit 1
    fi
done

echo "Bundled macOS dylibs in ${LIB_DIR}:"
ls -la "${LIB_DIR}"

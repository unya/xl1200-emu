#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Easy-build helper for the Symbolics XL1200 emulator.
# Uses Nix to prepare reproducible toolchains and build selectable targets.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/.." && pwd)"

OUT_DIR="${REPO_ROOT}/dist"
SITE_DIR="${REPO_ROOT}/_site"
RUN_TESTS=0
SERVE_SITE=0
SERVE_PORT="8080"
REPO_URL=""
TARGETS=()

usage() {
    cat <<EOF
Usage: $(basename "$0") [TARGET...] [OPTIONS]

Targets:
  linux          Build local Linux binaries (ivory-xl1200, libivory_core.so, ivory-fep-convert)
  windows        Cross-compile Windows x86_64 binaries + DLLs and package a .zip archive
  win32          Alias for 'windows'
  linux-bundle   Build self-contained Linux x86_64 .tar.gz and single-file .run bundle (zero FUSE)
  site           Build the static documentation website into _site/
  all            Build linux, windows, linux-bundle, and site

Options:
  --test               Run unit tests for selected build targets (Linux tests / Wine test-win)
  --out-dir <dir>      Output directory for staged binaries and archives (default: dist/)
  --site-dir <dir>     Output directory for static site build (default: _site/)
  --repo-url <url>     GitHub repository URL for source links on the website
  --serve              Serve the built static site locally after building 'site'
  --port <port>        Local HTTP preview port for --serve (default: 8080)
  -h, --help           Show this help message

Examples:
  ./scripts/build.sh linux --test
  ./scripts/build.sh windows --test
  ./scripts/build.sh linux-bundle
  ./scripts/build.sh site --serve
  ./scripts/build.sh all --test
EOF
}

need_nix() {
    if ! command -v nix >/dev/null 2>&1; then
        echo "error: 'nix' is required for scripts/build.sh (or build directly with 'make -C emu all')." >&2
        exit 1
    fi
}

interactive_select() {
    echo "Ivory XL1200 — Select build target:"
    echo "  1) linux          (local Linux x86_64 binaries)"
    echo "  2) windows        (MinGW-w64 Windows x86_64 + .zip archive)"
    echo "  3) linux-bundle   (self-contained Linux .tar.gz + .run via Nix)"
    echo "  4) site           (static website + docs -> _site/)"
    echo "  5) all            (all targets)"
    printf "Choice [1-5]: "
    read -r choice
    case "${choice}" in
        1) TARGETS=("linux") ;;
        2) TARGETS=("windows") ;;
        3) TARGETS=("linux-bundle") ;;
        4) TARGETS=("site") ;;
        5) TARGETS=("all") ;;
        *) echo "Cancelled." >&2; exit 1 ;;
    esac
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        linux|windows|win32|linux-bundle|site|all)
            TARGETS+=("$1")
            shift
            ;;
        --test)
            RUN_TESTS=1
            shift
            ;;
        --out-dir)
            [[ $# -ge 2 ]] || { echo "error: --out-dir requires a path" >&2; exit 1; }
            OUT_DIR="$2"
            shift 2
            ;;
        --site-dir)
            [[ $# -ge 2 ]] || { echo "error: --site-dir requires a path" >&2; exit 1; }
            SITE_DIR="$2"
            shift 2
            ;;
        --repo-url)
            [[ $# -ge 2 ]] || { echo "error: --repo-url requires a URL" >&2; exit 1; }
            REPO_URL="$2"
            shift 2
            ;;
        --serve)
            SERVE_SITE=1
            shift
            ;;
        --port)
            [[ $# -ge 2 ]] || { echo "error: --port requires a number" >&2; exit 1; }
            SERVE_PORT="$2"
            shift 2
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "error: unknown argument '$1'" >&2
            usage >&2
            exit 1
            ;;
    esac
done

if [[ ${#TARGETS[@]} -eq 0 ]]; then
    if [[ -t 0 ]]; then
        interactive_select
    else
        usage
        exit 0
    fi
fi

need_nix
mkdir -p "${OUT_DIR}"
OUT_DIR="$(cd "${OUT_DIR}" && pwd)"
if [[ "${SITE_DIR}" != /* ]]; then
    SITE_DIR="$(pwd)/${SITE_DIR}"
fi

build_linux() {
    local host_arch
    host_arch="$(uname -m)"
    echo "==> Building local Linux ${host_arch} binaries via Nix devShell..."
    local make_targets="all"
    if [[ "${RUN_TESTS}" -eq 1 ]]; then
        make_targets="all test"
    fi
    (cd "${REPO_ROOT}" && nix develop --command make -C emu -j"$(nproc)" ${make_targets})

    local stage="${OUT_DIR}/linux-${host_arch}"
    mkdir -p "${stage}"
    cp -f "${REPO_ROOT}/emu/build/ivory-xl1200" "${stage}/"
    cp -f "${REPO_ROOT}/emu/build/libivory_core.so" "${stage}/"
    cp -f "${REPO_ROOT}/emu/build/ivory-fep-convert" "${stage}/"
    cp -f "${REPO_ROOT}/emu/xl1200.scm.example" "${stage}/"
    echo "==> Linux binaries staged in ${stage}/"
}

build_windows() {
    echo "==> Cross-compiling Windows x86_64 distribution via Nix .#mingw..."
    (cd "${REPO_ROOT}" && nix develop --command make -C prom prom overlay)
    (cd "${REPO_ROOT}" && nix develop .#mingw --command make -C emu TARGET_OS=windows -j"$(nproc)" all)
    (cd "${REPO_ROOT}" && nix develop .#mingw --command make -C emu TARGET_OS=windows dist-win)
    if [[ "${RUN_TESTS}" -eq 1 ]]; then
        (cd "${REPO_ROOT}" && nix develop .#mingw --command make -C emu TARGET_OS=windows test-win)
    fi

    local zip_path="${OUT_DIR}/ivory-xl1200-windows-x86_64.zip"
    rm -f "${zip_path}"
    local tmp_stage
    tmp_stage="$(mktemp -d)"
    trap 'rm -rf "${tmp_stage}"' RETURN
    mkdir -p "${tmp_stage}/ivory-xl1200-windows-x86_64"
    cp -r "${REPO_ROOT}/emu/build-win/dist/"* "${tmp_stage}/ivory-xl1200-windows-x86_64/"
    local pkg_ver
    pkg_ver="$(sed -n 's/^[[:space:]]*version = "\([^"]*\)";.*/\1/p' "${REPO_ROOT}/flake.nix" | head -n 1 || true)"
    : "${pkg_ver:=0.10.0}"
    sh "${REPO_ROOT}/scripts/stage-release-extras.sh" \
        --stage "${tmp_stage}/ivory-xl1200-windows-x86_64" \
        --prom-dir "${REPO_ROOT}/prom/build" \
        --platform windows \
        --arch x86_64 \
        --version "${pkg_ver}" \
        --repo-root "${REPO_ROOT}"

    (cd "${tmp_stage}" && nix develop "${REPO_ROOT}" --command zip -rq "${zip_path}" ivory-xl1200-windows-x86_64)
    echo "==> Windows x86_64 archive created: ${zip_path}"
}

build_linux_bundle() {
    local host_arch
    host_arch="$(uname -m)"
    echo "==> Building self-contained Linux ${host_arch} bundle via Nix (.#linux-bundle)..."
    local out_link="${OUT_DIR}/.result-linux-bundle"
    (cd "${REPO_ROOT}" && nix build .#linux-bundle -o "${out_link}")
    cp -f "${out_link}/ivory-xl1200-linux-${host_arch}.tar.gz" "${OUT_DIR}/"
    cp -f "${out_link}/ivory-xl1200-linux-${host_arch}.run" "${OUT_DIR}/"
    chmod +x "${OUT_DIR}/ivory-xl1200-linux-${host_arch}.run"
    rm -f "${out_link}"
    echo "==> Self-contained Linux bundles written:"
    echo "    ${OUT_DIR}/ivory-xl1200-linux-${host_arch}.tar.gz"
    echo "    ${OUT_DIR}/ivory-xl1200-linux-${host_arch}.run"
}

build_site() {
    local env_args=()
    if [[ -n "${REPO_URL}" ]]; then
        env_args+=(HUGO_PARAMS_REPOURL="${REPO_URL}")
    fi

    if [[ "${SERVE_SITE}" -eq 1 ]]; then
        echo "==> Starting Hugo live-reload server at http://127.0.0.1:${SERVE_PORT}/ (Ctrl+C to stop)"
        (cd "${REPO_ROOT}" && env "${env_args[@]}" nix develop --command hugo server --noBuildLock --renderToMemory --source "${REPO_ROOT}/site" --bind 127.0.0.1 --port "${SERVE_PORT}")
        return 0
    fi

    echo "==> Building static website with Hugo into ${SITE_DIR}..."
    rm -rf "${SITE_DIR}"
    (cd "${REPO_ROOT}" && env "${env_args[@]}" nix develop --command hugo --noBuildLock --source "${REPO_ROOT}/site" --destination "${SITE_DIR}" --minify)
    echo "==> Static website built: ${SITE_DIR}/index.html"
}

for target in "${TARGETS[@]}"; do
    case "${target}" in
        linux)
            build_linux
            ;;
        windows|win32)
            build_windows
            ;;
        linux-bundle)
            build_linux_bundle
            ;;
        site)
            build_site
            ;;
        all)
            build_linux
            build_windows
            build_linux_bundle
            build_site
            ;;
    esac
done

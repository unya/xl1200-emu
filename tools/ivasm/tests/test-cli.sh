#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# tests/test-cli.sh — CLI integration, flag validation, and real-media smoke tests for bin/ivasm.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IVASM_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
REPO_ROOT="$(cd "${IVASM_DIR}/../.." && pwd)"
IVASM="${IVASM_DIR}/bin/ivasm"

TMPDIR_CLI="$(mktemp -d /tmp/ivasm_cli_test.XXXXXX)"
trap 'rm -rf "${TMPDIR_CLI}"' EXIT

PASS=0
FAIL=0

pass() {
  PASS=$((PASS + 1))
  echo "  PASS $1"
}

fail() {
  FAIL=$((FAIL + 1))
  echo "  FAIL $1: $2" >&2
}

expect_exit() {
  local label="$1"
  local want_rc="$2"
  local want_pat="$3"
  shift 3
  local out_file="${TMPDIR_CLI}/cmd.out"
  local rc=0
  "$@" >"${out_file}" 2>&1 || rc=$?
  if [[ "${rc}" -ne "${want_rc}" ]]; then
    fail "${label}" "expected exit ${want_rc}, got ${rc} (output: $(head -n 3 "${out_file}"))"
    return
  fi
  if [[ -n "${want_pat}" ]] && ! grep -qF -- "${want_pat}" "${out_file}"; then
    fail "${label}" "output missing pattern '${want_pat}' (got: $(head -n 3 "${out_file}"))"
    return
  fi
  pass "${label}"
}

echo "=== [CLI] Running bin/ivasm integration & error-handling tests ==="

# 1. --help documents new flags & commands
expect_exit "cli-help" 0 "--disasm-only" "${IVASM}" --help

# 2. Assemble synthetic example .ibin for deterministic CLI tests
HELLO_IBIN="${TMPDIR_CLI}/hello.ibin"
HELLO_SYNC="${TMPDIR_CLI}/hello.sync.~1~"
expect_exit "cli-asm-hello-ibin" 0 "Assembled" "${IVASM}" asm "${IVASM_DIR}/examples/hello-ibin.lisp" -o "${HELLO_IBIN}"
cp "${HELLO_IBIN}" "${HELLO_SYNC}"

# 3. Negative CLI flag validation (mutually exclusive views, unknown opts, missing args -> exit 2)
expect_exit "cli-err-forms-summary" 2 "Mutually exclusive view flags" \
  "${IVASM}" unbin "${HELLO_IBIN}" --forms --summary
expect_exit "cli-err-forms-disasm-only" 2 "Mutually exclusive view flags" \
  "${IVASM}" unbin "${HELLO_IBIN}" --forms --disasm-only
expect_exit "cli-err-disasm-only-summary" 2 "Mutually exclusive view flags" \
  "${IVASM}" unbin "${HELLO_IBIN}" --disasm-only --summary
expect_exit "cli-err-unknown-opt" 2 "Unknown option for unbin" \
  "${IVASM}" unbin "${HELLO_IBIN}" --bogus-flag
expect_exit "cli-err-fn-missing-arg" 2 "requires a pattern argument" \
  "${IVASM}" unbin "${HELLO_IBIN}" --fn
expect_exit "cli-err-unknown-cmd" 2 "Unknown command" \
  "${IVASM}" bogus-subcommand

# 4. Synthetic .ibin & .sync.~1~ inspect, verify-roundtrip, and unbin modes
expect_exit "cli-inspect-ibin" 0 "IVASM-DOUBLE-PLUS-ONE" "${IVASM}" inspect "${HELLO_IBIN}"
expect_exit "cli-inspect-sync" 0 "Genera Ivory FASL v5" "${IVASM}" inspect "${HELLO_SYNC}"
expect_exit "cli-verify-roundtrip-ibin" 0 "OK verify-roundtrip" "${IVASM}" verify-roundtrip "${HELLO_IBIN}"
expect_exit "cli-unbin-default-raw" 0 "BIN-OP-FDEFINE" "${IVASM}" unbin "${HELLO_IBIN}"
expect_exit "cli-unbin-summary" 0 "Compiled functions : 3" "${IVASM}" unbin "${HELLO_IBIN}" --summary
expect_exit "cli-unbin-forms" 0 "(fdefine USER:IVASM-DOUBLE-PLUS-ONE" "${IVASM}" unbin "${HELLO_IBIN}" --forms
expect_exit "cli-unbin-disasm-only-fn" 0 "; --- Disassembly of USER:IVASM-DOUBLE-PLUS-ONE" \
  "${IVASM}" unbin "${HELLO_IBIN}" --disasm-only --fn "*double*"

# Verify --no-annotate actually removes inline entry/call annotations
OUT_ANN="${TMPDIR_CLI}/hello.ann.txt"
OUT_NOANN="${TMPDIR_CLI}/hello.noann.txt"
"${IVASM}" unbin "${HELLO_IBIN}" --disasm-only >"${OUT_ANN}"
"${IVASM}" unbin "${HELLO_IBIN}" --disasm-only --no-annotate >"${OUT_NOANN}"
if grep -qF "entry min=" "${OUT_ANN}" && ! grep -qF "entry min=" "${OUT_NOANN}"; then
  pass "cli-unbin-no-annotate-omits-inline-comments"
else
  fail "cli-unbin-no-annotate-omits-inline-comments" "expected entry min= in annotated but omitted in --no-annotate"
fi

# 5. Real local FrameThrower media smoke tests (skipped cleanly if absent)
FT_DIR="${REPO_ROOT}/genera-original/sys.sct/color/framethrower"
SYNC_FILE="${REPO_ROOT}/genera-original/sys.sct/ifep/i328-framethrower.sync.~1~"

if [[ -f "${FT_DIR}/probe.ibin.~17~" ]]; then
  expect_exit "cli-real-probe-inspect" 0 "Genera Ivory FASL v5" "${IVASM}" inspect "${FT_DIR}/probe.ibin.~17~"
  expect_exit "cli-real-probe-summary" 0 "Functions / Methods" "${IVASM}" unbin "${FT_DIR}/probe.ibin.~17~" --summary
  expect_exit "cli-real-probe-forms" 0 "UNBIN (--forms)" "${IVASM}" unbin "${FT_DIR}/probe.ibin.~17~" --forms
  expect_exit "cli-real-probe-disasm" 0 "; --- Disassembly of " "${IVASM}" unbin "${FT_DIR}/probe.ibin.~17~" --disasm-only
else
  echo "  SKIP real FrameThrower probe.ibin.~17~ (absent)"
fi

if [[ -f "${FT_DIR}/photon-hardware.ibin.~15~" ]]; then
  expect_exit "cli-real-photon-inspect" 0 "Genera Ivory FASL v5" "${IVASM}" inspect "${FT_DIR}/photon-hardware.ibin.~15~"
  expect_exit "cli-real-photon-summary" 0 "Top-level forms & data" "${IVASM}" unbin "${FT_DIR}/photon-hardware.ibin.~15~" --summary
  expect_exit "cli-real-photon-forms" 0 "UNBIN (--forms)" "${IVASM}" unbin "${FT_DIR}/photon-hardware.ibin.~15~" --forms
  expect_exit "cli-real-photon-forms-fn" 0 "PHOTON" \
    "${IVASM}" unbin "${FT_DIR}/photon-hardware.ibin.~15~" --forms --fn "*photon*"
else
  echo "  SKIP real FrameThrower photon-hardware.ibin.~15~ (absent)"
fi

if [[ -f "${FT_DIR}/command-queue.ibin.~17~" ]]; then
  expect_exit "cli-real-cmdq-summary" 0 "Functions / Methods" "${IVASM}" unbin "${FT_DIR}/command-queue.ibin.~17~" --summary
  expect_exit "cli-real-cmdq-disasm-multi-fn" 0 "; --- Disassembly of " \
    "${IVASM}" unbin "${FT_DIR}/command-queue.ibin.~17~" --disasm-only --fn "*queue*" --fn "*sync*"
else
  echo "  SKIP real FrameThrower command-queue.ibin.~17~ (absent)"
fi

if [[ -f "${FT_DIR}/microload-74.ibin" ]]; then
  expect_exit "cli-real-microload-inspect" 0 "Genera Ivory FASL v5" "${IVASM}" inspect "${FT_DIR}/microload-74.ibin"
  expect_exit "cli-real-microload-summary" 0 "Genera Ivory FASL v5" "${IVASM}" unbin "${FT_DIR}/microload-74.ibin" --summary
  expect_exit "cli-real-microload-forms-out" 0 "Unbinned" \
    "${IVASM}" unbin "${FT_DIR}/microload-74.ibin" --forms -o "${TMPDIR_CLI}/microload.forms.lisp"
  if grep -qF "UNBIN (--forms)" "${TMPDIR_CLI}/microload.forms.lisp"; then
    pass "cli-real-microload-forms-content"
  else
    fail "cli-real-microload-forms-content" "output file missing UNBIN (--forms)"
  fi
else
  echo "  SKIP real FrameThrower microload-74.ibin (absent)"
fi

if [[ -f "${SYNC_FILE}" ]]; then
  expect_exit "cli-real-sync-inspect" 0 "Genera Ivory FASL v5" "${IVASM}" inspect "${SYNC_FILE}"
  expect_exit "cli-real-sync-summary" 0 "Genera Ivory FASL v5" "${IVASM}" unbin "${SYNC_FILE}" --summary
  expect_exit "cli-real-sync-forms" 0 "UNBIN (--forms)" "${IVASM}" unbin "${SYNC_FILE}" --forms
  expect_exit "cli-real-sync-roundtrip" 0 "OK verify-roundtrip" "${IVASM}" verify-roundtrip "${SYNC_FILE}"
else
  echo "  SKIP real i328-framethrower.sync.~1~ (absent)"
fi

OG2_VBIN="${REPO_ROOT}/og2/sys.sct/mailer/mailboxes.vbin.~3~"
OG2_VLOD="${REPO_ROOT}/og2/usr/opt/VLM200/lib/symbolics/Genera-8-5.vlod"
OG2_INC_VLOD="${REPO_ROOT}/og2/usr/opt/VLM200/lib/symbolics/inc-clim-from-Genera-8-5.vlod"

if [[ -f "${OG2_VBIN}" ]]; then
  expect_exit "cli-real-og2-vbin-inspect" 0 "Genera Ivory FASL v5" "${IVASM}" inspect "${OG2_VBIN}"
  expect_exit "cli-real-og2-vbin-summary" 0 "Functions / Methods" "${IVASM}" unbin "${OG2_VBIN}" --summary
  expect_exit "cli-real-og2-vbin-roundtrip" 0 "OK verify-roundtrip" "${IVASM}" verify-roundtrip "${OG2_VBIN}" --format vbin
else
  echo "  SKIP real OpenGenera mailboxes.vbin.~3~ (absent)"
fi

if [[ -f "${OG2_VLOD}" ]]; then
  expect_exit "cli-real-og2-vlod-inspect" 0 "OpenGenera VLM World v2" "${IVASM}" inspect "${OG2_VLOD}"
  expect_exit "cli-real-og2-vlod-disasm-slice" 0 "dtp :nil" "${IVASM}" disasm "${OG2_VLOD}" --vma 0x08070000 --count 4
else
  echo "  SKIP real OpenGenera Genera-8-5.vlod (absent)"
fi

if [[ -f "${OG2_INC_VLOD}" ]]; then
  expect_exit "cli-real-og2-inc-vlod-inspect" 0 "incremental world / IDS" "${IVASM}" inspect "${OG2_INC_VLOD}"
else
  echo "  SKIP real OpenGenera inc-clim-from-Genera-8-5.vlod (absent)"
fi

echo "=== [CLI] ${PASS} passed, ${FAIL} failed ==="
[[ "${FAIL}" -eq 0 ]]

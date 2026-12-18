#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# End-to-end CLI smoke test for tools/doc-convert/bin/ivory-doc-convert.

set -euo pipefail

HERE="$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"
CLI="${HERE}/bin/ivory-doc-convert"
TMPDIR="$(mktemp -d)"
trap 'rm -rf "${TMPDIR}"' EXIT

echo "=== [CLI] Testing --help ==="
"${CLI}" --help | grep -q "Usage: ivory-doc-convert"

# Use an authentic local .sab file if available; otherwise skip real-file CLI checks
SAMPLE_SAB="${HERE}/../../genera-original/sys.sct/doc/installed-437/ansi-cl/ansi1.sab.~8~"
if [ ! -f "${SAMPLE_SAB}" ]; then
    echo "SKIP: authentic sample .sab not present locally (${SAMPLE_SAB})"
    exit 0
fi

echo "=== [CLI] Testing inspect ==="
"${CLI}" inspect "${SAMPLE_SAB}" | grep -q "CLOS:MAKE-LOAD-FORM"

echo "=== [CLI] Testing list ==="
"${CLI}" list "${SAMPLE_SAB}" --records | grep -q "CLOS:MAKE-LOAD-FORM"

echo "=== [CLI] Testing convert -> md, org, pdf ==="
"${CLI}" convert "${SAMPLE_SAB}" -f md -o "${TMPDIR}/ansi1.md"
"${CLI}" convert "${SAMPLE_SAB}" -f org -o "${TMPDIR}/ansi1.org"
"${CLI}" convert "${SAMPLE_SAB}" -f pdf -o "${TMPDIR}/ansi1.pdf"

grep -q "CLOS:MAKE-LOAD-FORM" "${TMPDIR}/ansi1.md"
grep -q "CLOS:MAKE-LOAD-FORM" "${TMPDIR}/ansi1.org"
test -s "${TMPDIR}/ansi1.pdf"

if command -v pdfinfo >/dev/null 2>&1; then
    echo "=== [CLI] Verifying PDF structure with pdfinfo ==="
    pdfinfo "${TMPDIR}/ansi1.pdf" | grep -q "Pages:"
fi

if command -v pdftotext >/dev/null 2>&1; then
    echo "=== [CLI] Verifying searchable PDF text with pdftotext ==="
    pdftotext "${TMPDIR}/ansi1.pdf" "${TMPDIR}/ansi1.txt"
    grep -q "CLOS:MAKE-LOAD-FORM" "${TMPDIR}/ansi1.txt"
fi

echo "CLI tests passed."

#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# fetch-linux-vlm.sh — clone the third-party linux-vlm (Open Genera VLM,
# GPL-3.0) sources into ./linux-vlm/ at the exact commit referenced by the
# docs (line references in AGENTS.md / docs/ assume this revision).
#
# linux-vlm is NOT part of this repository, is not vendored and is never
# linked into the emulator; it is only used as a local reading reference.
# The clean-room emulator (emu/) must not consult it (see emu/AGENTS.md).
#
# Usage: scripts/fetch-linux-vlm.sh [DEST]   (default: ./linux-vlm)
set -euo pipefail

REPO_URL='https://github.com/jjachemich/linux-vlm.git'
COMMIT='4157f06770e81684c98056a9591af1a68af84806'
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DEST="${1:-$ROOT/linux-vlm}"

command -v git >/dev/null || { echo "fetch-linux-vlm: git not found" >&2; exit 3; }

if [[ -d "$DEST/.git" ]]; then
  have="$(git -C "$DEST" rev-parse HEAD 2>/dev/null || true)"
  if [[ "$have" == "$COMMIT" ]]; then
    echo "linux-vlm already at $COMMIT ($DEST)"; exit 0
  fi
  echo "linux-vlm present at ${have:-unknown}; checking out $COMMIT"
  git -C "$DEST" fetch --quiet origin
else
  git clone "$REPO_URL" "$DEST"
fi
git -C "$DEST" -c advice.detachedHead=false checkout "$COMMIT"
echo "linux-vlm ready at $COMMIT ($DEST)"

#!/usr/bin/env bash
set -euo pipefail

# 1GB in kilobytes (1,048,576 KB)
MEM_LIMIT_KB=1048576

echo "[*] Step 1: Precompiling test binaries..."
cargo test --workspace --no-run

echo "[*] Step 2: Executing test suite under max 1GB host memory limit..."
if command -v prlimit >/dev/null 2>&1; then
    prlimit --as=$((MEM_LIMIT_KB * 1024)) cargo test --workspace -- --test-threads=4 "$@"
elif command -v ulimit >/dev/null 2>&1; then
    ( ulimit -v "$MEM_LIMIT_KB" && cargo test --workspace -- --test-threads=4 "$@" )
else
    cargo test --workspace -- --test-threads=4 "$@"
fi

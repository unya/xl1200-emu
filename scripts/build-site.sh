#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Convenience wrapper around scripts/build.sh site.
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "${SCRIPT_DIR}/build.sh" site "$@"

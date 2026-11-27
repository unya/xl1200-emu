#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# publish-history-cleanup.sh — Idempotent Jujutsu (jj) history cleanup for
# publishing the Ivory repository without proprietary/copyrighted Symbolics
# assets and without the removed Rust prototype from the first C11 commit on.
#
# Usage:
#   scripts/publish-history-cleanup.sh [--repo DIR] [--dry-run] [--yes] [--verify-only]
#
# What it does:
#   1. Verifies preconditions (jj repo, anchor commit nprkksnl, purge paths
#      already untracked in @ so rewriting ancestors never deletes local files).
#   2. Prints the current jj operation ID so the entire rewrite can be undone
#      with a single `jj op restore <id>`.
#   3. Purges third-party/proprietary asset paths from ALL commits in history.
#   4. Drops `archive/` and all Rust files (`crates/`, `Cargo.*`, `.cargo/`,
#      `scripts/test_1gb.sh`) starting at the first C11 emulator commit
#      (`nprkksnl`), keeping all earlier Rust history intact.
#   5. Strips Rust toolchain lines from `flake.nix` and `target/` from
#      `.gitignore` inside `nprkksnl` (and any descendant that re-introduced
#      them) using a temporary jj workspace so your working copy stays clean.
#   6. Abandons commits that became empty after purging assets.
#   7. Runs a full verification audit (also available standalone via --verify-only).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$SCRIPT_DIR/.." && pwd)"
DRY_RUN=0
ASSUME_YES=0
VERIFY_ONLY=0

ANCHOR="nprkksnl"
ANCHOR_DESC_PREFIX="chore(emu): archive xl1200-emu"

# Paths purged from ALL commits in history.
PURGE_PATHS=(
  "I_Machine"
  "bitsavers"
  "ivory-fep-roms"
  "docs/reference/macivory"
  "docs/reference/extracted"
  ".agents/survey_fs_explorer/internals_genera8.txt"
  ".agents/survey_fs_explorer/internals_storage.txt"
  ".agents/survey_fs_explorer/site_operations.txt"
  ".agents/survey_fs_explorer/xl_install_guide.txt"
  ".agents/survey_fs_explorer/xl_users_guide.txt"
  ".agents/teamwork_preview_spec_miner_ifep_cmds/ifep_sab_strings.txt"
  ".agents/teamwork_preview_spec_miner_ifep_cmds/site_ops_text.txt"
  ".agents/teamwork"
  ".agents/todos"
)

# Paths that must never appear anywhere in history (verified in step 7).
NEVER_TRACKED_PATHS=(
  "linux-vlm"
  "genera-original"
  "macivory"
  "og2"
  "genera-sys.sct"
)

# Paths dropped at the first C11 emulator commit (earlier history preserved).
ANCHOR_DROP_PATHS=(
  "archive"
  "crates"
  "Cargo.toml"
  "Cargo.lock"
  ".cargo"
  "scripts/test_1gb.sh"
)

usage() {
  sed -n '3,/^set -euo/p' "${BASH_SOURCE[0]}" | sed '$d; s/^# \{0,1\}//'
}

while (($#)); do
  case "$1" in
    --repo)
      shift
      [[ $# -gt 0 ]] || { echo "error: --repo requires a directory" >&2; exit 2; }
      REPO="$1"
      ;;
    --dry-run) DRY_RUN=1 ;;
    --yes|-y) ASSUME_YES=1 ;;
    --verify-only) VERIFY_ONLY=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "error: unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

command -v jj >/dev/null 2>&1 || { echo "error: jj not found in PATH" >&2; exit 1; }
[[ -d "$REPO/.jj" ]] || { echo "error: not a jj repository: $REPO" >&2; exit 1; }
REPO="$(cd "$REPO" && pwd)"
# jj resolves bare file patterns relative to $PWD even with -R; run from $REPO.
cd "$REPO"

j() {
  jj --no-pager -R "$REPO" "$@"
}

j_capture() {
  local __var="$1"
  shift
  local __out
  if ! __out="$(j "$@")"; then
    echo "error: jj command failed: jj --no-pager -R $REPO $*" >&2
    exit 1
  fi
  printf -v "$__var" '%s' "$__out"
}

run_j() {
  if ((DRY_RUN)); then
    printf '[dry-run] jj --no-pager -R %q' "$REPO"
    printf ' %q' "$@"
    printf '\n'
  else
    j "$@"
  fi
}

# Strip Rust toolchain packages & RUST_SRC_PATH from a flake.nix on stdin -> stdout.
strip_rust_from_flake() {
  python3 -c '
import re, sys
lines = sys.stdin.readlines()
out = []
for line in lines:
    if re.match(r"^\s*(cargo|rustc|rustfmt|clippy|rust-analyzer)\s*$", line):
        continue
    if "RUST_SRC_PATH" in line:
        continue
    out.append(line)
text = "".join(out)
# Clean up double blank lines left after removing RUST_SRC_PATH
text = re.sub(r"\n{3,}", "\n\n", text)
text = re.sub(r"\n\n(\s*\};)", r"\n\1", text)
sys.stdout.write(text)
'
}

# Strip "# Rust build artifacts" / "target/" block from a .gitignore on stdin -> stdout.
strip_rust_from_gitignore() {
  python3 -c '
import re, sys
text = sys.stdin.read()
text = re.sub(r"(?m)^# Rust build artifacts\r?\ntarget/\r?\n(\r?\n)?", "", text)
text = re.sub(r"(?m)^# Stale Rust build output[^\n]*\r?\n/target/\r?\n(\r?\n)?", "", text)
sys.stdout.write(text)
'
}

# Verify anchor commit identity.
check_anchor() {
  local desc
  desc="$(j log -r "$ANCHOR" --no-graph -T 'description.first_line()' 2>/dev/null || true)"
  if [[ -z "$desc" ]]; then
    echo "error: anchor change '$ANCHOR' not found in $REPO" >&2
    exit 1
  fi
  if [[ "$desc" != "$ANCHOR_DESC_PREFIX"* ]]; then
    echo "error: anchor change '$ANCHOR' description mismatch:" >&2
    echo "  got:      $desc" >&2
    echo "  expected: ${ANCHOR_DESC_PREFIX}..." >&2
    exit 1
  fi
}

verify_repo() {
  local failures=0
  echo "=== Verifying repository: $REPO ==="

  local conflicts
  j_capture conflicts log -r 'conflicts()' --no-graph -T 'change_id.short() ++ " " ++ description.first_line() ++ "\n"'
  if [[ -n "$conflicts" ]]; then
    echo "FAIL: unresolved conflicts exist:" >&2
    printf '%s\n' "$conflicts" >&2
    failures=$((failures + 1))
  else
    echo "PASS: zero conflicts across all commits"
  fi

  local p hits
  for p in "${PURGE_PATHS[@]}" "${NEVER_TRACKED_PATHS[@]}"; do
    j_capture hits log -r "files(root:\"$p\") & ~root()" --no-graph -T 'change_id.short() ++ "\n"'
    if [[ -n "$hits" ]]; then
      echo "FAIL: forbidden path still present in history: $p ($(wc -l <<<"$hits") commit(s))" >&2
      failures=$((failures + 1))
    fi
  done
  if ((failures == 0)); then
    echo "PASS: all purged & forbidden paths absent from entire history"
  fi

  local anchor_hits=0 fl
  for p in "${ANCHOR_DROP_PATHS[@]}"; do
    # Must be absent in ANCHOR's tree (deleting it in ANCHOR itself is expected in files()),
    # and untouched in every commit strictly after ANCHOR.
    j_capture fl file list -r "$ANCHOR" -- "root:$p"
    if [[ -n "$fl" ]]; then
      echo "FAIL: dropped path still in ${ANCHOR} tree: $p" >&2
      anchor_hits=$((anchor_hits + 1))
    fi
    j_capture hits log -r "files(root:\"$p\") & ${ANCHOR}+::" --no-graph -T 'change_id.short() ++ "\n"'
    if [[ -n "$hits" ]]; then
      echo "FAIL: dropped path still touched after ${ANCHOR}: $p" >&2
      anchor_hits=$((anchor_hits + 1))
    fi
  done
  if ((anchor_hits > 0)); then
    failures=$((failures + anchor_hits))
  else
    echo "PASS: archive/ and all Rust paths absent from ${ANCHOR} tree and all descendants"
  fi

  local file_list_tip rs_at_tip
  j_capture file_list_tip file list -r @
  rs_at_tip="$(printf '%s\n' "$file_list_tip" | grep -E '(^|/)Cargo\.(toml|lock)$|\.rs$' || true)"
  if [[ -n "$rs_at_tip" ]]; then
    echo "FAIL: Rust files still tracked in @:" >&2
    printf '%s\n' "$rs_at_tip" >&2
    failures=$((failures + 1))
  else
    echo "PASS: no *.rs or Cargo.* files tracked in @"
  fi

  local flake_tip flake_anchor flake_rust_tip flake_rust_anchor
  j_capture flake_tip file show -r @ root:flake.nix
  j_capture flake_anchor file show -r "$ANCHOR" root:flake.nix
  flake_rust_tip="$(printf '%s\n' "$flake_tip" | grep -inE 'rust|cargo' || true)"
  flake_rust_anchor="$(printf '%s\n' "$flake_anchor" | grep -inE 'rust|cargo' || true)"
  if [[ -n "$flake_rust_tip" || -n "$flake_rust_anchor" ]]; then
    echo "FAIL: rust/cargo references remain in flake.nix (@ or $ANCHOR):" >&2
    printf '%s\n%s\n' "$flake_rust_tip" "$flake_rust_anchor" >&2
    failures=$((failures + 1))
  else
    echo "PASS: flake.nix free of rust/cargo references at $ANCHOR and @"
  fi

  # Check tracked files in @ for confidential or proprietary Symbolics notices.
  local conf_hits
  conf_hits="$(
    cd "$REPO"
    printf '%s\n' "$file_list_tip" \
      | grep -v -E '^(THIRD_PARTY_NOTICES\.md|scripts/publish-history-cleanup\.sh)$' \
      | xargs -r -d '\n' grep -inE 'COMPANY CONFIDENTIAL|Copyright.*Symbolics, Inc|proprietary trade-secret' 2>/dev/null || true
  )"
  if [[ -n "$conf_hits" ]]; then
    echo "FAIL: confidential/proprietary Symbolics notice found in @:" >&2
    printf '%s\n' "$conf_hits" >&2
    failures=$((failures + 1))
  else
    echo "PASS: no confidential/proprietary Symbolics notices in @"
  fi

  if ((failures > 0)); then
    echo "=== VERIFICATION FAILED ($failures issue(s)) ===" >&2
    return 1
  fi
  echo "=== ALL VERIFICATION CHECKS PASSED ==="
  return 0
}

check_anchor

if ((VERIFY_ONLY)); then
  verify_repo
  exit $?
fi

# Guard: if local leftover target/ exists on disk, ensure .git/info/exclude ignores it
# so jj never auto-snapshots gigabytes of stale Rust build output when .gitignore drops target/.
if [[ -d "$REPO/target" && -d "$REPO/.git/info" ]]; then
  if ! grep -qx '/target/' "$REPO/.git/info/exclude" 2>/dev/null; then
    if ((DRY_RUN)); then
      echo "[dry-run] append /target/ to $REPO/.git/info/exclude"
    else
      printf '\n/target/\n' >> "$REPO/.git/info/exclude"
    fi
  fi
fi

# Safety guard: refuse to run if any purge path is still tracked in @.
# Otherwise restoring it from root() in ancestors would delete local files on disk!
tracked_purge=()
for p in "${PURGE_PATHS[@]}"; do
  j_capture fl file list -r @ -- "root:$p"
  if [[ -n "$fl" ]]; then
    tracked_purge+=("$p")
  fi
done
if ((${#tracked_purge[@]} > 0)); then
  echo "error: the following purge paths are still tracked in @:" >&2
  printf '  %s\n' "${tracked_purge[@]}" >&2
  echo "Add them to .gitignore and run 'jj file untrack' first so local copies are not deleted." >&2
  exit 1
fi

OP_ID="$(j op log -n 1 --no-graph -T 'id.short()')"
echo "Repository: $REPO"
echo "Anchor:     $ANCHOR ($(j log -r "$ANCHOR" --no-graph -T 'description.first_line()'))"
echo "Rollback:   jj --no-pager -R $(printf '%q' "$REPO") op restore $OP_ID"

if ((! DRY_RUN && ! ASSUME_YES)); then
  echo ""
  echo "This will rewrite jj history in $REPO (all commit IDs from root onward will change)."
  read -r -p "Type 'yes' to continue: " reply
  if [[ "$reply" != "yes" ]]; then
    echo "Aborted."
    exit 1
  fi
fi

declare -A TOUCHED_MAP=()

# ---------------------------------------------------------------------------
# Step 1: Purge asset paths from ALL history (oldest commit first)
# ---------------------------------------------------------------------------
echo "=== Step 1: Purging third-party/proprietary asset paths from history ==="
for p in "${PURGE_PATHS[@]}"; do
  j_capture cid_list log -r "files(root:\"$p\") & ~root()" --reversed --no-graph -T 'change_id ++ "\n"'
  while IFS= read -r cid; do
    [[ -z "$cid" ]] && continue
    echo "  purge $p in ${cid:0:12}"
    run_j restore --ignore-immutable --from 'root()' --into "$cid" -- "root:$p"
    TOUCHED_MAP["$cid"]=1
  done <<< "$cid_list"
done

# ---------------------------------------------------------------------------
# Step 2: Drop archive/ and all Rust paths starting at anchor commit
# ---------------------------------------------------------------------------
echo "=== Step 2: Dropping archive/ and Rust paths at $ANCHOR ==="
present_at_anchor=()
for p in "${ANCHOR_DROP_PATHS[@]}"; do
  j_capture fl file list -r "$ANCHOR" -- "root:$p"
  if [[ -n "$fl" ]]; then
    present_at_anchor+=("root:$p")
  fi
done
if ((${#present_at_anchor[@]} > 0)); then
  echo "  drop in $ANCHOR: ${present_at_anchor[*]}"
  run_j restore --ignore-immutable --from 'root()' --into "$ANCHOR" -- "${present_at_anchor[@]}"
fi

# Ensure no descendant of anchor re-added or retained any of those paths.
for p in "${ANCHOR_DROP_PATHS[@]}"; do
  j_capture dcid_list log -r "files(root:\"$p\") & ${ANCHOR}+::" --reversed --no-graph -T 'change_id ++ "\n"'
  while IFS= read -r cid; do
    [[ -z "$cid" ]] && continue
    j_capture fl file list -r "$cid" -- "root:$p"
    if [[ -n "$fl" ]]; then
      echo "  drop $p in descendant ${cid:0:12}"
      run_j restore --ignore-immutable --from 'root()' --into "$cid" -- "root:$p"
      TOUCHED_MAP["$cid"]=1
    fi
  done <<< "$dcid_list"
done

# ---------------------------------------------------------------------------
# Step 3: Strip Rust lines from flake.nix & .gitignore inside anchor (and any
#         descendant that still contains Rust lines in flake.nix)
# ---------------------------------------------------------------------------
echo "=== Step 3: Cleaning flake.nix and .gitignore in $ANCHOR (and descendants) ==="

# Snapshot pre-cleaned flake.nix for any commit in ANCHOR:: that modifies flake.nix
# and currently contains Rust lines, BEFORE editing ANCHOR so rewrites are conflict-free.
TMP_ROOT="$(mktemp -d /tmp/ivory-pubclean-XXXXXX)"
WS_SEQ=0
declare -a CREATED_WS=()
cleanup_tmp() {
  local name
  for name in "${CREATED_WS[@]:-}"; do
    [[ -n "$name" ]] && j workspace forget "$name" >/dev/null 2>&1 || true
  done
  rm -rf "$TMP_ROOT"
}
trap cleanup_tmp EXIT

# Include ANCHOR itself even if ANCHOR did not modify flake.nix, plus any
# descendant that modified flake.nix.
j_capture flake_desc_list log -r "files(root:\"flake.nix\") & ${ANCHOR}+::" --reversed --no-graph -T 'change_id ++ "\n"'
flake_cid_list="$(printf '%s\n%s\n' "$ANCHOR" "$flake_desc_list")"
declare -a NEED_FLAKE_CLEAN=()
while IFS= read -r cid; do
  [[ -z "$cid" ]] && continue
  if j file show -r "$cid" root:flake.nix 2>/dev/null | grep -qE '(^\s*(cargo|rustc|rustfmt|clippy|rust-analyzer)\s*$|RUST_SRC_PATH)'; then
    j file show -r "$cid" root:flake.nix | strip_rust_from_flake > "$TMP_ROOT/flake_${cid}.nix"
    NEED_FLAKE_CLEAN+=("$cid")
  fi
done <<< "$flake_cid_list"

NEED_GITIGNORE_CLEAN=0
if j file show -r "$ANCHOR" root:.gitignore 2>/dev/null | grep -qE '^(# Rust build artifacts|target/|/target/)$'; then
  j file show -r "$ANCHOR" root:.gitignore | strip_rust_from_gitignore > "$TMP_ROOT/gitignore_${ANCHOR}"
  NEED_GITIGNORE_CLEAN=1
fi

edit_in_workspace() {
  local target_cid="$1"
  local file_rel="$2"
  local src_file="$3"
  WS_SEQ=$((WS_SEQ + 1))
  local ws_name="pubclean_${WS_SEQ}"
  local ws="$TMP_ROOT/ws_${WS_SEQ}"
  if ((DRY_RUN)); then
    echo "[dry-run] workspace edit $file_rel in ${target_cid:0:12} -> jj squash --ignore-immutable --into $target_cid"
    return 0
  fi
  j workspace update-stale >/dev/null 2>&1 || true
  j workspace add --name "$ws_name" -r "$target_cid" "$ws" >/dev/null
  CREATED_WS+=("$ws_name")
  cp "$src_file" "$ws/$file_rel"
  ( cd "$ws" && jj --no-pager squash --ignore-immutable --into "$target_cid" -- "root:$file_rel" >/dev/null )
  j workspace forget "$ws_name" >/dev/null 2>&1 || true
  j workspace update-stale >/dev/null 2>&1 || true
  rm -rf "$ws"
}

if ((NEED_GITIGNORE_CLEAN)); then
  echo "  clean .gitignore in $ANCHOR"
  edit_in_workspace "$ANCHOR" ".gitignore" "$TMP_ROOT/gitignore_${ANCHOR}"
fi

for cid in "${NEED_FLAKE_CLEAN[@]}"; do
  # After cleaning ANCHOR, descendants that only edited unrelated lines may already be clean & conflict-free.
  if ((! DRY_RUN)) && [[ "$cid" != "$ANCHOR" ]]; then
    is_conf="$(j log -r "$cid & conflicts()" --no-graph -T 'change_id' 2>/dev/null || true)"
    has_rust=0
    j file show -r "$cid" root:flake.nix 2>/dev/null | grep -qE '(^\s*(cargo|rustc|rustfmt|clippy|rust-analyzer)\s*$|RUST_SRC_PATH)' && has_rust=1
    if [[ -z "$is_conf" && "$has_rust" -eq 0 ]]; then
      continue
    fi
  fi
  echo "  clean flake.nix in ${cid:0:12}"
  edit_in_workspace "$cid" "flake.nix" "$TMP_ROOT/flake_${cid}.nix"
done

# ---------------------------------------------------------------------------
# Step 4: Abandon commits that became empty after purging assets
# ---------------------------------------------------------------------------
echo "=== Step 4: Abandoning commits emptied by purge ==="
WC_CID="$(j log -r '@' --no-graph -T 'change_id')"
for cid in "${!TOUCHED_MAP[@]}"; do
  [[ "$cid" == "$WC_CID" ]] && continue
  is_empty="$(j log -r "$cid & empty()" --no-graph -T 'change_id' 2>/dev/null || true)"
  if [[ -n "$is_empty" ]]; then
    desc="$(j log -r "$cid" --no-graph -T 'description.first_line()')"
    echo "  abandon empty commit ${cid:0:12}: $desc"
    run_j abandon --ignore-immutable "$cid"
  fi
done

# ---------------------------------------------------------------------------
# Step 5: Self-verify
# ---------------------------------------------------------------------------
if ((DRY_RUN)); then
  echo "=== Dry run complete (no changes made) ==="
  exit 0
fi

if ! verify_repo; then
  echo "To roll back all changes: jj --no-pager -R $(printf '%q' "$REPO") op restore $OP_ID" >&2
  exit 1
fi

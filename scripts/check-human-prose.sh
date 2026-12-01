#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# check-human-prose.sh — Lint and guard human-written Markdown prose blocks.
#
# Protected syntaxes (outside fenced code blocks):
#   A) Blockquote alert:   > [!HUMAN] ... (entire contiguous '>' blockquote)
#   B) Comment fence:      <!-- HUMAN:START ... --> ... <!-- HUMAN:END -->
#
# Usage:
#   scripts/check-human-prose.sh [--against <rev>] [--vcs auto|jj|git] [files...]
#
# Modes:
#   Default (no --against): Verify balanced HUMAN:START/HUMAN:END markers across
#                           README.md, docs/**/*.md, and site/content/**/*.md
#                           (or explicit file paths).
#   --against <rev>:        Also verify that all protected human prose blocks
#                           are byte-for-byte unchanged compared to <rev>
#                           (detects edits, deletions, and LLM-authored additions).
#                           Set ALLOW_HUMAN_EDITS=1 when intentionally editing
#                           human prose yourself.

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

AGAINST=""
VCS="auto"
EXPLICIT_FILES=()

usage() {
  sed -n '3,21p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
  case "$1" in
    --against)
      [ $# -ge 2 ] || { echo "error: --against requires a revision" >&2; exit 2; }
      AGAINST="$2"
      shift 2
      ;;
    --vcs)
      [ $# -ge 2 ] || { echo "error: --vcs requires auto|jj|git" >&2; exit 2; }
      VCS="$2"
      shift 2
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    --)
      shift
      while [ $# -gt 0 ]; do
        EXPLICIT_FILES+=("$1")
        shift
      done
      ;;
    -*)
      echo "error: unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
    *)
      EXPLICIT_FILES+=("$1")
      shift
      ;;
  esac
done

# Extract protected human prose blocks from stdin.
# Prints structured verbatim blocks to stdout; exits 1 on marker syntax errors.
extract_human_blocks() {
  local label="$1"
  awk -v label="$label" '
    BEGIN {
      in_fence = 0
      fence_ch = ""
      fence_len = 0
      in_human_comment = 0
      in_human_quote = 0
      block_idx = 0
      err = 0
    }
    {
      raw = $0
      sub(/\r$/, "", raw)
      line = raw
      trimmed = line
      gsub(/^[[:space:]]+|[[:space:]]+$/, "", trimmed)

      # Track fenced code blocks (``` or ~~~) when not inside a blockquote
      if (!in_human_quote) {
        if (!in_fence) {
          if (match(trimmed, /^(`{3,}|~{3,})/)) {
            in_fence = 1
            fence_ch = substr(trimmed, 1, 1)
            fence_len = RLENGTH
            if (in_human_comment) {
              print line
            }
            next
          }
        } else {
          if (in_human_comment) {
            print line
          }
          if (substr(trimmed, 1, 1) == fence_ch) {
            # Closing fence: at least fence_len identical chars and only trailing spaces
            pat = "^" fence_ch "{" fence_len ",}$"
            if (trimmed ~ pat) {
              in_fence = 0
              fence_ch = ""
              fence_len = 0
            }
          }
          next
        }
      }

      # Inside Syntax A (> [!HUMAN]) blockquote
      if (in_human_quote) {
        if (line ~ /^[[:space:]]*>/) {
          print line
          next
        } else {
          print "<<<END-HUMAN-BLOCK>>>"
          in_human_quote = 0
        }
      }

      # Check Syntax B markers (case-insensitive)
      lower_trim = tolower(trimmed)
      if (lower_trim ~ /^<!--[[:space:]]*human:start([[:space:]].*)?-->$/) {
        if (in_human_comment) {
          printf "error: %s:%d: nested HUMAN:START marker\n", label, NR > "/dev/stderr"
          err = 1
          next
        }
        in_human_comment = 1
        block_idx++
        printf "<<<HUMAN-BLOCK #%d (fence)>>>\n", block_idx
        print line
        next
      }

      if (lower_trim ~ /^<!--[[:space:]]*human:end[[:space:]]*-->$/) {
        if (!in_human_comment) {
          printf "error: %s:%d: unmatched HUMAN:END marker\n", label, NR > "/dev/stderr"
          err = 1
          next
        }
        print line
        print "<<<END-HUMAN-BLOCK>>>"
        in_human_comment = 0
        next
      }

      if (in_human_comment) {
        print line
        next
      }

      # Check Syntax A opening line: > [!HUMAN] or > [!HUMAN] Optional title
      if (lower_trim ~ /^>[[:space:]]*\[!human\]([[:space:]].*)?$/) {
        in_human_quote = 1
        block_idx++
        printf "<<<HUMAN-BLOCK #%d (quote)>>>\n", block_idx
        print line
        next
      }
    }
    END {
      if (in_human_quote) {
        print "<<<END-HUMAN-BLOCK>>>"
      }
      if (in_human_comment) {
        printf "error: %s: unclosed HUMAN:START marker at EOF\n", label > "/dev/stderr"
        err = 1
      }
      exit err
    }
  '
}

list_workspace_md_files() {
  (
    cd "$REPO_ROOT"
    [ -f README.md ] && printf '%s\n' "README.md"
    if [ -d docs ]; then
      find docs \
        \( -path 'docs/reference' -o -path 'docs/reference/*' \) -prune -o \
        -type f -name '*.md' -print
    fi
    if [ -d site/content ]; then
      find site/content -type f -name '*.md' -print
    fi
  ) | LC_ALL=C sort -u
}

detect_vcs() {
  if [ "$VCS" != "auto" ]; then
    printf '%s\n' "$VCS"
    return 0
  fi
  if [ -d "$REPO_ROOT/.jj" ] && command -v jj >/dev/null 2>&1; then
    if jj --no-pager --ignore-working-copy -R "$REPO_ROOT" root >/dev/null 2>&1; then
      printf 'jj\n'
      return 0
    fi
  fi
  if command -v git >/dev/null 2>&1 && git -C "$REPO_ROOT" rev-parse --git-dir >/dev/null 2>&1; then
    printf 'git\n'
    return 0
  fi
  echo "error: neither jj nor git is usable in $REPO_ROOT" >&2
  exit 2
}

list_rev_md_files() {
  local vcs_kind="$1"
  local rev="$2"
  if [ "$vcs_kind" = "jj" ]; then
    jj --no-pager --ignore-working-copy -R "$REPO_ROOT" file list -r "$rev" 2>/dev/null \
      | awk '$0 == "README.md" || ($0 ~ /^(docs|site\/content)\/.*\.md$/ && $0 !~ /^docs\/reference\//)' \
      | LC_ALL=C sort -u
  else
    git -C "$REPO_ROOT" ls-tree -r --name-only "$rev" 2>/dev/null \
      | awk '$0 == "README.md" || ($0 ~ /^(docs|site\/content)\/.*\.md$/ && $0 !~ /^docs\/reference\//)' \
      | LC_ALL=C sort -u
  fi
}

show_rev_file() {
  local vcs_kind="$1"
  local rev="$2"
  local rel="$3"
  if [ "$vcs_kind" = "jj" ]; then
    jj --no-pager --ignore-working-copy -R "$REPO_ROOT" file show -r "$rev" "$rel" 2>/dev/null
  else
    git -C "$REPO_ROOT" show "${rev}:${rel}" 2>/dev/null
  fi
}

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# 1. Lint explicit or workspace Markdown files
lint_failed=0
block_total=0
files_checked=0

if [ ${#EXPLICIT_FILES[@]} -gt 0 ]; then
  FILES_TO_LINT=("${EXPLICIT_FILES[@]}")
else
  mapfile -t FILES_TO_LINT < <(list_workspace_md_files)
fi

for f in "${FILES_TO_LINT[@]}"; do
  if [ -f "$f" ]; then
    abs="$f"
  elif [ -f "$REPO_ROOT/$f" ]; then
    abs="$REPO_ROOT/$f"
  else
    echo "error: file not found: $f" >&2
    lint_failed=1
    continue
  fi
  files_checked=$((files_checked + 1))
  if ! extract_human_blocks "$f" < "$abs" > "$TMP_DIR/lint.out"; then
    lint_failed=1
    continue
  fi
  cnt="$(grep -c '^<<<HUMAN-BLOCK ' "$TMP_DIR/lint.out" || true)"
  block_total=$((block_total + cnt))
done

if [ "$lint_failed" -ne 0 ]; then
  exit 1
fi

if [ -z "$AGAINST" ]; then
  echo "check-human-prose: OK ($files_checked files checked, $block_total protected human block(s))"
  exit 0
fi

# 2. Diff immutability check against base revision
if [ "${ALLOW_HUMAN_EDITS:-0}" = "1" ]; then
  echo "check-human-prose: lint OK ($files_checked files, $block_total block(s)); diff check skipped via ALLOW_HUMAN_EDITS=1"
  exit 0
fi

VCS_KIND="$(detect_vcs)"

if [ ${#EXPLICIT_FILES[@]} -gt 0 ]; then
  mapfile -t ALL_FILES < <(printf '%s\n' "${EXPLICIT_FILES[@]}" | LC_ALL=C sort -u)
else
  mapfile -t ALL_FILES < <(
    {
      list_workspace_md_files
      list_rev_md_files "$VCS_KIND" "$AGAINST"
    } | LC_ALL=C sort -u
  )
fi

diff_failed=0
for rel in "${ALL_FILES[@]}"; do
  : > "$TMP_DIR/base.blocks"
  : > "$TMP_DIR/work.blocks"

  if show_rev_file "$VCS_KIND" "$AGAINST" "$rel" > "$TMP_DIR/base.raw"; then
    extract_human_blocks "$rel@$AGAINST" < "$TMP_DIR/base.raw" > "$TMP_DIR/base.blocks" || true
  fi

  if [ -f "$REPO_ROOT/$rel" ]; then
    extract_human_blocks "$rel" < "$REPO_ROOT/$rel" > "$TMP_DIR/work.blocks"
  elif [ -f "$rel" ]; then
    extract_human_blocks "$rel" < "$rel" > "$TMP_DIR/work.blocks"
  fi

  if ! cmp -s "$TMP_DIR/base.blocks" "$TMP_DIR/work.blocks"; then
    echo "error: protected human-written prose changed in $rel (against $AGAINST):" >&2
    diff -u --label "$rel ($AGAINST)" --label "$rel (working copy)" \
      "$TMP_DIR/base.blocks" "$TMP_DIR/work.blocks" >&2 || true
    diff_failed=1
  fi
done

if [ "$diff_failed" -ne 0 ]; then
  echo "hint: LLMs must never edit, remove, or author human prose blocks. Humans editing intentionally can pass ALLOW_HUMAN_EDITS=1." >&2
  exit 1
fi

echo "check-human-prose: OK against $AGAINST ($VCS_KIND; $files_checked files checked, $block_total protected human block(s) intact)"

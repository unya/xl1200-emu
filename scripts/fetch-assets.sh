#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# fetch-assets.sh — fetch the third-party reference material that this
# repository does NOT distribute (Symbolics manuals scanned by bitsavers,
# the MacIvory Support 4.2 disk image on archive.org, and text extracts
# derived from them). Every file is pinned by sha256 in scripts/assets.tsv.
#
# Usage: scripts/fetch-assets.sh [--docs] [--datasheets] [--macivory]
#                                [--extract-text] [--check] [--dry-run] [-h|--help]
#
#   --docs          download bitsavers Symbolics PDFs into I_Machine/ and bitsavers/
#   --datasheets    download XL1200/Merlin-II/VME chip datasheets into datasheets/
#   --macivory      download the MacIvory Support 4.2 HFS image from archive.org
#                   and extract docs/reference/macivory/{substrate,fep}/
#                   (needs hfsutils: hmount/hcopy/humount)
#   --extract-text  regenerate docs/reference/extracted/*.txt (needs poppler
#                   pdftotext and binutils strings; run after --docs)
#   --check         only verify sha256 of files already on disk (no network)
#   --dry-run       print what would be done; HEAD-probe URLs that would be
#                   downloaded; change nothing
#
# With no group flag, all groups are selected. Files that already exist with
# the expected sha256 are skipped. Downloads are polite: one request at a time
# with a 1 s pause (bitsavers asks mirrors/scrapers to be gentle).
#
# Environment:
#   BITSAVERS_MIRROR  fallback mirror used when https://bitsavers.org/ fails
#                     (default: https://www.mirrorservice.org/sites/www.bitsavers.org/,
#                     an official bitsavers mirror; set to "" to disable)
#   IVORY_ASSET_CACHE where the archive.org image is cached
#                     (default: ${XDG_CACHE_HOME:-$HOME/.cache}/ivory-assets)
#
# Notes:
#   * No ROM images are fetched. Boot PROM dumps (115988/115989) must be
#     supplied by the user (see README.md, "Files you must supply").
#   * docs/reference/extracted/ifep_sab_strings.txt is derived from an Open
#     Genera 2 source file (og2/.../ifep.sab.~52~) that is not downloadable;
#     it is regenerated only if you have that tree locally.
#   * The text extracts were produced with pdftotext's default (non -layout)
#     mode; that mode reproduces the pinned checksums byte-for-byte with
#     poppler 26.x. Other poppler versions may differ slightly (reported as
#     a checksum mismatch warning, the file is still written).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MANIFEST="$ROOT/scripts/assets.tsv"

MACIVORY_IMG_URL='https://archive.org/download/mac-ivory-support-4-2.img/MacIvorySupport4_2.img.gz'
MACIVORY_IMG_SHA256='214b5dbb1fffbd544c009456a869b4d01157d480e26d9f490fa98aa3831cb0f0'
CACHE="${IVORY_ASSET_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/ivory-assets}"

do_docs=0 do_ds=0 do_mac=0 do_text=0 check=0 dry=0
usage() { sed -n '3,/^set -euo/p' "${BASH_SOURCE[0]}" | sed '$d; s/^# \{0,1\}//'; }
while (($#)); do
  case "$1" in
    --docs) do_docs=1 ;;
    --datasheets) do_ds=1 ;;
    --macivory) do_mac=1 ;;
    --extract-text) do_text=1 ;;
    --check) check=1 ;;
    --dry-run) dry=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "fetch-assets: unknown option: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done
if ((do_docs + do_ds + do_mac + do_text == 0)); then do_docs=1 do_ds=1 do_mac=1 do_text=1; fi

cd "$ROOT"
need() { command -v "$1" >/dev/null 2>&1 || { echo "fetch-assets: '$1' not found (try: nix develop)" >&2; exit 3; }; }
need sha256sum

sha_of() { sha256sum "$1" | cut -d' ' -f1; }
valid() { [[ -f "$1" ]] && [[ "$(sha_of "$1")" == "$2" ]]; }
BITSAVERS_MIRROR="${BITSAVERS_MIRROR-https://www.mirrorservice.org/sites/www.bitsavers.org/}"
mirror_url() { # prints the mirror URL for a bitsavers URL, or nothing
  local u="$1"
  if [[ -n "$BITSAVERS_MIRROR" && "$u" == https://bitsavers.org/* ]]; then
    printf '%s\n' "${BITSAVERS_MIRROR%/}/${u#https://bitsavers.org/}"
  fi
}

ok=0 bad=0 missing=0 fetched=0 skipped=0
declare -a ROWS_DL=() ROWS_HFS=() ROWS_DER=()
while IFS=$'\t' read -r dest sha size url kind; do
  [[ -z "$dest" || "$dest" == \#* ]] && continue
  row="$dest"$'\t'"$sha"$'\t'"$size"$'\t'"$url"
  case "$kind" in
    download) ((do_docs)) && ROWS_DL+=("$row") ;;
    datasheet) ((do_ds)) && ROWS_DL+=("$row") ;;
    hfs-extract) ((do_mac)) && ROWS_HFS+=("$row") ;;
    derived) ((do_text)) && ROWS_DER+=("$row") ;;
    *) echo "fetch-assets: unknown kind '$kind' for $dest" >&2; exit 4 ;;
  esac
done < "$MANIFEST"

# ---------------------------------------------------------------- --check
if ((check)); then
  for row in "${ROWS_DL[@]}" "${ROWS_HFS[@]}" "${ROWS_DER[@]}"; do
    IFS=$'\t' read -r dest sha _ _ <<<"$row"
    if [[ ! -f "$dest" ]]; then echo "MISSING  $dest"; missing=$((missing + 1))
    elif valid "$dest" "$sha"; then ok=$((ok + 1))
    else echo "BAD      $dest"; bad=$((bad + 1)); fi
  done
  echo "fetch-assets --check: $ok ok, $missing missing, $bad bad"
  ((bad == 0 && missing == 0))
  exit
fi

# ---------------------------------------------------------------- --docs
first_dl=1
download() { # url dest sha
  local url="$1" dest="$2" sha="$3" tmp alt
  alt="$(mirror_url "$url")"
  ((first_dl)) || sleep 1
  first_dl=0
  if ((dry)); then
    local code code2=""
    code=$(curl -sIL -o /dev/null -w '%{http_code}' --max-time 30 "$url" || true)
    if [[ "$code" != 200 && -n "$alt" ]]; then
      sleep 1
      code2=" mirror:$(curl -sIL -o /dev/null -w '%{http_code}' --max-time 30 "$alt" || true)"
    fi
    echo "would fetch [$code$code2] $url -> $dest"
    return 0
  fi
  mkdir -p "$(dirname "$dest")"
  tmp="$dest.part"
  echo "fetch $url"
  if ! curl -fsSL --retry 3 --retry-delay 2 -o "$tmp" "$url"; then
    [[ -n "$alt" ]] || { echo "fetch-assets: download failed: $url" >&2; bad=$((bad + 1)); return 0; }
    sleep 1
    echo "  retrying via mirror $alt"
    curl -fsSL --retry 3 --retry-delay 2 -o "$tmp" "$alt" ||
      { echo "fetch-assets: download failed: $alt" >&2; bad=$((bad + 1)); return 0; }
  fi
  if [[ "$(sha_of "$tmp")" != "$sha" ]]; then
    echo "fetch-assets: sha256 mismatch for $dest (kept as $tmp)" >&2
    bad=$((bad + 1)); return 0
  fi
  mv -f "$tmp" "$dest"; fetched=$((fetched + 1))
}

if ((${#ROWS_DL[@]})); then
  need curl
  for row in "${ROWS_DL[@]}"; do
    IFS=$'\t' read -r dest sha _ url <<<"$row"
    if valid "$dest" "$sha"; then skipped=$((skipped + 1)); continue; fi
    download "$url" "$dest" "$sha"
  done
fi

# ---------------------------------------------------------------- --macivory
# Best effort: hfsutils keeps its "current volume" state in $HOME/.hcwd, so we
# run it with a private HOME. Text files (TEXT/KAHL sources under Substrate)
# are copied with `hcopy -t` (CR -> LF translation, data fork only); the FEP
# binaries (FLOD/IFEP) with `hcopy -r` (raw data fork).
if ((${#ROWS_HFS[@]})); then
  todo=()
  for row in "${ROWS_HFS[@]}"; do
    IFS=$'\t' read -r dest sha _ _ <<<"$row"
    if valid "$dest" "$sha"; then skipped=$((skipped + 1)); else todo+=("$row"); fi
  done
  if ((${#todo[@]})); then
    if ((dry)); then
      echo "would fetch $MACIVORY_IMG_URL and extract ${#todo[@]} file(s) with hfsutils"
    else
      need curl; need gzip; need hmount; need hcopy; need humount
      mkdir -p "$CACHE"
      gz="$CACHE/MacIvorySupport4_2.img.gz"
      if ! valid "$gz" "$MACIVORY_IMG_SHA256"; then
        echo "fetch $MACIVORY_IMG_URL"
        curl -fsSL --retry 3 --retry-delay 2 -o "$gz.part" "$MACIVORY_IMG_URL"
        [[ "$(sha_of "$gz.part")" == "$MACIVORY_IMG_SHA256" ]] ||
          { echo "fetch-assets: sha256 mismatch for MacIvory image" >&2; exit 5; }
        mv -f "$gz.part" "$gz"
      fi
      work="$(mktemp -d)"
      trap 'HOME="$work" humount >/dev/null 2>&1 || true; rm -rf "$work"' EXIT
      gzip -dc "$gz" > "$work/macivory.img"
      HOME="$work" hmount "$work/macivory.img" >/dev/null
      for row in "${todo[@]}"; do
        IFS=$'\t' read -r dest sha _ url <<<"$row"
        hfspath="${url#*#}"
        mode=-t; [[ "$dest" == */fep/* ]] && mode=-r
        mkdir -p "$(dirname "$dest")"
        HOME="$work" hcopy "$mode" "$hfspath" "$dest"
        if valid "$dest" "$sha"; then fetched=$((fetched + 1))
        else echo "fetch-assets: sha256 mismatch for $dest" >&2; bad=$((bad + 1)); fi
      done
      HOME="$work" humount >/dev/null
    fi
  fi
fi

# ---------------------------------------------------------------- --extract-text
if ((${#ROWS_DER[@]})); then
  for row in "${ROWS_DER[@]}"; do
    IFS=$'\t' read -r dest sha _ src <<<"$row"
    if valid "$dest" "$sha"; then skipped=$((skipped + 1)); continue; fi
    file="${src%%#*}"
    if [[ ! -f "$file" ]]; then
      echo "skip     $dest (source $file not present)"; continue
    fi
    if ((dry)); then echo "would derive $dest <- $src"; continue; fi
    mkdir -p "$(dirname "$dest")"
    if [[ "$file" == *.pdf ]]; then
      need pdftotext
      range=()
      if [[ "$src" == *'#pages='* ]]; then
        pages="${src##*#pages=}"; range=(-f "${pages%-*}" -l "${pages#*-}")
      fi
      pdftotext "${range[@]}" "$file" "$dest"
    else
      need strings
      strings -n 4 "$file" > "$dest"
    fi
    if valid "$dest" "$sha"; then fetched=$((fetched + 1))
    else echo "warning: $dest regenerated but differs from the pinned sha256 (tool version?)" >&2; fi
  done
fi

echo "fetch-assets: $fetched written, $skipped already valid, $bad checksum failures$( ((dry)) && echo ' (dry run)')"
((bad == 0))

#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# build-xl1200-patch-tape.sh — build a repeatable Genera 8.3 Distribution .TAPE
# (and optional SIMH .tap and FEPFS disk image) bundling the MIT-licensed
# XL1200-EMU support system plus curated community Genera 8.3 patches.
#
# Usage: scripts/build-xl1200-patch-tape.sh [OPTIONS]
#
#   --fetch                 auto-fetch external patch repos into cache dir
#                           if absent (default unless --no-fetch or --emu-only)
#   --no-fetch              fail if external patch repos are missing instead of
#                           running git clone
#   --emu-only              build a standalone MIT-only tape containing only
#                           XL1200-EMU + INSTPTCH.LISP (no external patches)
#   --out-dir <dir>         output directory for PATCHES.TAPE and INSTPTCH.LISP
#                           (default: dist/patches)
#   --inject-disk <disk>    inject PATCHES.TAPE (binary) + INSTPTCH.LISP (--text)
#                           into an existing FEPFS disk image
#   --create-fep-disk <out> create a standalone FEPFS disk image (FEP8:) and
#                           inject PATCHES.TAPE + INSTPTCH.LISP
#   --fep-size-mb <N>       size in MiB for --create-fep-disk (default: 4)
#   --simh-tap <out.tap>    wrap PATCHES.TAPE into an 8192-byte SIMH .tap for
#                           --scsi-tape 5:
#   --fep-convert <path>    path to ivory-fep-convert binary
#                           (default: emu/build/ivory-fep-convert)
#   -h, --help              show this help message
#
# Systems included on PATCHES.TAPE:
#   1. XL1200-EMU            MIT-licensed IVPV (idle/mouse/RPC/HOST:/clip/time) & IVFB support (always)
#   2. XL1200-PATCHES        Tier 1 + safe Tier 2 Genera 8.3 patches + examples
#   3. XL1200-XLIB-PATCHES   Optional X11/CLX patches (opt-in via :xlib t)
#   4. XL1200-BIG-LMFS-PATCH Optional Big LMFS patch (opt-in via :big-lmfs t)
#
# Notes:
#   * External repositories are cloned into git-ignored patches/external/ at
#     pinned commits and are NEVER copied into git-tracked repository paths.
#   * y2k-parser.lisp is SCT-wrapped in a temporary staging directory under
#     LC_ALL=C using raw binary concatenation so every embedded LispM byte
#     (including 0x1C <= characters) is preserved verbatim.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

PATCHES_REPO_URL="https://github.com/LispEngineer/genera-patches.git"
PATCHES_REPO_SHA="0eaf0cff00114d29513a1b5c9c6a80e404976bb3"
SRC_REPO_URL="https://github.com/LispEngineer/genera-src.git"
SRC_REPO_SHA="5890d062a23c1c9fd65cb3422ad2c121c82d86e0"

PATCHES_CACHE_ROOT="${XDG_CACHE_HOME:-$HOME/.cache}/ivory-patches/external"
PATCHES_DIR="$PATCHES_CACHE_ROOT/lisp-engineer-genera-patches"
SRC_DIR="$PATCHES_CACHE_ROOT/lisp-engineer-genera-src"
if [[ -d "$ROOT/patches/external/lisp-engineer-genera-patches" && ! -d "$PATCHES_DIR" ]]; then
  PATCHES_DIR="$ROOT/patches/external/lisp-engineer-genera-patches"
fi
if [[ -d "$ROOT/patches/external/lisp-engineer-genera-src" && ! -d "$SRC_DIR" ]]; then
  SRC_DIR="$ROOT/patches/external/lisp-engineer-genera-src"
fi
EMU_LISP_DIR="$ROOT/lisp/xl1200-emu"

fetch_mode="auto"
emu_only=0
out_dir="$ROOT/dist/patches"
inject_disk=""
create_fep_disk=""
fep_size_mb=4
simh_tap=""
fep_convert="$ROOT/emu/build/ivory-fep-convert"
if [[ ! -x "$fep_convert" ]]; then
  for _cand in "$ROOT/ivory-fep-convert" "$ROOT/ivory-fep-convert.exe" "$ROOT/bin/ivory-fep-convert"; do
    if [[ -f "$_cand" ]]; then
      fep_convert="$_cand"
      break
    fi
  done
fi

usage() {
  sed -n '3,/^set -euo/p' "${BASH_SOURCE[0]}" | sed '$d; s/^# \{0,1\}//'
}

die() {
  echo "build-xl1200-patch-tape: $*" >&2
  exit 1
}

need_arg() {
  if (($# < 2)) || [[ -z "$2" ]]; then
    echo "build-xl1200-patch-tape: option '$1' requires an argument" >&2
    usage >&2
    exit 2
  fi
}

while (($#)); do
  case "$1" in
    --fetch)
      fetch_mode="fetch"
      ;;
    --no-fetch)
      fetch_mode="no-fetch"
      ;;
    --emu-only)
      emu_only=1
      ;;
    --out-dir)
      need_arg "$@"
      out_dir="$2"
      shift
      ;;
    --inject-disk)
      need_arg "$@"
      inject_disk="$2"
      shift
      ;;
    --create-fep-disk)
      need_arg "$@"
      create_fep_disk="$2"
      shift
      ;;
    --fep-size-mb)
      need_arg "$@"
      fep_size_mb="$2"
      shift
      ;;
    --simh-tap)
      need_arg "$@"
      simh_tap="$2"
      shift
      ;;
    --fep-convert)
      need_arg "$@"
      fep_convert="$2"
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "build-xl1200-patch-tape: unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
  shift
done

if ! [[ "$fep_size_mb" =~ ^[1-9][0-9]*$ ]]; then
  die "--fep-size-mb must be a positive integer (got '$fep_size_mb')"
fi

if [[ ! -x "$fep_convert" ]]; then
  die "ivory-fep-convert not found or not executable at '$fep_convert' (build with: nix develop --command make -C emu build/ivory-fep-convert)"
fi

if [[ -n "$inject_disk" && ! -f "$inject_disk" ]]; then
  die "--inject-disk target does not exist: '$inject_disk'"
fi

ensure_external_repo() {
  local dir="$1" url="$2" sha="$3" label="$4"
  if [[ -d "$dir" ]]; then
    if [[ -d "$dir/.git" ]] && command -v git >/dev/null 2>&1; then
      local cur
      cur="$(git -C "$dir" rev-parse HEAD 2>/dev/null || true)"
      if [[ -n "$cur" && "$cur" != "$sha" ]]; then
        echo "build-xl1200-patch-tape: warning: $label is at $cur (expected pinned $sha)" >&2
      fi
    fi
    return 0
  fi

  if [[ "$fetch_mode" == "no-fetch" ]]; then
    die "missing external repository '$dir' ($label). Run without --no-fetch (or pass --fetch) to clone pinned commits into patches/external/, or pass --emu-only for a standalone MIT XL1200-EMU tape."
  fi

  command -v git >/dev/null 2>&1 || die "'git' is required to fetch $label"
  mkdir -p "$(dirname "$dir")"
  echo "Fetching $label ($url @ $sha)..."
  git clone "$url" "$dir"
  git -C "$dir" checkout --detach "$sha"
}

if ((emu_only == 0)); then
  ensure_external_repo "$PATCHES_DIR" "$PATCHES_REPO_URL" "$PATCHES_REPO_SHA" "LispEngineer/genera-patches"
  ensure_external_repo "$SRC_DIR" "$SRC_REPO_URL" "$SRC_REPO_SHA" "LispEngineer/genera-src"
fi

STAGE="$(mktemp -d "${TMPDIR:-/tmp}/xl1200-patch-tape.XXXXXX")"
trap 'rm -rf "$STAGE"' EXIT

MANIFEST="$STAGE/manifest.tsv"
: > "$MANIFEST"

add_manifest() {
  local logical_path="$1" host_path="$2" mode="$3" system_name="$4"
  if [[ ! -f "$host_path" ]]; then
    die "missing source file for '$logical_path': $host_path"
  fi
  printf '%s\t%s\t%s\t%s\n' "$logical_path" "$host_path" "$mode" "$system_name" >> "$MANIFEST"
}

# ---------------------------------------------------------------------------
# 1. Always include MIT-licensed XL1200-EMU ("XL1200 Emulator Support")
# ---------------------------------------------------------------------------
add_manifest "SYS:SITE;XL1200-EMU.SYSTEM.1"    "$EMU_LISP_DIR/xl1200-emu.system" "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;SYSDCL.LISP.1"    "$EMU_LISP_DIR/sysdcl.lisp"       "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;PKGDCL.LISP.1"    "$EMU_LISP_DIR/pkgdcl.lisp"       "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;PV-DEFS.LISP.1"   "$EMU_LISP_DIR/pv-defs.lisp"      "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;PV-WIRED.LISP.1"  "$EMU_LISP_DIR/pv-wired.lisp"     "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;IVPV.LISP.1"      "$EMU_LISP_DIR/ivpv.lisp"         "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;PV-RPC.LISP.1"    "$EMU_LISP_DIR/pv-rpc.lisp"       "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;PV-HOST-FS.LISP.1" "$EMU_LISP_DIR/pv-host-fs.lisp"  "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;IVFB.LISP.1"      "$EMU_LISP_DIR/ivfb.lisp"         "text" "XL1200-EMU"
add_manifest "SYS:XL1200-EMU;COMMANDS.LISP.1"  "$EMU_LISP_DIR/commands.lisp"     "text" "XL1200-EMU"
if [[ -f "$EMU_LISP_DIR/framethrower-hd-sync.lisp" ]]; then
  add_manifest "SYS:XL1200-EMU;FRAMETHROWER-HD-SYNC.LISP.1" "$EMU_LISP_DIR/framethrower-hd-sync.lisp" "text" "XL1200-EMU-EXTRAS"
fi

# ---------------------------------------------------------------------------
# 2. Full 4-system patch bundle (when not --emu-only)
# ---------------------------------------------------------------------------
write_patch_system_files() {
  cat > "$STAGE/xl1200-patches.system" <<'EOF'
;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; System declaration locator for XL1200-Patches.

(sct:set-system-source-file "XL1200-Patches" "SYS:XL1200-PATCHES;SYSDCL.LISP")
EOF

  cat > "$STAGE/sysdcl.lisp" <<'EOF'
;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; System definition for XL1200-Patches (curated Genera 8.3 Tier 1 & Tier 2 patches).

(sct:defsystem xl1200-patches
    (:pretty-name "XL1200 Curated Genera 8.3 Patches"
     :default-pathname "SYS:XL1200-PATCHES;"
     :maintain-journals nil
     :patchable nil
     :distribute-sources t
     :distribute-binaries t
     :source-category :basic)
  (:module loader
   ("loader"))
  (:module tier1
   ("y2k-fix"
    "comm-chip-hung-fix"
    "fepfs-patch"
    "copy-world-patch"
    "newer-ftp-patch"
    "pw-disable-patch"))
  (:module tier2-pre
   ("show-file-with-line-numbers"
    "tape-simulation"))
  (:module tier2-post
   ("tape-spec-patch"
    "y2k-parser")
   (:in-order-to (:compile :load) (:load tier2-pre)))
  (:module example-lisp
   ("SYS:XL1200-PATCHES;EXAMPLES;KBD-REPEAT.LISP"
    "SYS:XL1200-PATCHES;EXAMPLES;LISPM-INIT.LISP")
   (:type :lisp-example))
  (:module example-text
   ("SYS:XL1200-PATCHES;EXAMPLES;LMFS-BACKUP-TO-LINUX.TEXT")
   (:type :text)))
EOF

  cat > "$STAGE/xl1200-xlib-patches.system" <<'EOF'
;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; System declaration locator for XL1200-Xlib-Patches.

(sct:set-system-source-file "XL1200-Xlib-Patches" "SYS:XL1200-PATCHES;XLIB-SYSDCL.LISP")
EOF

  cat > "$STAGE/xlib-sysdcl.lisp" <<'EOF'
;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Optional X11/CLX patches for Genera 8.3.

(sct:defsystem xl1200-xlib-patches
    (:pretty-name "XL1200 X11/CLX Optional Patches"
     :default-pathname "SYS:XL1200-PATCHES;"
     :maintain-journals nil
     :patchable nil
     :distribute-sources t
     :distribute-binaries t
     :source-category :basic)
  (:serial
    "xlib-patch"
    "set-x-kb-map"))
EOF

  cat > "$STAGE/xl1200-big-lmfs-patch.system" <<'EOF'
;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; System declaration locator for XL1200-Big-LMFS-Patch.

(sct:set-system-source-file "XL1200-Big-LMFS-Patch" "SYS:XL1200-PATCHES;BIG-LMFS-SYSDCL.LISP")
EOF

  cat > "$STAGE/big-lmfs-sysdcl.lisp" <<'EOF'
;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Optional Big LMFS file patch for Genera 8.3.

(sct:defsystem xl1200-big-lmfs-patch
    (:pretty-name "XL1200 Big LMFS Optional Patch"
     :default-pathname "SYS:XL1200-PATCHES;"
     :maintain-journals nil
     :patchable nil
     :distribute-sources t
     :distribute-binaries t
     :source-category :basic)
  (:serial
    "big-lmfs-file-patch"))
EOF

  cat > "$STAGE/loader.lisp" <<'EOF'
;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Loader and binary re-export driver for XL1200-Emu and curated Genera 8.3 patches.

(defpackage xl1200-patches
  (:use :scl)
  (:export #:install
           #:export-binary-distribution))

(in-package "XL1200-PATCHES")

(defparameter *tier1-patches*
  '(("Y2K-FIX"            nil)
    ("COMM-CHIP-HUNG-FIX" nil)
    ("FEPFS-PATCH"        nil)
    ("COPY-WORLD-PATCH"   nil)
    ("NEWER-FTP-PATCH"    nil)
    ("PW-DISABLE-PATCH"   nil)))

(defparameter *tier2-patches*
  '(("SHOW-FILE-WITH-LINE-NUMBERS" nil)
    ("TAPE-SIMULATION"             "USER")
    ("TAPE-SPEC-PATCH"             nil)
    ("Y2K-PARSER"                  nil)))

(defparameter *xlib-patches*
  '(("XLIB-PATCH"   nil)
    ("SET-X-KB-MAP" nil)))

(defparameter *big-lmfs-patches*
  '(("BIG-LMFS-FILE-PATCH" nil)))

(defun load-or-compile-patch (name &key (compile t) (package nil))
  (let* ((lisp-path (fs:parse-pathname (format nil "SYS:XL1200-PATCHES;~A.LISP" name)))
         (ibin-path (fs:parse-pathname (format nil "SYS:XL1200-PATCHES;~A.IBIN" name)))
         (has-lisp (probe-file lisp-path))
         (has-ibin (probe-file ibin-path))
         (ibin-fresh-p
           (and has-ibin
                (not (eq compile :force))
                (or (null has-lisp)
                    (let ((ibin-date (scl:ignore-errors (file-write-date has-ibin)))
                          (lisp-date (scl:ignore-errors (file-write-date has-lisp))))
                      (or (null ibin-date)
                          (null lisp-date)
                          (>= ibin-date lisp-date)))))))
    (cond
      (ibin-fresh-p
       (format t "~&;;; Loading precompiled ~A...~%" has-ibin)
       (if package
           (load has-ibin :verbose t :package package)
           (load has-ibin :verbose t)))
      ((and compile has-lisp)
       (format t "~&;;; Compiling and loading ~A...~%" has-lisp)
       (let* ((*package* (if package (find-package package) *package*))
              (compiled (compile-file has-lisp)))
         (if package
             (load (or compiled ibin-path) :verbose t :package package)
             (load (or compiled ibin-path) :verbose t))))
      (has-lisp
       (format t "~&;;; Loading source ~A...~%" has-lisp)
       (if package
           (load has-lisp :verbose t :package package)
           (load has-lisp :verbose t)))
      (t
       (warn "Patch ~A not found at ~A or ~A; skipping." name ibin-path lisp-path)))))

(defun register-system-pointer (pathname)
  (when (probe-file pathname)
    (load pathname :verbose nil)))

(defun load-patch-group (entries &key (compile t))
  (dolist (entry entries)
    (load-or-compile-patch (first entry)
                           :compile compile
                           :package (second entry))))

(defun install (&key (emu t) (patches t) (tier2 t)
                     (xlib nil) (big-lmfs nil)
                     (compile t) (save-world nil))
  "Compile and/or load XL1200-Emu and curated Genera 8.3 patches in dependency order."
  (let ((sys:inhibit-fdefine-warnings :just-warn))
    (when emu
      (format t "~&;;; === Step 1: XL1200-Emu (IVPV Waves 1B-3 & IVFB Support) ===~%")
      (register-system-pointer "SYS:SITE;XL1200-EMU.SYSTEM")
      (if (or compile
              (null (probe-file "SYS:XL1200-EMU;IVPV.IBIN"))
              (null (probe-file "SYS:XL1200-EMU;COMMANDS.IBIN")))
          (sct:compile-system "XL1200-Emu"
                              :recompile (eq compile :force)
                              :reload t
                              :query :no-confirm
                              :no-warn :just-warn
                              :load-patches nil)
          (sct:load-system "XL1200-Emu"
                           :query :no-confirm
                           :no-warn :just-warn
                           :load-patches nil)))
    (when patches
      (format t "~&;;; === Step 2: XL1200-Patches Tier 1 ===~%")
      (register-system-pointer "SYS:SITE;XL1200-PATCHES.SYSTEM")
      (load-patch-group *tier1-patches* :compile compile)
      (when tier2
        (format t "~&;;; === Step 3: XL1200-Patches Tier 2 (Safe) ===~%")
        (load-patch-group *tier2-patches* :compile compile)))
    (when xlib
      (format t "~&;;; === Optional: XL1200-Xlib-Patches ===~%")
      (register-system-pointer "SYS:SITE;XL1200-XLIB-PATCHES.SYSTEM")
      (load-patch-group *xlib-patches* :compile compile))
    (when big-lmfs
      (format t "~&;;; === Optional: XL1200-Big-LMFS-Patch ===~%")
      (register-system-pointer "SYS:SITE;XL1200-BIG-LMFS-PATCH.SYSTEM")
      (load-patch-group *big-lmfs-patches* :compile compile))
    (when save-world
      (let ((target (if (or (stringp save-world) (pathnamep save-world))
                        (fs:parse-pathname save-world)
                        (fs:parse-pathname "FEP7:>Inc-Patched.ilod"))))
        (format t "~&;;; Saving incremental world to ~A...~%" target)
        (si:disk-save target t)))
    (format t "~&~%;;; ============================================================~%")
    (format t ";;; XL1200 patch installation complete.~%")
    (format t ";;;   XL1200-Emu:            ~:[skipped~;loaded~]~%" emu)
    (format t ";;;   Tier 1 patches:        ~:[skipped~;loaded~]~%" patches)
    (format t ";;;   Tier 2 patches:        ~:[skipped~;loaded~]~%" (and patches tier2))
    (format t ";;;   XL1200-Xlib-Patches:   ~:[skipped (opt-in :xlib t)~;loaded~]~%" xlib)
    (format t ";;;   XL1200-Big-LMFS-Patch: ~:[skipped (opt-in :big-lmfs t)~;loaded~]~%" big-lmfs)
    (format t ";;;~%;;; Recommended next steps:~%")
    (format t ";;;   1. Show Emulator Status~%")
    (format t ";;;   2. Save World Incremental FEP7:>Inc-Patched.ilod~%")
    (format t ";;;   3. Optional: (xl1200-patches:install :emu nil :patches nil :xlib t)~%")
    (format t ";;;   4. Optional: (xl1200-patches:export-binary-distribution)~%")
    (format t ";;; ============================================================~%")
    t))

(defun export-binary-distribution (&key (systems '("XL1200-Emu"
                                                   "XL1200-Patches"
                                                   "XL1200-Xlib-Patches"
                                                   "XL1200-Big-LMFS-Patch"))
                                        (use-disk t))
  "Write a Genera-authored binary+source distribution tape via DIS::WRITE-DISTRIBUTION-ON-TAPE."
  (let ((medium (ecase use-disk
                  ((t :disk) :disk)
                  ((nil :tape) :tape)
                  (:floppy :floppy)))
        (specs nil))
    (dolist (ptr '("SYS:SITE;XL1200-EMU.SYSTEM"
                   "SYS:SITE;XL1200-PATCHES.SYSTEM"
                   "SYS:SITE;XL1200-XLIB-PATCHES.SYSTEM"
                   "SYS:SITE;XL1200-BIG-LMFS-PATCH.SYSTEM"))
      (register-system-pointer ptr))
    (dolist (sys-name systems)
      (let ((sys (sct:find-system-named sys-name nil nil)))
        (if sys
            (push (list sys :newest nil) specs)
            (warn "System ~S is not defined; omitting from distribution." sys-name))))
    (setq specs (nreverse specs))
    (unless specs
      (error "No valid systems found to distribute from ~S." systems))
    (dis::write-distribution-on-tape
      specs medium
      :query :no-confirm
      :include-patches nil
      :include-journals nil
      :include-components nil
      :distribute-sources t
      :distribute-binaries t
      :source-category :basic)))
EOF
}

wrap_y2k_parser() {
  local src="$SRC_DIR/xl/y2k-parser.lisp"
  local dst="$STAGE/y2k-parser.lisp"
  [[ -f "$src" ]] || die "missing y2k-parser.lisp at '$src'"

  # Strip ONLY line 1 (original mode line) and prepend authentic Genera 8.3 SCT
  # private patch headers using raw binary concatenation under LC_ALL=C so every
  # byte in the body (especially embedded LispM 0x1C <= bytes) is preserved verbatim.
  {
    printf '%s\n' \
      ';;; -*- Mode: LISP; Syntax: Common-Lisp; Package: USER; Base: 10; Patch-File: T -*-' \
      '(SCT:FILES-PATCHED-IN-THIS-PATCH-FILE "SYS:IO;OPEN.LISP")' \
      '(SCT:NOTE-PRIVATE-PATCH "Genera 8.3 NFILE Y2K 3-digit year parser")' \
      '(SCT:BEGIN-PATCH-SECTION)' \
      '(SCT:PATCH-SECTION-SOURCE-FILE "SYS:IO;OPEN.LISP")' \
      '(SCT:PATCH-SECTION-ATTRIBUTES "-*- Mode: LISP; Syntax: Zetalisp; Package: FILE-SYSTEM; Base: 8 -*-")'
    LC_ALL=C tail -n +2 "$src"
  } > "$dst"
}

if ((emu_only == 0)); then
  write_patch_system_files
  wrap_y2k_parser

  # XL1200-PATCHES system definition & loader
  add_manifest "SYS:SITE;XL1200-PATCHES.SYSTEM.1"                      "$STAGE/xl1200-patches.system"                                   "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;SYSDCL.LISP.1"                      "$STAGE/sysdcl.lisp"                                             "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;LOADER.LISP.1"                      "$STAGE/loader.lisp"                                             "text"  "XL1200-PATCHES"

  # Tier 1 patches
  add_manifest "SYS:XL1200-PATCHES;Y2K-FIX.LISP.1"                     "$PATCHES_DIR/xl1201/y2k-fix.lisp"                               "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;Y2K-FIX.IBIN.1"                     "$PATCHES_DIR/xl1201/y2k-fix.ibin"                               "bin16" "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;COMM-CHIP-HUNG-FIX.LISP.1"          "$PATCHES_DIR/xl1201/comm-chip-hung-fix.lisp"                    "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;FEPFS-PATCH.LISP.1"                 "$PATCHES_DIR/xl1201/fepfs-patch.lisp"                           "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;FEPFS-PATCH.IBIN.1"                 "$PATCHES_DIR/xl1201/fepfs-patch.ibin"                           "bin16" "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;COPY-WORLD-PATCH.LISP.1"            "$PATCHES_DIR/xl1201/copy-world-patch.lisp"                      "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;COPY-WORLD-PATCH.IBIN.1"            "$PATCHES_DIR/xl1201/copy-world-patch.ibin"                      "bin16" "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;NEWER-FTP-PATCH.LISP.1"             "$PATCHES_DIR/xl1201/newer-ftp-patch.lisp"                       "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;PW-DISABLE-PATCH.LISP.1"            "$SRC_DIR/nfs/pw-disable-patch.lisp"                             "text"  "XL1200-PATCHES"

  # Safe Tier 2 patches
  add_manifest "SYS:XL1200-PATCHES;SHOW-FILE-WITH-LINE-NUMBERS.LISP.1" "$PATCHES_DIR/xl1201/show-file-with-line-numbers.lisp"           "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;SHOW-FILE-WITH-LINE-NUMBERS.IBIN.1" "$PATCHES_DIR/xl1201/show-file-with-line-numbers.ibin"           "bin16" "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;TAPE-SIMULATION.LISP.1"             "$PATCHES_DIR/xl1201/tape-simulation.lisp"                       "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;TAPE-SIMULATION.IBIN.1"             "$PATCHES_DIR/xl1201/tape-simulation.ibin"                       "bin16" "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;TAPE-SPEC-PATCH.LISP.1"             "$PATCHES_DIR/xl1201/tape-spec-patch.lisp"                       "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;TAPE-SPEC-PATCH.IBIN.1"             "$PATCHES_DIR/xl1201/tape-spec-patch.ibin"                       "bin16" "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;Y2K-PARSER.LISP.1"                  "$STAGE/y2k-parser.lisp"                                         "text"  "XL1200-PATCHES"

  # Examples
  add_manifest "SYS:XL1200-PATCHES;EXAMPLES;KBD-REPEAT.LISP.1"           "$PATCHES_DIR/xl1201/kbd-repeat.lisp"                          "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;EXAMPLES;LISPM-INIT.LISP.1"           "$SRC_DIR/xl/lispm-init.lisp"                                  "text"  "XL1200-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;EXAMPLES;LMFS-BACKUP-TO-LINUX.TEXT.1" "$PATCHES_DIR/xl1201/lmfs-backup-to-linux.text"                "text"  "XL1200-PATCHES"

  # XL1200-XLIB-PATCHES (opt-in)
  add_manifest "SYS:SITE;XL1200-XLIB-PATCHES.SYSTEM.1"                 "$STAGE/xl1200-xlib-patches.system"                              "text"  "XL1200-XLIB-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;XLIB-SYSDCL.LISP.1"                 "$STAGE/xlib-sysdcl.lisp"                                        "text"  "XL1200-XLIB-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;XLIB-PATCH.LISP.1"                  "$SRC_DIR/x11/xlib-patch.lisp"                                   "text"  "XL1200-XLIB-PATCHES"
  add_manifest "SYS:XL1200-PATCHES;SET-X-KB-MAP.LISP.1"                "$SRC_DIR/x11/set-x-kb-map.lisp"                                 "text"  "XL1200-XLIB-PATCHES"

  # XL1200-BIG-LMFS-PATCH (opt-in)
  add_manifest "SYS:SITE;XL1200-BIG-LMFS-PATCH.SYSTEM.1"               "$STAGE/xl1200-big-lmfs-patch.system"                            "text"  "XL1200-BIG-LMFS-PATCH"
  add_manifest "SYS:XL1200-PATCHES;BIG-LMFS-SYSDCL.LISP.1"             "$STAGE/big-lmfs-sysdcl.lisp"                                    "text"  "XL1200-BIG-LMFS-PATCH"
  add_manifest "SYS:XL1200-PATCHES;BIG-LMFS-FILE-PATCH.LISP.1"         "$PATCHES_DIR/xl1201/big-lmfs-file-patch.lisp"                   "text"  "XL1200-BIG-LMFS-PATCH"
  add_manifest "SYS:XL1200-PATCHES;BIG-LMFS-FILE-PATCH.IBIN.1"         "$PATCHES_DIR/xl1201/big-lmfs-file-patch.ibin"                   "bin16" "XL1200-BIG-LMFS-PATCH"
fi

# ---------------------------------------------------------------------------
# 3. Generate zero-prompt INSTPTCH.LISP bootstrapper
# ---------------------------------------------------------------------------
write_instptch() {
  local dest="$1"
  cat > "$dest" <<'EOF'
;;; -*- Mode: LISP; Syntax: Common-lisp; Package: USER; Base: 10 -*-
;;;
;;; SPDX-License-Identifier: MIT
;;;
;;; Zero-prompt Genera 8.3 distribution tape bootstrapper.
;;; Usage in Genera Listener:
;;;   (load "FEP7:>INSTPTCH.LISP")   ; or FEP8:>INSTPTCH.LISP on a sidecar disk

(defun xl1200-detect-tape-pathname ()
  "Locate PATCHES.TAPE on the same host/directory from which INSTPTCH.LISP is loaded."
  (let ((load-path
          (or (and (boundp 'sys:fdefine-file-pathname)
                   sys:fdefine-file-pathname)
              (let ((sym (find-symbol "*LOAD-PATHNAME*" "COMMON-LISP")))
                (and sym (boundp sym) (symbol-value sym)))
              (let ((sym (find-symbol "*LOAD-PATHNAME*" "SYS")))
                (and sym (boundp sym) (symbol-value sym))))))
    (if load-path
        (scl:send (fs:parse-pathname load-path)
                  :new-pathname :name "PATCHES" :type "TAPE" :version :newest)
        (or (probe-file "FEP7:>PATCHES.TAPE")
            (probe-file "FEP8:>PATCHES.TAPE")
            (fs:parse-pathname "FEP7:>PATCHES.TAPE")))))

(defun xl1200-restore-distribution-from-disk (tape-path)
  "Restore every file from disk-backed distribution tape TAPE-PATH without prompting."
  (let ((dis::*another-tape-needed-action* :prompt)
        (tape-access-path nil)
        (restored 0)
        (skipped 0))
    (format t "~&;;; Opening distribution tape ~A...~%" tape-path)
    (unwind-protect
        (progn
          (setq tape-access-path
                (dis::open-input-distribution-tape-access-path :disk tape-path))
          (multiple-value-bind (directory system-journals system-keyed-directory)
              (dis::restore-directory-from-tape tape-access-path)
            (unless (listp directory)
              (error "File ~A is not a valid Genera 8.3 distribution tape." tape-path))
            (let ((entries
                    (if (and system-keyed-directory
                             (listp (first system-keyed-directory)))
                        (loop for (file system) in system-keyed-directory
                              for pos from 1
                              collect (list file pos system))
                        (loop for file in directory
                              for pos from 1
                              collect (list file pos nil)))))
              (dis::establish-system-patch-file-pathnames system-journals)
              (loop with fileno = 1
                    for (file position system) in entries
                    do (let* ((unknown-system-p
                                (and system
                                     (null (sct:find-system-named system nil t))))
                              (journal-entry
                                (and system
                                     (find system system-journals
                                           :test #'string-equal :key #'first)))
                              (sys-name (first journal-entry))
                              (journal-dir (second journal-entry))
                              (patch-atom (third journal-entry))
                              (boot-spec
                                (if (and unknown-system-p sys-name)
                                    (list (sct:canonicalize-system-name sys-name)
                                          patch-atom
                                          (and journal-dir
                                               (fs:parse-pathname journal-dir)))
                                    fs:*bootstrapping-system-definition*)))
                         (let ((fs:*bootstrapping-system-definition* boot-spec))
                           (let* ((exists-p
                                    (not (null (cdr (first (fs:multiple-file-plists (list file)))))))
                                  (restore-path
                                    (if exists-p :nowhere (fs:parse-pathname file))))
                             (unless (= fileno position)
                               (loop repeat (- position fileno)
                                     do (dis::restore-file-from-tape tape-access-path :nowhere))
                               (setq fileno position))
                             (if (eq restore-path :nowhere)
                                 (progn
                                   (incf skipped)
                                   (format t "~&  Skipping #~D (already exists): ~A~%"
                                           position file))
                                 (progn
                                   (incf restored)
                                   (format t "~&  Restoring #~D: ~A~%" position file)
                                   (scl:condition-case ()
                                       (fs:create-directories-recursively restore-path)
                                     (error nil))))
                             (dis::restore-file-from-tape tape-access-path restore-path)
                             (incf fileno))))))))
      (when tape-access-path
        (dis::tape-access-path-close tape-access-path)))
    (format t "~&;;; Distribution restore complete (~D restored, ~D skipped).~%"
            restored skipped)
    (values restored skipped)))
EOF

  if ((emu_only == 1)); then
    cat >> "$dest" <<'EOF'

(defun xl1200-bootstrap-install (&optional tape-path)
  "Restore XL1200-Emu from PATCHES.TAPE, then compile and load XL1200-Emu."
  (let ((resolved-tape (or (and tape-path (fs:parse-pathname tape-path))
                           (xl1200-detect-tape-pathname))))
    (xl1200-restore-distribution-from-disk resolved-tape)
    (when (probe-file "SYS:SITE;XL1200-EMU.SYSTEM")
      (load "SYS:SITE;XL1200-EMU.SYSTEM" :verbose nil))
    (sct:compile-system "XL1200-Emu"
                        :reload t
                        :query :no-confirm
                        :no-warn :just-warn
                        :load-patches nil)
    (format t "~&~%;;; XL1200-Emu compiled and loaded (IVPV Waves 1B-3 & IVFB support active).~%")
    (format t ";;; Recommended next steps:~%")
    (format t ";;;   1. Show Emulator Status~%")
    (format t ";;;   2. Save World Incremental FEP7:>Inc-XL1200-Emu.ilod~%")
    t))

(xl1200-bootstrap-install)
EOF
  else
    cat >> "$dest" <<'EOF'

(defun xl1200-bootstrap-install (&optional tape-path)
  "Restore PATCHES.TAPE, load SYS:XL1200-PATCHES;LOADER.LISP, and run XL1200-PATCHES:INSTALL."
  (let ((resolved-tape (or (and tape-path (fs:parse-pathname tape-path))
                           (xl1200-detect-tape-pathname))))
    (xl1200-restore-distribution-from-disk resolved-tape)
    (load "SYS:XL1200-PATCHES;LOADER.LISP" :verbose t)
    (funcall (intern "INSTALL" (find-package "XL1200-PATCHES")))))

(xl1200-bootstrap-install)
EOF
  fi
}

mkdir -p "$out_dir"
out_tape="$out_dir/PATCHES.TAPE"
out_inst="$out_dir/INSTPTCH.LISP"

write_instptch "$out_inst"
if ((emu_only == 0)); then
  cp "$STAGE/loader.lisp" "$out_dir/LOADER.LISP"
fi

if ((emu_only == 1)); then
  tape_title="XL1200-Emu Genera 8.3 Distribution"
else
  tape_title="XL1200-Emu and Curated Genera 8.3 Patches"
fi

file_count="$(wc -l < "$MANIFEST" | tr -d ' ')"
echo "Building $out_tape ($file_count files)..."
"$fep_convert" --create-dist-tape "$MANIFEST" "$out_tape" --title "$tape_title"

if [[ -n "$simh_tap" ]]; then
  mkdir -p "$(dirname "$simh_tap")"
  echo "Wrapping $out_tape -> $simh_tap (8192-byte SIMH .tap records)..."
  "$fep_convert" --wrap-simh-tap "$out_tape" "$simh_tap" --record-bytes 8192
fi

inject_into_fep_disk() {
  local disk="$1"
  echo "Injecting PATCHES.TAPE + INSTPTCH.LISP into $disk..."
  "$fep_convert" --inject "$disk" "$out_tape" PATCHES TAPE 1
  "$fep_convert" --inject --text "$disk" "$out_inst" INSTPTCH LISP 1
}

if [[ -n "$inject_disk" ]]; then
  inject_into_fep_disk "$inject_disk"
fi

if [[ -n "$create_fep_disk" ]]; then
  mkdir -p "$(dirname "$create_fep_disk")"
  echo "Creating ${fep_size_mb} MiB FEPFS disk image $create_fep_disk..."
  "$fep_convert" --create-fepfs "$create_fep_disk" --size-mb "$fep_size_mb"
  inject_into_fep_disk "$create_fep_disk"
fi

echo "Done:"
echo "  Distribution tape: $out_tape"
echo "  Bootstrapper:      $out_inst"
if ((emu_only == 0)); then
  echo "  Loader source:     $out_dir/LOADER.LISP"
fi
if [[ -n "$simh_tap" ]]; then
  echo "  SIMH .tap image:   $simh_tap"
fi
if [[ -n "$create_fep_disk" ]]; then
  echo "  FEPFS disk image:  $create_fep_disk"
fi
if [[ -n "$inject_disk" ]]; then
  echo "  Injected disk:     $inject_disk"
fi

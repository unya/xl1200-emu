#!/usr/bin/env sh
# SPDX-License-Identifier: MIT
#
# stage-release-extras.sh — Populate a staged platform release directory with
# the clean-room Boot PROM, prepackaged xl1200.scm (with genera-autoinstall.scm
# wired into the Actions menu), autoinstall & debug control scripts, XL1200-EMU
# guest Lisp sources, the xl1200-live-debug agent skill, licenses, and README.
#
# Shared by flake.nix (linux-bundle, windows), scripts/build.sh, and
# .github/workflows/release.yml so every platform archive is unpack-and-run.

set -eu

STAGE_DIR=""
PROM_DIR=""
PLATFORM=""
ARCH=""
VERSION=""
REPO_ROOT=""

while [ "$#" -gt 0 ]; do
    case "$1" in
        --stage)     STAGE_DIR="$2"; shift 2 ;;
        --prom-dir)  PROM_DIR="$2"; shift 2 ;;
        --platform)  PLATFORM="$2"; shift 2 ;;
        --arch)      ARCH="$2"; shift 2 ;;
        --version)   VERSION="$2"; shift 2 ;;
        --repo-root) REPO_ROOT="$2"; shift 2 ;;
        -h|--help)
            echo "Usage: $0 --stage <dir> --prom-dir <dir> --platform <linux|windows|macos> --arch <arch> [--version <ver>] [--repo-root <dir>]"
            exit 0
            ;;
        *)
            echo "stage-release-extras: unknown option '$1'" >&2
            exit 2
            ;;
    esac
done

if [ -z "$STAGE_DIR" ] || [ -z "$PROM_DIR" ] || [ -z "$PLATFORM" ] || [ -z "$ARCH" ]; then
    echo "stage-release-extras: --stage, --prom-dir, --platform, and --arch are required" >&2
    exit 2
fi

if [ -z "$REPO_ROOT" ]; then
    SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
    REPO_ROOT="$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)"
fi

mkdir -p \
    "$STAGE_DIR/prom" \
    "$STAGE_DIR/scripts" \
    "$STAGE_DIR/lisp/xl1200-emu" \
    "$STAGE_DIR/skills/xl1200-live-debug"

# 1. Clean-room Boot PROM & overlay
for f in custom-rom.dump 115988-custom.bin 115989-custom.bin custom-diag.flod; do
    if [ -f "$PROM_DIR/$f" ]; then
        cp -f "$PROM_DIR/$f" "$STAGE_DIR/prom/$f"
        chmod u+w "$STAGE_DIR/prom/$f"
    fi
done
if [ ! -f "$STAGE_DIR/prom/custom-rom.dump" ]; then
    echo "stage-release-extras: missing required $PROM_DIR/custom-rom.dump" >&2
    exit 1
fi

# 2. Autoinstall, live debug control & MCP server scripts
for f in \
    genera-autoinstall.scm \
    run-genera-autoinstall.sh \
    build-xl1200-patch-tape.sh \
    xl1200-ctl.py \
    xl1200-mcp.py
do
    if [ ! -f "$REPO_ROOT/scripts/$f" ]; then
        echo "stage-release-extras: missing $REPO_ROOT/scripts/$f" >&2
        exit 1
    fi
    cp -f "$REPO_ROOT/scripts/$f" "$STAGE_DIR/scripts/$f"
    chmod u+w "$STAGE_DIR/scripts/$f"
done
chmod +x \
    "$STAGE_DIR/scripts/run-genera-autoinstall.sh" \
    "$STAGE_DIR/scripts/build-xl1200-patch-tape.sh" \
    "$STAGE_DIR/scripts/xl1200-ctl.py" \
    "$STAGE_DIR/scripts/xl1200-mcp.py"

# 3. MIT-licensed XL1200-EMU guest Lisp sources (used by build-xl1200-patch-tape.sh)
if [ -d "$REPO_ROOT/lisp/xl1200-emu" ]; then
    cp -f "$REPO_ROOT/lisp/xl1200-emu/"* "$STAGE_DIR/lisp/xl1200-emu/"
    chmod u+w "$STAGE_DIR/lisp/xl1200-emu/"*
fi

# 4. Live debug skill (agent-agnostic SKILL.md)
if [ ! -f "$REPO_ROOT/.agents/skills/xl1200-live-debug/SKILL.md" ]; then
    echo "stage-release-extras: missing .agents/skills/xl1200-live-debug/SKILL.md" >&2
    exit 1
fi
cp -f "$REPO_ROOT/.agents/skills/xl1200-live-debug/SKILL.md" \
    "$STAGE_DIR/skills/xl1200-live-debug/SKILL.md"
chmod u+w "$STAGE_DIR/skills/xl1200-live-debug/SKILL.md"

# 5. Licenses
for f in LICENSE THIRD_PARTY_NOTICES.md; do
    if [ -f "$REPO_ROOT/$f" ]; then
        cp -f "$REPO_ROOT/$f" "$STAGE_DIR/$f"
        chmod u+w "$STAGE_DIR/$f"
    fi
done

# 6. Derive release xl1200.scm directly from canonical emu/xl1200.scm.example
if [ ! -f "$REPO_ROOT/emu/xl1200.scm.example" ]; then
    echo "stage-release-extras: missing $REPO_ROOT/emu/xl1200.scm.example" >&2
    exit 1
fi
sed -e 's|"../prom/build/custom-rom.dump"|"prom/custom-rom.dump"|g' \
    -e 's|\.\./prom/build/115988-custom.bin|prom/115988-custom.bin|g' \
    -e 's|\.\./prom/build/115989-custom.bin|prom/115989-custom.bin|g' \
    -e 's|^  :scsi         '\''((0 :disk.*|  :scsi         '\''()|' \
    -e '/^                  (4 :cdrom/d' \
    "$REPO_ROOT/emu/xl1200.scm.example" > "$STAGE_DIR/xl1200.scm"
cat >> "$STAGE_DIR/xl1200.scm" <<'EOF'

;; Prepackage Genera 8.3 Auto-Installer into the Actions menu without auto-running at startup.
;; Configure XL_DISK, XL_CDROM, XL_PATCHES_DISK, XL_HOST_NAME, etc. via environment variables
;; before launching, or invoke scripts/run-genera-autoinstall.sh.
(define *xl-gui-action-mode* #t)
(load "scripts/genera-autoinstall.scm")
EOF
cp -f "$STAGE_DIR/xl1200.scm" "$STAGE_DIR/xl1200.scm.example"

# 7. Platform-specific unpack-and-run README.txt
VER_LABEL="${VERSION:-dev}"
case "$PLATFORM" in
    linux)
        EMU_CMD="./ivory-xl1200"
        CONV_CMD="./ivory-fep-convert"
        CTL_EXAMPLE="python3 scripts/xl1200-ctl.py --list"
        PLATFORM_NOTES="- Self-contained bundle: carries its own dynamic loader, SDL3, libslirp, and glib
  (no host glibc or Nix dependency).
- If host OpenGL/EGL drivers conflict with the bundled glibc, ivory-xl1200
  automatically falls back from Wayland to X11/XWayland + software rendering;
  you can also force it explicitly with:
    SDL_VIDEODRIVER=x11 SDL_RENDER_DRIVER=software ./ivory-xl1200"
        ;;
    windows)
        EMU_CMD=".\\ivory-xl1200.exe"
        CONV_CMD=".\\ivory-fep-convert.exe"
        CTL_EXAMPLE="python scripts\\xl1200-ctl.py --list   # connects via \\\\.\\pipe\\ivory-xl1200-<pid>"
        PLATFORM_NOTES="- Self-contained Windows x86_64 archive: all required SDL3, libslirp, glib, and
  MinGW runtime DLLs are bundled alongside ivory-xl1200.exe.
- Double-click ivory-xl1200.exe (or run from PowerShell/cmd) to open the GUI with
  xl1200.scm preloaded; press Power On to boot the bundled clean-room Boot PROM.
- Shell scripts in scripts/*.sh can be run under Git Bash, MSYS2, or WSL; Python
  debug control (scripts\\xl1200-ctl.py) runs natively on Windows Python 3."
        ;;
    macos)
        EMU_CMD="./ivory-xl1200"
        CONV_CMD="./ivory-fep-convert"
        CTL_EXAMPLE="python3 scripts/xl1200-ctl.py --list"
        PLATFORM_NOTES="- Self-contained macOS (${ARCH}) archive: SDL3, libslirp, and glib dylibs are
  bundled inside lib/ with @executable_path/lib RPATH (no Homebrew required).
- If macOS Gatekeeper flags unsigned downloaded binaries on first launch, run:
    xattr -dr com.apple.quarantine ."
        ;;
    *)
        EMU_CMD="./ivory-xl1200"
        CONV_CMD="./ivory-fep-convert"
        CTL_EXAMPLE="python3 scripts/xl1200-ctl.py --list"
        PLATFORM_NOTES=""
        ;;
esac

cat > "$STAGE_DIR/README.txt" <<EOF
Ivory XL1200 Emulator — ${PLATFORM} (${ARCH}) Release Bundle (${VER_LABEL})
============================================================================

Quick Start
-----------
  1. Launch the GUI (automatically loads xl1200.scm + bundled Boot PROM):
       ${EMU_CMD}
     Press "Power On" in the Machine menu (or pass --autostart) to boot.
  2. Disk / FEPFS conversion utility:
       ${CONV_CMD} --help
  3. Live debug control (connects while emulator is running):
       ${CTL_EXAMPLE}

Included Components
-------------------
  xl1200.scm                          Default config (clean-room PROM + Actions menu)
  xl1200.scm.example                  Reference copy of default config
  prom/custom-rom.dump                Clean-room MIT-licensed XL1200 Boot PROM
  prom/115988-custom.bin              Split low EPROM image (64 KiB)
  prom/115989-custom.bin              Split high EPROM image (64 KiB)
  prom/custom-diag.flod               Clean-room IFEP diagnostic overlay
  scripts/genera-autoinstall.scm      Prepackaged in GUI Actions menu ("Run Genera 8.3 Auto-Install")
  scripts/run-genera-autoinstall.sh   CLI launcher for automated Genera 8.3 installation
  scripts/build-xl1200-patch-tape.sh  Builds XL1200-EMU + community patch FEP disk/tape
  scripts/xl1200-ctl.py               Cross-platform debug IPC client (AF_UNIX / Pipe / TCP / REPL)
  scripts/xl1200-mcp.py               Zero-dependency multi-instance MCP server (stdio JSON-RPC 2.0 + PNG screenshots)
  lisp/xl1200-emu/                    MIT-licensed XL1200-EMU guest Lisp sources
  skills/xl1200-live-debug/SKILL.md   Agent skill for live inspection & debugging
                                      (copy skills/xl1200-live-debug/ into ~/.agents/skills/
                                       or .agents/skills/ in your coding-agent workspace)

Platform Notes
--------------
${PLATFORM_NOTES}

Note: No proprietary Symbolics ROMs, Genera worlds, or CD-ROM media are included.
EOF

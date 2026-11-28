#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Interactive & one-shot live debugger/puppet client for a running ivory-xl1200 instance.
# Connects to the AF_UNIX debug control socket (/tmp/ivory-xl1200-<pid>.sock).

set -euo pipefail

SOCK_PATH="${XL1200_SOCK:-}"
LIST_ONLY=0

print_help() {
    cat <<EOF
Usage: $(basename "$0") [OPTIONS] [COMMAND [ARGS...]]

Connect to a running Symbolics XL1200 emulator over its AF_UNIX debug socket
for simultaneous live inspection, profiling, breakpoints, and console puppeting.

Options:
  --sock <path>      Explicit AF_UNIX socket path (or set XL1200_SOCK)
  --tcp <host:port>  Connect over TCP (delegates to scripts/xl1200-ctl.py)
  --list             List active /tmp/ivory-xl1200-*.sock sockets and exit
  -h, --help         Show this help message

Examples:
  $(basename "$0") --list
  $(basename "$0") state
  $(basename "$0") disasm [vma] [count]
  $(basename "$0") disasm --lisp 0xF8007162 16
  $(basename "$0") bt-sym 16
  $(basename "$0") inspect 0xF8007162
  $(basename "$0") trap-info
  $(basename "$0") sample 50000
  $(basename "$0") sample-sym 200 100 /tmp/profile.folded
  $(basename "$0") regs
  $(basename "$0") bt
  $(basename "$0") hw
  $(basename "$0") scsi list
  $(basename "$0") scsi attach 1 disk emu/disks/extra.raw overlay
  $(basename "$0") scsi detach 1
  $(basename "$0") mem 0xF8007162 8
  $(basename "$0") pause
  $(basename "$0") step 10
  $(basename "$0") cont
  $(basename "$0") nmi            # assert Ivory RESET pin (0o5101 NMI)
  $(basename "$0") reset          # assert VMEbus SYSRESET* / warm INIT (0xFFFE0040)
  $(basename "$0") power-reset    # cold power cycle (zero RAM/VRAM, boot 0xFFFE0040)
  $(basename "$0") ckpt take pre  # take COW dirty-page checkpoint
  $(basename "$0") ckpt list      # list checkpoints and COW memory footprint
  $(basename "$0") rewind -1      # rewind to previous checkpoint
  $(basename "$0") goto 1500000   # deterministic rewind + input replay to instr
  $(basename "$0") save /tmp/g.snap
  $(basename "$0") load /tmp/g.snap
  $(basename "$0") reload         # hot-reload libivory_core.so live!
  $(basename "$0") watch vma 0xF80002C3
  $(basename "$0") idle-yield status  # query or toggle hardware-only idle yield (on|off|status)
  $(basename "$0") keymap status  # show active keyboard mapping profile
  $(basename "$0") keymap list    # list all supported keyboard mappings
  $(basename "$0") keymap set sun4 # switch keyboard mapping live
  $(basename "$0") record start /tmp/demo.y4m 15  # start YUV4MPEG2 capture
  $(basename "$0") record status  # show active Y4M recorder status/frames
  $(basename "$0") record stop    # finalize and close Y4M video capture
  $(basename "$0") dump-panel /tmp/live.ppm
  $(basename "$0")                # interactive REPL (xl1200> )
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        -h|--help)
            print_help
            exit 0
            ;;
        --list)
            LIST_ONLY=1
            shift
            ;;
        --tcp)
            if [[ $# -lt 2 ]]; then
                echo "error: --tcp requires host:port" >&2
                exit 1
            fi
            SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
            exec python3 "${SCRIPT_DIR}/xl1200-ctl.py" "$@"
            ;;
        --sock)
            if [[ $# -lt 2 ]]; then
                echo "error: --sock requires a socket path" >&2
                exit 1
            fi
            SOCK_PATH="$2"
            shift 2
            ;;
        --)
            shift
            break
            ;;
        *)
            break
            ;;
    esac
done

exec python3 - "${LIST_ONLY}" "${SOCK_PATH}" "$@" <<'PY'
import glob
import os
import re
import socket
import sys

list_only = sys.argv[1] == "1"
explicit_sock = sys.argv[2]
cmd_args = sys.argv[3:]

TERM_RE = re.compile(r"^(OK|ERR)( |$)")

def is_live_socket(path: str) -> bool:
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(0.5)
    try:
        s.connect(path)
        return True
    except OSError:
        return False
    finally:
        s.close()

def discover_sockets():
    cands = sorted(glob.glob("/tmp/ivory-xl1200-*.sock"))
    return [p for p in cands if is_live_socket(p)]

if list_only:
    live = discover_sockets()
    if not live:
        print("No active /tmp/ivory-xl1200-*.sock sockets found.")
    else:
        for p in live:
            print(p)
    sys.exit(0)

sock_path = explicit_sock
if not sock_path:
    live = discover_sockets()
    if len(live) == 0:
        sys.stderr.write("error: no active /tmp/ivory-xl1200-*.sock found (use --sock <path> or XL1200_SOCK)\n")
        sys.exit(1)
    if len(live) > 1:
        sys.stderr.write("error: multiple active XL1200 sockets found; specify --sock <path>:\n")
        for p in live:
            sys.stderr.write(f"  {p}\n")
        sys.exit(1)
    sock_path = live[0]

def send_command(sock, fobj, line: str) -> bool:
    sock.sendall((line + "\n").encode("utf-8"))
    while True:
        resp = fobj.readline()
        if not resp:
            sys.stderr.write("error: connection closed by emulator\n")
            return False
        sys.stdout.write(resp)
        sys.stdout.flush()
        if TERM_RE.match(resp):
            return resp.startswith("OK")

s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
try:
    s.connect(sock_path)
except OSError as e:
    sys.stderr.write(f"error: cannot connect to '{sock_path}': {e}\n")
    sys.exit(1)

fobj = s.makefile("r", encoding="utf-8", errors="replace", newline="\n")

try:
    if cmd_args:
        ok = send_command(s, fobj, " ".join(cmd_args))
        sys.exit(0 if ok else 1)
    else:
        sys.stderr.write(f"Connected to {sock_path} (type 'help' or Ctrl-D to disconnect)\n")
        while True:
            try:
                line = input("xl1200> ")
            except EOFError:
                sys.stderr.write("\n")
                break
            except KeyboardInterrupt:
                sys.stderr.write("\n")
                continue
            stripped = line.strip()
            if not stripped:
                continue
            send_command(s, fobj, stripped)
            if stripped == "quit":
                break
finally:
    fobj.close()
    s.close()
PY

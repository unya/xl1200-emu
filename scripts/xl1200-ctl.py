#!/usr/bin/env python3
"""
Cross-platform live IPC control client for the clean-room XL1200 emulator.

Supports:
  - POSIX AF_UNIX sockets (/tmp/ivory-xl1200-<pid>.sock)
  - Dual-stack TCP (--tcp host:port, e.g. --tcp 127.0.0.1:12345)
  - Windows Named Pipes (\\\\.\\pipe\\ivory-xl1200-<pid>)
"""

import argparse
import glob
import os
import socket
import sys


def discover_unix_sockets():
    return sorted(glob.glob("/tmp/ivory-xl1200-*.sock"))


def discover_win_pipes():
    if os.name != "nt":
        return []
    try:
        names = os.listdir(r"\\.\pipe")
    except OSError:
        return []
    return sorted(
        rf"\\.\pipe\{n}" for n in names if n.lower().startswith("ivory-xl1200-")
    )


def parse_host_port(spec):
    if spec.startswith("["):
        end = spec.find("]")
        if end < 0 or end + 1 >= len(spec) or spec[end + 1] != ":":
            raise ValueError(f"invalid IPv6 host:port '{spec}'")
        return spec[1:end], int(spec[end + 2 :])
    if ":" not in spec:
        raise ValueError(f"expected host:port, got '{spec}'")
    host, port_s = spec.rsplit(":", 1)
    return host, int(port_s)


def send_over_socket(sock, cmd, timeout):
    sock.settimeout(timeout)
    sock.sendall((cmd.rstrip("\r\n") + "\n").encode("utf-8"))
    buf = b""
    lines = []
    while True:
        chunk = sock.recv(4096)
        if not chunk:
            break
        buf += chunk
        while b"\n" in buf:
            raw_line, buf = buf.split(b"\n", 1)
            line = raw_line.decode("utf-8", errors="replace").rstrip("\r")
            lines.append(line)
            if line.startswith("OK ") or line == "OK" or line.startswith("ERR ") or line == "ERR":
                return lines
    if buf:
        lines.append(buf.decode("utf-8", errors="replace").rstrip("\r"))
    return lines


def send_over_pipe(pipe_path, cmd):
    with open(pipe_path, "r+b", buffering=0) as f:
        f.write((cmd.rstrip("\r\n") + "\n").encode("utf-8"))
        lines = []
        buf = b""
        while True:
            ch = f.read(1)
            if not ch:
                break
            buf += ch
            if ch == b"\n":
                line = buf.decode("utf-8", errors="replace").rstrip("\r\n")
                buf = b""
                lines.append(line)
                if line.startswith("OK ") or line == "OK" or line.startswith("ERR ") or line == "ERR":
                    return lines
        if buf:
            lines.append(buf.decode("utf-8", errors="replace").rstrip("\r\n"))
        return lines


def main():
    p = argparse.ArgumentParser(
        description="Send debug_ctl IPC commands to a running ivory-xl1200 instance."
    )
    p.add_argument("--list", action="store_true", help="List live local IPC endpoints")
    p.add_argument("--sock", help="Explicit POSIX AF_UNIX socket path")
    p.add_argument("--pipe", help=r"Explicit Windows Named Pipe path (\\.\pipe\ivory-xl1200-<pid>)")
    p.add_argument("--tcp", help="Connect over TCP host:port (e.g. 127.0.0.1:12345)")
    p.add_argument("--timeout", type=float, default=15.0, help="Socket read timeout in seconds")
    p.add_argument("command", nargs="*", help="Debug command and arguments (e.g. state, regs, disasm)")
    args = p.parse_args()

    if args.list:
        eps = discover_win_pipes() if os.name == "nt" else discover_unix_sockets()
        if not eps:
            print("No running ivory-xl1200 local IPC endpoints found.", file=sys.stderr)
            return 1
        for ep in eps:
            print(ep)
        return 0

    if not args.command:
        p.print_help(sys.stderr)
        return 2

    cmd = " ".join(args.command)

    try:
        if args.tcp:
            host, port = parse_host_port(args.tcp)
            with socket.create_connection((host, port), timeout=args.timeout) as s:
                lines = send_over_socket(s, cmd, args.timeout)
        elif args.pipe or (os.name == "nt" and not args.sock):
            pipe = args.pipe
            if not pipe:
                pipes = discover_win_pipes()
                if len(pipes) == 1:
                    pipe = pipes[0]
                elif not pipes:
                    print("ERROR: no live ivory-xl1200 Windows Named Pipes found (or use --tcp).", file=sys.stderr)
                    return 1
                else:
                    print("ERROR: multiple instances running; pass --pipe:", file=sys.stderr)
                    for ep in pipes:
                        print(" ", ep, file=sys.stderr)
                    return 1
            lines = send_over_pipe(pipe, cmd)
        else:
            sock_path = args.sock
            if not sock_path:
                socks = discover_unix_sockets()
                if len(socks) == 1:
                    sock_path = socks[0]
                elif not socks:
                    print("ERROR: no live /tmp/ivory-xl1200-*.sock found (or use --tcp).", file=sys.stderr)
                    return 1
                else:
                    print("ERROR: multiple instances running; pass --sock:", file=sys.stderr)
                    for ep in socks:
                        print(" ", ep, file=sys.stderr)
                    return 1
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
                s.connect(sock_path)
                lines = send_over_socket(s, cmd, args.timeout)
    except Exception as exc:
        print(f"ERROR: IPC failed: {exc}", file=sys.stderr)
        return 1

    for ln in lines:
        print(ln)
    if lines and (lines[-1].startswith("ERR ") or lines[-1] == "ERR"):
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

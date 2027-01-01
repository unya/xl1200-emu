#!/usr/bin/env python3
"""
Cross-platform live IPC control client (one-shot & interactive REPL) for
a running ivory-xl1200 emulator.

Supports:
  - POSIX AF_UNIX sockets (/tmp/ivory-xl1200-<pid>.sock, or XL1200_SOCK)
  - Dual-stack TCP (--tcp host:port, e.g. --tcp 127.0.0.1:12345)
  - Windows Named Pipes (\\\\.\\pipe\\ivory-xl1200-<pid>)
"""

import argparse
import glob
import os
import socket
import sys


def is_live_unix_socket(path):
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(0.5)
    try:
        s.connect(path)
        return True
    except OSError:
        return False
    finally:
        s.close()


def discover_unix_sockets():
    return [p for p in sorted(glob.glob("/tmp/ivory-xl1200-*.sock")) if is_live_unix_socket(p)]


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


def _is_term(line):
    return line == "OK" or line.startswith("OK ") or line == "ERR" or line.startswith("ERR ")


def send_over_socket(sock, cmd, timeout):
    clean = cmd.rstrip("\r\n")
    if "\n" in clean or "\r" in clean:
        raise ValueError("IPC command must be a single line (embedded CR/LF is not allowed)")
    sock.settimeout(timeout)
    sock.sendall((clean + "\n").encode("utf-8"))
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
            if _is_term(line):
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
                if _is_term(line):
                    return lines
        if buf:
            lines.append(buf.decode("utf-8", errors="replace").rstrip("\r\n"))
        return lines


def resolve_endpoint(args):
    if args.tcp:
        return ("tcp", args.tcp)
    if args.pipe or (os.name == "nt" and not args.sock):
        pipe = args.pipe
        if not pipe:
            pipes = discover_win_pipes()
            if len(pipes) == 1:
                pipe = pipes[0]
            elif not pipes:
                raise RuntimeError("no live ivory-xl1200 Windows Named Pipes found (or use --tcp)")
            else:
                listing = "\n  ".join(pipes)
                raise RuntimeError(f"multiple instances running; pass --pipe:\n  {listing}")
        return ("pipe", pipe)
    sock_path = args.sock or os.environ.get("XL1200_SOCK") or ""
    if not sock_path:
        socks = discover_unix_sockets()
        if len(socks) == 1:
            sock_path = socks[0]
        elif not socks:
            raise RuntimeError("no live /tmp/ivory-xl1200-*.sock found (or use --sock / --tcp)")
        else:
            listing = "\n  ".join(socks)
            raise RuntimeError(f"multiple instances running; pass --sock:\n  {listing}")
    return ("unix", sock_path)


def run_repl(kind, target, timeout):
    sys.stderr.write(f"Connected to {target} (type 'help', an s7 '(...)' expr, or Ctrl-D to exit)\n")
    try:
        import readline  # noqa: F401
    except ImportError:
        pass
    sock = None
    try:
        if kind == "tcp":
            host, port = parse_host_port(target)
            sock = socket.create_connection((host, port), timeout=timeout)
        elif kind == "unix":
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sock.connect(target)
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
            if sock is not None:
                lines = send_over_socket(sock, stripped, timeout)
            else:
                lines = send_over_pipe(target, stripped)
            for ln in lines:
                print(ln)
            if stripped == "quit":
                break
    finally:
        if sock is not None:
            sock.close()


def main():
    p = argparse.ArgumentParser(
        description="Send debug_ctl IPC commands to a running ivory-xl1200 instance."
    )
    p.add_argument("--list", action="store_true", help="List live local IPC endpoints")
    p.add_argument("--sock", help="Explicit POSIX AF_UNIX socket path (or XL1200_SOCK)")
    p.add_argument("--pipe", help=r"Explicit Windows Named Pipe path (\\.\pipe\ivory-xl1200-<pid>)")
    p.add_argument("--tcp", help="Connect over TCP host:port (e.g. 127.0.0.1:12345)")
    p.add_argument("--timeout", type=float, default=15.0, help="Socket read timeout in seconds")
    p.add_argument("command", nargs="*", help="Debug command and arguments (omit for interactive REPL)")
    args = p.parse_args()

    if args.list:
        eps = discover_win_pipes() if os.name == "nt" else discover_unix_sockets()
        if not eps:
            print("No running ivory-xl1200 local IPC endpoints found.", file=sys.stderr)
            return 1
        for ep in eps:
            print(ep)
        return 0

    try:
        kind, target = resolve_endpoint(args)
        if not args.command:
            if not sys.stdin.isatty():
                p.print_help(sys.stderr)
                return 2
            run_repl(kind, target, args.timeout)
            return 0
        cmd = " ".join(args.command)
        if kind == "tcp":
            host, port = parse_host_port(target)
            with socket.create_connection((host, port), timeout=args.timeout) as s:
                lines = send_over_socket(s, cmd, args.timeout)
        elif kind == "pipe":
            lines = send_over_pipe(target, cmd)
        else:
            with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
                s.connect(target)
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

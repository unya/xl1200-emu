#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
Zero-dependency Model Context Protocol (MCP) server for the Ivory XL1200 emulator.

Exposes all debug_ctl IPC commands, s7 Scheme scripting/eval, keyboard/mouse/serial
puppetry, symbolic debugging, FrameThrower/VME inspection, checkpoints/snapshots,
and zero-dependency PNG screenshot capture across multiple running emulator
instances simultaneously.

Transports supported per emulator instance:
  - POSIX AF_UNIX sockets (/tmp/ivory-xl1200-<pid>.sock)
  - Windows Named Pipes (\\\\.\\pipe\\ivory-xl1200-<pid>)
  - Dual-stack TCP (--debug-tcp host:port)

MCP transport:
  - Standard stdio newline-delimited JSON-RPC 2.0 (2024-11-05 / 2025-03-26 / 2025-06-18).
  - All diagnostics go to stderr; stdout is reserved strictly for JSON-RPC frames.

Pure Python 3 standard library — no pip/npm/Pillow/ImageMagick dependencies.
"""

from __future__ import annotations

import argparse
import atexit
import base64
import concurrent.futures
import glob
import json
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Tuple


SERVER_NAME = "ivory-xl1200-mcp"
SERVER_VERSION = "0.1.0"
SUPPORTED_PROTOCOL_VERSIONS = ("2025-06-18", "2025-03-26", "2024-11-05")
DEFAULT_PROTOCOL_VERSION = "2025-03-26"

SERVER_INSTRUCTIONS = (
    "Ivory XL1200 emulator MCP server supporting multiple simultaneous instances. "
    "Use list_instances to discover running emulators (AF_UNIX, Windows Named Pipes, "
    "or registered TCP endpoints) or launch_instance to start new ones. "
    "Pass 'instance' (alias, pid-<N>, socket/pipe path, or host:port) to target a "
    "specific emulator, or omit it when only one instance is running. "
    "Use multi_exec and multi_screenshot to operate multiple instances in parallel. "
    "Screenshots are automatically encoded to standard PNG (image/png) with zero "
    "external conversion tools."
)


# =============================================================================
# Minimal Zero-Dependency PNM (P4 PBM / P5 PGM / P6 PPM) -> PNG Encoder
# =============================================================================

_PNG_SIG = b"\x89PNG\r\n\x1a\n"


def _png_chunk(chunk_type: bytes, data: bytes) -> bytes:
    crc = zlib.crc32(chunk_type)
    crc = zlib.crc32(data, crc) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + chunk_type + data + struct.pack(">I", crc)


_INV_BITS_TABLE = bytes(b ^ 0xFF for b in range(256))


def _encode_png(
    width: int,
    height: int,
    bit_depth: int,
    color_type: int,
    stride: int,
    data: bytes,
    invert_bits: bool = False,
    compress_level: int = 6,
) -> bytes:
    """Encode raw packed scanlines into a standard PNG."""
    if width <= 0 or height <= 0:
        raise ValueError(f"invalid PNG dimensions {width}x{height}")
    if len(data) < stride * height:
        raise ValueError(
            f"PNG buffer too short: got {len(data)} bytes, expected {stride * height}"
        )
    ihdr = struct.pack(">IIBBBBB", width, height, bit_depth, color_type, 0, 0, 0)
    dst_stride = stride + 1
    raw = bytearray(dst_stride * height)
    mv = memoryview(data)
    for y in range(height):
        src_off = y * stride
        dst_off = y * dst_stride
        raw[dst_off] = 0  # filter type 0 (None)
        if invert_bits:
            raw[dst_off + 1 : dst_off + dst_stride] = data[src_off : src_off + stride].translate(
                _INV_BITS_TABLE
            )
        else:
            raw[dst_off + 1 : dst_off + dst_stride] = mv[src_off : src_off + stride]
    idat = zlib.compress(bytes(raw), compress_level)
    return (
        _PNG_SIG
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", idat)
        + _png_chunk(b"IEND", b"")
    )


def encode_png_rgb(width: int, height: int, rgb: bytes, compress_level: int = 6) -> bytes:
    """Encode packed 24-bit RGB bytes (width * height * 3) as a standard PNG."""
    return _encode_png(width, height, 8, 2, width * 3, rgb, False, compress_level)


def encode_png_gray1(
    width: int, height: int, pbm_bits: bytes, invert_pbm: bool = True, compress_level: int = 6
) -> bytes:
    """Encode packed 1-bit monochrome scanlines as a 1-bit Grayscale PNG."""
    return _encode_png(width, height, 1, 0, (width + 7) // 8, pbm_bits, invert_pbm, compress_level)


def encode_png_gray8(width: int, height: int, gray: bytes, compress_level: int = 6) -> bytes:
    """Encode packed 8-bit grayscale bytes as a standard PNG."""
    return _encode_png(width, height, 8, 0, width, gray, False, compress_level)


def parse_pnm(data: bytes) -> Tuple[str, int, int, bytes]:
    """Parse binary Netpbm P4 (PBM), P5 (PGM), or P6 (PPM).

    Returns (magic, width, height, pixel_bytes).
    """
    n = len(data)
    pos = 0

    def read_token() -> bytes:
        nonlocal pos
        while pos < n:
            b = data[pos]
            if b == 35:  # '#' comment until newline
                while pos < n and data[pos] != 10:
                    pos += 1
            elif b in (9, 10, 11, 12, 13, 32):
                pos += 1
            else:
                break
        start = pos
        while pos < n and data[pos] not in (9, 10, 11, 12, 13, 32, 35):
            pos += 1
        return data[start:pos]

    magic = read_token().decode("ascii", errors="replace")
    if magic not in ("P4", "P5", "P6"):
        raise ValueError(f"unsupported PNM magic '{magic}' (expected P4, P5, or P6)")
    width = int(read_token())
    height = int(read_token())
    if magic in ("P5", "P6"):
        maxval = int(read_token())
        if maxval != 255:
            raise ValueError(f"unsupported PNM maxval {maxval} (expected 255)")
    # Per Netpbm spec, a single whitespace character separates header from binary payload
    if pos < n and data[pos] in (9, 10, 11, 12, 13, 32):
        pos += 1
    return magic, width, height, data[pos:]


def _pbm_to_rgb(width: int, height: int, pbm_bits: bytes) -> bytes:
    """Expand P4 1-bit PBM (1=black, 0=white) to packed 24-bit RGB."""
    row_bytes = (width + 7) // 8
    out = bytearray(width * height * 3)
    dst = 0
    for y in range(height):
        row_off = y * row_bytes
        for x in range(width):
            byte_val = pbm_bits[row_off + (x >> 3)]
            is_black = ((byte_val >> (7 - (x & 7))) & 1) != 0
            c = 0 if is_black else 255
            out[dst] = c
            out[dst + 1] = c
            out[dst + 2] = c
            dst += 3
    return bytes(out)


def _downscale_rgb_nn(width: int, height: int, rgb: bytes, factor: int) -> Tuple[int, int, bytes]:
    """Fast integer nearest-neighbor downscale for RGB24 buffers."""
    if factor <= 1:
        return width, height, rgb
    nw = max(1, width // factor)
    nh = max(1, height // factor)
    out = bytearray(nw * nh * 3)
    src_stride = width * 3
    dst_stride = nw * 3
    step = factor * 3
    mv = memoryview(rgb)
    for dy in range(nh):
        sy = dy * factor
        srow = sy * src_stride
        drow = dy * dst_stride
        for dx in range(nw):
            so = srow + dx * step
            do = drow + dx * 3
            out[do : do + 3] = mv[so : so + 3]
    return nw, nh, bytes(out)


def pnm_to_png(data: bytes, scale: float = 1.0, compress_level: int = 6) -> Tuple[int, int, bytes]:
    """Convert P4 PBM / P5 PGM / P6 PPM bytes directly to PNG bytes.

    Optional scale <= 0.5 performs fast integer downscaling (e.g. 0.5 -> 2x, 0.25 -> 4x).
    Returns (out_width, out_height, png_bytes).
    """
    magic, w, h, payload = parse_pnm(data)
    factor = 1
    if 0.0 < scale < 1.0:
        factor = max(1, int(round(1.0 / scale)))
        if factor > 8:
            factor = 8

    if magic == "P4":
        if factor == 1:
            return w, h, encode_png_gray1(w, h, payload, invert_pbm=True, compress_level=compress_level)
        rgb = _pbm_to_rgb(w, h, payload)
        nw, nh, scaled = _downscale_rgb_nn(w, h, rgb, factor)
        return nw, nh, encode_png_rgb(nw, nh, scaled, compress_level=compress_level)

    if magic == "P5":
        if factor == 1:
            return w, h, encode_png_gray8(w, h, payload, compress_level=compress_level)
        nw = max(1, w // factor)
        nh = max(1, h // factor)
        out = bytearray(nw * nh)
        for dy in range(nh):
            sy = dy * factor
            for dx in range(nw):
                out[dy * nw + dx] = payload[sy * w + dx * factor]
        return nw, nh, encode_png_gray8(nw, nh, bytes(out), compress_level=compress_level)

    # P6 RGB24
    if factor > 1:
        w, h, payload = _downscale_rgb_nn(w, h, payload, factor)
    return w, h, encode_png_rgb(w, h, payload, compress_level=compress_level)


# =============================================================================
# Cross-Platform Emulator IPC Transport (AF_UNIX / Windows Named Pipe / TCP)
# =============================================================================

_PID_RE = re.compile(r"ivory-xl1200-(\d+)")


def is_live_unix_socket(path: str, timeout: float = 0.5) -> bool:
    if not hasattr(socket, "AF_UNIX"):
        return False
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.settimeout(timeout)
    try:
        s.connect(path)
        return True
    except OSError:
        return False
    finally:
        s.close()


def discover_unix_sockets() -> List[str]:
    if os.name == "nt" or not hasattr(socket, "AF_UNIX"):
        return []
    return [p for p in sorted(glob.glob("/tmp/ivory-xl1200-*.sock")) if is_live_unix_socket(p)]


def discover_win_pipes() -> List[str]:
    if os.name != "nt":
        return []
    try:
        names = os.listdir(r"\\.\pipe")
    except OSError:
        return []
    return sorted(
        rf"\\.\pipe\{n}" for n in names if n.lower().startswith("ivory-xl1200-")
    )


def parse_host_port(spec: str) -> Tuple[str, int]:
    if spec.startswith("tcp://"):
        spec = spec[6:]
    if spec.startswith("["):
        end = spec.find("]")
        if end < 0 or end + 1 >= len(spec) or spec[end + 1] != ":":
            raise ValueError(f"invalid IPv6 host:port '{spec}'")
        return spec[1:end], int(spec[end + 2 :])
    if ":" not in spec:
        raise ValueError(f"expected host:port, got '{spec}'")
    host, port_s = spec.rsplit(":", 1)
    return host, int(port_s)


def infer_transport(endpoint: str, explicit: str = "auto") -> Tuple[str, str]:
    if explicit in ("unix", "pipe", "tcp"):
        ep = endpoint[6:] if explicit == "tcp" and endpoint.startswith("tcp://") else endpoint
        return explicit, ep
    if endpoint.startswith("tcp://"):
        return "tcp", endpoint[6:]
    if endpoint.startswith("\\\\.\\pipe\\") or endpoint.startswith("//./pipe/"):
        return "pipe", endpoint.replace("/", "\\")
    if endpoint.startswith("/") or endpoint.endswith(".sock"):
        return "unix", endpoint
    if ":" in endpoint:
        return "tcp", endpoint
    if os.name == "nt":
        return "pipe", endpoint
    return "unix", endpoint


def _is_term(line: str) -> bool:
    return line == "OK" or line.startswith("OK ") or line == "ERR" or line.startswith("ERR ")


def _send_over_socket(sock: socket.socket, cmd: str, timeout: float) -> List[str]:
    sock.settimeout(timeout)
    sock.sendall((cmd.rstrip("\r\n") + "\n").encode("utf-8"))
    buf = b""
    lines: List[str] = []
    while True:
        chunk = sock.recv(8192)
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


def _send_over_pipe(pipe_path: str, cmd: str) -> List[str]:
    with open(pipe_path, "r+b", buffering=0) as f:
        f.write((cmd.rstrip("\r\n") + "\n").encode("utf-8"))
        lines: List[str] = []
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


def _validate_single_line_cmd(cmd: str) -> str:
    clean = cmd.rstrip("\r\n")
    if "\n" in clean or "\r" in clean:
        raise ValueError("IPC command must be a single line (embedded CR/LF is not allowed)")
    return clean


def send_ipc_command(transport: str, endpoint: str, cmd: str, timeout: float = 20.0) -> List[str]:
    clean_cmd = _validate_single_line_cmd(cmd)
    if transport == "tcp":
        host, port = parse_host_port(endpoint)
        with socket.create_connection((host, port), timeout=timeout) as s:
            return _send_over_socket(s, clean_cmd, timeout)
    if transport == "pipe":
        return _send_over_pipe(endpoint, clean_cmd)
    if transport == "unix":
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(endpoint)
            return _send_over_socket(s, clean_cmd, timeout)
    raise ValueError(f"unsupported transport '{transport}'")


def parse_kv_status(line: str) -> Dict[str, str]:
    """Parse key=value pairs from an OK status line (e.g. 'OK state paused=false pc=...')."""
    out: Dict[str, str] = {}
    for tok in line.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    return out


# =============================================================================
# Multi-Instance Registry & Parallel Execution Engine
# =============================================================================

@dataclass
class InstanceRecord:
    id: str
    transport: str
    endpoint: str
    pid: Optional[int] = None
    registered: bool = False
    managed: bool = False
    proc: Optional[subprocess.Popen] = None
    stderr_file: Optional[Any] = field(default=None, repr=False)
    lock: threading.Lock = field(default_factory=threading.Lock, repr=False)


@dataclass
class CommandResult:
    instance_id: str
    endpoint: str
    ok: bool
    lines: List[str]
    elapsed_ms: float
    error: Optional[str] = None

    @property
    def text(self) -> str:
        return "\n".join(self.lines)

    @property
    def status_line(self) -> str:
        return self.lines[-1] if self.lines else ""

    def to_dict(self) -> Dict[str, Any]:
        d: Dict[str, Any] = {
            "instance": self.instance_id,
            "endpoint": self.endpoint,
            "ok": self.ok,
            "output": self.text,
            "elapsed_ms": round(self.elapsed_ms, 2),
        }
        if self.error:
            d["error"] = self.error
        return d


class InstanceManager:
    """Tracks discovered, registered, and MCP-launched XL1200 emulator instances."""

    def __init__(self, default_timeout: float = 20.0, default_binary: Optional[str] = None):
        self.default_timeout = default_timeout
        self.default_binary = default_binary
        self._lock = threading.RLock()
        self._instances: Dict[str, InstanceRecord] = {}
        self._endpoint_to_id: Dict[str, str] = {}
        atexit.register(self._cleanup_managed)

    @staticmethod
    def _terminate_record_proc(rec: InstanceRecord) -> None:
        if rec.managed and rec.proc is not None and rec.proc.poll() is None:
            try:
                rec.proc.terminate()
                rec.proc.wait(timeout=2.0)
            except Exception:
                try:
                    rec.proc.kill()
                except Exception:
                    pass
        if rec.stderr_file is not None:
            try:
                rec.stderr_file.close()
            except Exception:
                pass
            rec.stderr_file = None

    def _cleanup_managed(self) -> None:
        with self._lock:
            recs = list(self._instances.values())
        for rec in recs:
            self._terminate_record_proc(rec)

    def _extract_pid(self, endpoint: str) -> Optional[int]:
        m = _PID_RE.search(endpoint)
        return int(m.group(1)) if m else None

    def discover(self) -> List[InstanceRecord]:
        """Refresh local auto-discovered instances while keeping registered ones."""
        local_eps: List[Tuple[str, str]] = []
        if os.name == "nt":
            local_eps = [("pipe", p) for p in discover_win_pipes()]
        else:
            local_eps = [("unix", s) for s in discover_unix_sockets()]

        live_ep_set = {ep for _, ep in local_eps}

        with self._lock:
            # Drop stale auto-discovered (non-registered, non-managed) entries
            stale_ids = [
                iid
                for iid, rec in self._instances.items()
                if not rec.registered
                and not rec.managed
                and rec.endpoint not in live_ep_set
            ]
            for iid in stale_ids:
                rec = self._instances.pop(iid)
                self._endpoint_to_id.pop(rec.endpoint, None)

            # Add newly discovered local endpoints
            for transport, ep in local_eps:
                if ep in self._endpoint_to_id:
                    continue
                pid = self._extract_pid(ep)
                base_id = f"pid-{pid}" if pid is not None else os.path.basename(ep)
                iid = base_id
                suffix = 2
                while iid in self._instances:
                    iid = f"{base_id}-{suffix}"
                    suffix += 1
                rec = InstanceRecord(
                    id=iid,
                    transport=transport,
                    endpoint=ep,
                    pid=pid,
                    registered=False,
                    managed=False,
                )
                self._instances[iid] = rec
                self._endpoint_to_id[ep] = iid

            return sorted(self._instances.values(), key=lambda r: r.id)

    def register(
        self, alias: str, endpoint: str, transport: str = "auto"
    ) -> InstanceRecord:
        alias = alias.strip()
        if not alias:
            raise ValueError("alias must be non-empty")
        tr, ep = infer_transport(endpoint.strip(), transport)
        with self._lock:
            # If this endpoint was auto-discovered under another id, re-key it under alias
            old_id = self._endpoint_to_id.get(ep)
            if old_id and old_id != alias:
                old_rec = self._instances.pop(old_id, None)
                if old_rec is not None:
                    old_rec.id = alias
                    old_rec.transport = tr
                    old_rec.registered = True
                    self._instances[alias] = old_rec
                    self._endpoint_to_id[ep] = alias
                    return old_rec

            existing = self._instances.get(alias)
            if existing is not None:
                self._endpoint_to_id.pop(existing.endpoint, None)
                existing.transport = tr
                existing.endpoint = ep
                existing.pid = self._extract_pid(ep) or existing.pid
                existing.registered = True
                self._endpoint_to_id[ep] = alias
                return existing

            rec = InstanceRecord(
                id=alias,
                transport=tr,
                endpoint=ep,
                pid=self._extract_pid(ep),
                registered=True,
                managed=False,
            )
            self._instances[alias] = rec
            self._endpoint_to_id[ep] = alias
            return rec

    def unregister(self, ref: str) -> bool:
        with self._lock:
            rec = self._instances.pop(ref, None)
            if rec is None:
                iid = self._endpoint_to_id.get(ref)
                if iid:
                    rec = self._instances.pop(iid, None)
            if rec is None:
                return False
            self._endpoint_to_id.pop(rec.endpoint, None)
            if rec.stderr_file is not None and (rec.proc is None or rec.proc.poll() is not None):
                try:
                    rec.stderr_file.close()
                except Exception:
                    pass
                rec.stderr_file = None
            return True

    def resolve(self, ref: Optional[str]) -> InstanceRecord:
        recs = self.discover()
        if ref is None or not str(ref).strip():
            if len(recs) == 1:
                return recs[0]
            if not recs:
                raise RuntimeError(
                    "No running ivory-xl1200 instances found. Start an emulator, "
                    "call launch_instance, or register a TCP/socket endpoint with register_instance."
                )
            listing = ", ".join(f"{r.id} ({r.endpoint})" for r in recs)
            raise RuntimeError(
                f"Multiple instances are running ({len(recs)}); specify 'instance': {listing}"
            )

        key = str(ref).strip()
        with self._lock:
            if key in self._instances:
                return self._instances[key]
            if key.isdigit() and f"pid-{key}" in self._instances:
                return self._instances[f"pid-{key}"]
            if key in self._endpoint_to_id:
                return self._instances[self._endpoint_to_id[key]]

        # Allow ad-hoc endpoint references (tcp host:port, unix socket path, or named pipe)
        if (
            key.startswith("/")
            or key.startswith("tcp://")
            or key.startswith("\\\\.\\pipe\\")
            or ":" in key
        ):
            tr, ep = infer_transport(key)
            return InstanceRecord(id=key, transport=tr, endpoint=ep, pid=self._extract_pid(ep))

        available = ", ".join(r.id for r in recs) if recs else "none"
        raise RuntimeError(f"Unknown instance '{key}'. Available instances: {available}")

    def exec_command(
        self,
        ref: Optional[str],
        cmd: str,
        timeout: Optional[float] = None,
    ) -> CommandResult:
        rec = self.resolve(ref)
        t0 = time.monotonic()
        eff_timeout = timeout if timeout is not None else self.default_timeout
        with rec.lock:
            try:
                lines = send_ipc_command(rec.transport, rec.endpoint, cmd, eff_timeout)
                elapsed = (time.monotonic() - t0) * 1000.0
                if not lines:
                    return CommandResult(
                        rec.id, rec.endpoint, False, [], elapsed, error="empty reply / EOF"
                    )
                last = lines[-1]
                ok = not (last == "ERR" or last.startswith("ERR "))
                err = last if not ok else None
                return CommandResult(rec.id, rec.endpoint, ok, lines, elapsed, error=err)
            except Exception as exc:
                elapsed = (time.monotonic() - t0) * 1000.0
                return CommandResult(
                    rec.id, rec.endpoint, False, [], elapsed, error=f"IPC error: {exc}"
                )

    def list_with_status(self, probe_state: bool = True, timeout: float = 3.0) -> List[Dict[str, Any]]:
        recs = self.discover()
        if not recs:
            return []

        def probe(rec: InstanceRecord) -> Dict[str, Any]:
            info: Dict[str, Any] = {
                "id": rec.id,
                "transport": rec.transport,
                "endpoint": rec.endpoint,
                "pid": rec.pid,
                "registered": rec.registered,
                "managed": rec.managed,
            }
            if rec.managed and rec.proc is not None:
                info["process_alive"] = rec.proc.poll() is None
            if probe_state:
                res = self.exec_command(rec.id, "state", timeout=timeout)
                info["alive"] = res.ok
                if res.ok:
                    info["state"] = parse_kv_status(res.status_line)
                    info["state_raw"] = res.text
                else:
                    info["error"] = res.error
            return info

        max_workers = min(len(recs), 16)
        with concurrent.futures.ThreadPoolExecutor(max_workers=max_workers) as pool:
            return list(pool.map(probe, recs))

    def multi_exec(
        self,
        instances: Any = "all",
        command: Optional[str] = None,
        s7_expr: Optional[str] = None,
        commands: Optional[Dict[str, str]] = None,
        timeout: Optional[float] = None,
    ) -> List[CommandResult]:
        """Run commands across multiple instances simultaneously in parallel."""
        jobs: List[Tuple[str, str]] = []
        if commands:
            for inst_ref, cmd in commands.items():
                jobs.append((inst_ref, cmd))
        else:
            if s7_expr is not None:
                effective_cmd = re.sub(r"[\r\n]+", " ", str(s7_expr)).strip()
            else:
                effective_cmd = command
            if not effective_cmd:
                raise ValueError("provide 'command', 's7_expr', or 'commands'")
            if instances == "all" or instances == ["all"] or instances is None:
                recs = self.discover()
                if not recs:
                    raise RuntimeError("No running instances found for multi_exec.")
                target_refs = [r.id for r in recs]
            elif isinstance(instances, str):
                target_refs = [instances]
            else:
                target_refs = list(instances)
            for ref in target_refs:
                jobs.append((ref, effective_cmd))

        if not jobs:
            return []

        def run_one(item: Tuple[str, str]) -> CommandResult:
            ref, cmd = item
            try:
                return self.exec_command(ref, cmd, timeout=timeout)
            except Exception as exc:
                return CommandResult(ref, "", False, [], 0.0, error=str(exc))

        max_workers = min(len(jobs), 16)
        with concurrent.futures.ThreadPoolExecutor(max_workers=max_workers) as pool:
            return list(pool.map(run_one, jobs))

    def find_emulator_binary(self, explicit: Optional[str] = None) -> str:
        candidates = []
        if explicit:
            candidates.append(explicit)
        if self.default_binary:
            candidates.append(self.default_binary)
        script_dir = os.path.dirname(os.path.abspath(__file__))
        repo_root = os.path.dirname(script_dir)
        exe = "ivory-xl1200.exe" if os.name == "nt" else "ivory-xl1200"
        candidates.extend(
            [
                os.path.join(repo_root, "emu", "build", exe),
                os.path.join(repo_root, exe),
                os.path.join(script_dir, "..", exe),
            ]
        )
        for c in candidates:
            if c and os.path.isfile(c):
                return os.path.abspath(c)
        on_path = shutil.which(exe)
        if on_path:
            return on_path
        raise FileNotFoundError(
            f"Could not locate '{exe}'. Pass 'binary' explicitly or build with 'make -C emu all'."
        )

    def launch_instance(
        self,
        alias: str,
        headless: bool = True,
        binary: Optional[str] = None,
        config: Optional[str] = None,
        rom: Optional[str] = None,
        ram_mw: Optional[int] = None,
        disk: Optional[str] = None,
        disk_overlay: Optional[str] = None,
        cdrom: Optional[str] = None,
        load_snap: Optional[str] = None,
        debug_tcp: Optional[str] = None,
        extra_args: Optional[List[str]] = None,
        startup_timeout: float = 15.0,
    ) -> Dict[str, Any]:
        alias = alias.strip()
        if not alias:
            raise ValueError("alias must be non-empty")
        exe = self.find_emulator_binary(binary)

        argv = [exe]
        if headless:
            argv.append("--headless")
            argv.append("--no-audio")
        if config:
            argv.extend(["--config", config])
        if rom:
            argv.extend(["--rom", rom])
        if ram_mw is not None:
            argv.extend(["--ram-mw", str(int(ram_mw))])
        if disk:
            argv.extend(["--disk", disk])
        if disk_overlay:
            argv.extend(["--disk-overlay", disk_overlay])
        if cdrom:
            argv.extend(["--cdrom", cdrom])
        if load_snap:
            argv.extend(["--load", load_snap])

        sock_path: Optional[str] = None
        if debug_tcp:
            argv.extend(["--debug-tcp", debug_tcp])
            transport, endpoint = "tcp", debug_tcp
        elif os.name != "nt":
            safe_alias = re.sub(r"[^A-Za-z0-9._-]", "_", alias)
            sock_path = os.path.join(
                tempfile.gettempdir(),
                f"ivory-xl1200-mcp-{safe_alias}-{os.getpid()}-{int(time.time() * 1000) % 100000}.sock",
            )
            if os.path.exists(sock_path):
                try:
                    os.unlink(sock_path)
                except OSError:
                    pass
            argv.extend(["--debug-sock", sock_path])
            transport, endpoint = "unix", sock_path
        else:
            transport, endpoint = "pipe", ""

        if extra_args:
            argv.extend(str(a) for a in extra_args)

        # Use an unlinked temporary file for stderr instead of subprocess.PIPE so
        # long-running managed emulators never deadlock once >64 KiB is logged.
        stderr_tmp = tempfile.TemporaryFile(mode="w+b", prefix="xl1200-mcp-stderr-")
        try:
            proc = subprocess.Popen(
                argv,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=stderr_tmp,
            )
        except Exception:
            stderr_tmp.close()
            raise

        if transport == "pipe":
            endpoint = rf"\\.\pipe\ivory-xl1200-{proc.pid}"

        deadline = time.monotonic() + startup_timeout
        ready = False
        last_err = ""
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                stderr_out = ""
                try:
                    stderr_tmp.flush()
                    stderr_tmp.seek(0)
                    stderr_out = stderr_tmp.read(2000).decode("utf-8", errors="replace")
                except Exception:
                    pass
                finally:
                    stderr_tmp.close()
                raise RuntimeError(
                    f"Emulator exited early (rc={proc.returncode}): {stderr_out.strip()}"
                )
            try:
                lines = send_ipc_command(transport, endpoint, "state", timeout=1.0)
                if lines and not lines[-1].startswith("ERR"):
                    ready = True
                    break
            except Exception as exc:
                last_err = str(exc)
            time.sleep(0.1)

        if not ready:
            try:
                proc.terminate()
                proc.wait(timeout=2.0)
            except Exception:
                proc.kill()
            finally:
                stderr_tmp.close()
            raise RuntimeError(
                f"Timed out after {startup_timeout}s waiting for {alias} at {endpoint}: {last_err}"
            )

        prev_rec: Optional[InstanceRecord] = None
        with self._lock:
            prev_rec = self._instances.get(alias)
            if prev_rec is not None:
                self._endpoint_to_id.pop(prev_rec.endpoint, None)
            rec = InstanceRecord(
                id=alias,
                transport=transport,
                endpoint=endpoint,
                pid=proc.pid,
                registered=True,
                managed=True,
                proc=proc,
                stderr_file=stderr_tmp,
            )
            self._instances[alias] = rec
            self._endpoint_to_id[endpoint] = alias
        if prev_rec is not None:
            self._terminate_record_proc(prev_rec)

        state_res = self.exec_command(alias, "state", timeout=5.0)
        return {
            "id": alias,
            "pid": proc.pid,
            "transport": transport,
            "endpoint": endpoint,
            "argv": argv,
            "state": parse_kv_status(state_res.status_line) if state_res.ok else {},
            "state_raw": state_res.text,
        }


# =============================================================================
# Screenshot Capture Helper (PBM/PPM -> Minimal Pure-Python PNG)
# =============================================================================

def capture_screenshot_png(
    mgr: InstanceManager,
    instance_ref: Optional[str],
    mode: str = "panel",
    head: int = 0,
    scale: float = 1.0,
    save_path: Optional[str] = None,
    timeout: Optional[float] = None,
) -> Tuple[Dict[str, Any], bytes]:
    """Capture screen from an instance and encode as PNG with zero external deps."""
    if mode not in ("panel", "bw", "color"):
        raise ValueError(f"invalid screenshot mode '{mode}' (expected panel, bw, or color)")

    rec = mgr.resolve(instance_ref)
    if rec.transport == "tcp":
        host, _ = parse_host_port(rec.endpoint)
        if host.lower() not in ("127.0.0.1", "::1", "localhost", "0.0.0.0"):
            raise RuntimeError(
                f"screenshot is only supported for local emulator instances sharing a filesystem "
                f"with the MCP server (instance '{rec.id}' is remote TCP at '{rec.endpoint}')"
            )

    ext = ".pbm" if mode == "bw" else ".ppm"
    with tempfile.TemporaryDirectory(prefix="xl1200-mcp-shot-") as tmpdir:
        tmp_path = os.path.join(tmpdir, f"frame{ext}")
        if mode == "panel":
            cmd = f"dump-panel {tmp_path}"
        elif mode == "bw":
            cmd = f"dump {tmp_path}"
        else:
            cmd = f"color-dump {int(head)} {tmp_path}"

        res = mgr.exec_command(instance_ref, cmd, timeout=timeout)
        if not res.ok:
            raise RuntimeError(f"screenshot failed on {res.instance_id}: {res.error or res.text}")

        if not os.path.isfile(tmp_path):
            raise RuntimeError(
                f"emulator reported success ({res.status_line}) but '{tmp_path}' was not found "
                f"on the MCP server filesystem (is instance '{res.instance_id}' running on a remote host?)"
            )

        with open(tmp_path, "rb") as f:
            raw_pnm = f.read()

    width, height, png_bytes = pnm_to_png(raw_pnm, scale=scale)
    if save_path:
        parent = os.path.dirname(os.path.abspath(save_path))
        if parent:
            os.makedirs(parent, exist_ok=True)
        with open(save_path, "wb") as f:
            f.write(png_bytes)

    meta: Dict[str, Any] = {
        "instance": res.instance_id,
        "endpoint": res.endpoint,
        "mode": mode,
        "width": width,
        "height": height,
        "png_bytes": len(png_bytes),
        "mime_type": "image/png",
        "elapsed_ms": round(res.elapsed_ms, 2),
        "reply": parse_kv_status(res.status_line),
    }
    if mode == "color":
        meta["head"] = int(head)
    if save_path:
        meta["saved_to"] = os.path.abspath(save_path)
    return meta, png_bytes


# =============================================================================
# MCP Tool Definitions & Handlers
# =============================================================================

_INSTANCE_PROP = {
    "type": "string",
    "description": (
        "Target instance alias, pid-<N>, raw PID, socket/pipe path, or host:port. "
        "Omit when only a single instance is running."
    ),
}


def build_tool_specs() -> List[Dict[str, Any]]:
    return [
        {
            "name": "list_instances",
            "description": (
                "Discover all live local Ivory XL1200 emulator instances (AF_UNIX / Windows Named Pipes) "
                "plus any registered TCP or MCP-launched instances, and optionally query their live state in parallel."
            ),
            "inputSchema": {
                "type": "object",
                "properties": {
                    "probe_state": {
                        "type": "boolean",
                        "description": "Query live CPU/board state from each instance in parallel (default true).",
                        "default": True,
                    }
                },
            },
            "annotations": {"readOnlyHint": True},
        },
        {
            "name": "register_instance",
            "description": (
                "Register a remote TCP (host:port), Unix socket, or Windows Named Pipe endpoint under a "
                "friendly alias, or assign an alias to an already-discovered local instance."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["alias", "endpoint"],
                "properties": {
                    "alias": {"type": "string", "description": "Short alias (e.g. 'node-a', 'genera83')."},
                    "endpoint": {
                        "type": "string",
                        "description": "Socket path, Windows pipe path, or TCP host:port (e.g. '127.0.0.1:12345').",
                    },
                    "transport": {
                        "type": "string",
                        "enum": ["auto", "unix", "pipe", "tcp"],
                        "default": "auto",
                    },
                },
            },
        },
        {
            "name": "unregister_instance",
            "description": "Remove a registered instance alias or endpoint from the MCP registry.",
            "inputSchema": {
                "type": "object",
                "required": ["instance"],
                "properties": {"instance": {"type": "string"}},
            },
        },
        {
            "name": "launch_instance",
            "description": (
                "Spawn a new ivory-xl1200 emulator instance (headless by default), wait until its "
                "debug IPC socket/pipe/TCP port is ready, and register it under an alias."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["alias"],
                "properties": {
                    "alias": {"type": "string", "description": "Alias for the launched instance."},
                    "headless": {"type": "boolean", "default": True},
                    "binary": {"type": "string", "description": "Optional explicit path to ivory-xl1200 binary."},
                    "config": {"type": "string", "description": "Path to xl1200.scm config file."},
                    "rom": {"type": "string", "description": "Path to Boot PROM dump."},
                    "ram_mw": {"type": "integer", "description": "RAM size in megawords (e.g. 16, 32, 64)."},
                    "disk": {"type": "string", "description": "SCSI target 0 disk image path."},
                    "disk_overlay": {"type": "string", "description": "Ephemeral COW overlay base disk path."},
                    "cdrom": {"type": "string", "description": "SCSI CD-ROM ISO image path."},
                    "load_snap": {"type": "string", "description": "Sparse .snap snapshot to resume immediately."},
                    "debug_tcp": {"type": "string", "description": "Optional TCP listen address (e.g. 127.0.0.1:12345)."},
                    "extra_args": {
                        "type": "array",
                        "items": {"type": "string"},
                        "description": "Additional CLI flags passed verbatim to ivory-xl1200.",
                    },
                    "startup_timeout": {"type": "number", "default": 15.0},
                },
            },
        },
        {
            "name": "get_state",
            "description": (
                "Read-only status inspection of an emulator instance. Supports selecting one or more "
                "sections: state, hw, vme-list, pv-status, scsi, serial, keymap, audio, clock, idle-yield."
            ),
            "inputSchema": {
                "type": "object",
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "sections": {
                        "type": "array",
                        "items": {
                            "type": "string",
                            "enum": [
                                "state",
                                "hw",
                                "vme-list",
                                "pv-status",
                                "scsi",
                                "serial",
                                "keymap",
                                "audio",
                                "clock",
                                "idle-yield",
                            ],
                        },
                        "default": ["state"],
                    },
                },
            },
            "annotations": {"readOnlyHint": True},
        },
        {
            "name": "execution_control",
            "description": (
                "Control emulator CPU execution, power, resets, pacing, tracing, hot-reload, or shutdown."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["action"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "action": {
                        "type": "string",
                        "enum": [
                            "pause",
                            "cont",
                            "resume",
                            "step",
                            "wait-vram",
                            "nmi",
                            "reset",
                            "power-reset",
                            "power-on",
                            "clock",
                            "idle-yield",
                            "trace",
                            "reload",
                            "quit",
                        ],
                    },
                    "steps": {"type": "integer", "description": "Instruction count for 'step' (default 1)."},
                    "max_steps": {"type": "integer", "description": "Max steps for 'wait-vram' (default 20000000)."},
                    "chunk": {"type": "integer", "description": "Optional chunk size for 'wait-vram'."},
                    "value": {
                        "type": "string",
                        "description": "Mode value for clock (realtime|deterministic), idle-yield (on|off|status), or trace (on|off).",
                    },
                    "path": {"type": "string", "description": "Optional libivory_core path for 'reload'."},
                    "timeout": {"type": "number", "description": "Optional IPC timeout in seconds."},
                },
            },
        },
        {
            "name": "screenshot",
            "description": (
                "Capture an emulator display and return it as a standard inline PNG image (image/png) "
                "using a built-in zero-dependency encoder. Modes: 'panel' (monochrome console + LED strip), "
                "'bw' (raw 1-bit monochrome VRAM), or 'color' (VMEbus color head 0..3)."
            ),
            "inputSchema": {
                "type": "object",
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "mode": {
                        "type": "string",
                        "enum": ["panel", "bw", "color"],
                        "default": "panel",
                    },
                    "head": {
                        "type": "integer",
                        "description": "Color display head index 0..3 (used when mode='color').",
                        "default": 0,
                    },
                    "scale": {
                        "type": "number",
                        "description": "Optional downscale factor (1.0 = native, 0.5 = half-res).",
                        "default": 1.0,
                    },
                    "save_path": {
                        "type": "string",
                        "description": "Optional local file path to also save the encoded .png file.",
                    },
                },
            },
            "annotations": {"readOnlyHint": True},
        },
        {
            "name": "multi_screenshot",
            "description": (
                "Capture PNG screenshots simultaneously across multiple emulator instances in parallel "
                "(e.g. for side-by-side dual-node Genera networking or multi-VM workflows)."
            ),
            "inputSchema": {
                "type": "object",
                "properties": {
                    "instances": {
                        "description": "Array of instance IDs/aliases, or 'all' (default 'all').",
                        "oneOf": [
                            {"type": "string"},
                            {"type": "array", "items": {"type": "string"}},
                        ],
                        "default": "all",
                    },
                    "mode": {
                        "type": "string",
                        "enum": ["panel", "bw", "color"],
                        "default": "panel",
                    },
                    "head": {"type": "integer", "default": 0},
                    "scale": {"type": "number", "default": 1.0},
                },
            },
            "annotations": {"readOnlyHint": True},
        },
        {
            "name": "send_input",
            "description": (
                "Puppet an emulator's keyboard and mouse: type text, press named Symbolics keys, "
                "hold/release keys, send simultaneous modifier chords, or inject relative/absolute mouse events."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["action"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "action": {
                        "type": "string",
                        "enum": ["type", "key", "keydown", "keyup", "chord", "mouse", "pv_mouse"],
                    },
                    "text": {"type": "string", "description": "ASCII text for action='type' (supports \\n, \\r, \\t, \\b, \\e)."},
                    "key": {"type": "string", "description": "Named key for key/keydown/keyup (e.g. return, space, abort, suspend, select, complete)."},
                    "keys": {
                        "type": "array",
                        "items": {"type": "string"},
                        "description": "Ordered key list for action='chord' (e.g. ['control', 'm'] or ['meta', 'x']).",
                    },
                    "dx": {"type": "integer", "description": "Relative mouse X delta for action='mouse'."},
                    "dy": {"type": "integer", "description": "Relative mouse Y delta for action='mouse'."},
                    "buttons": {"type": "integer", "description": "Optional mouse button bitmask."},
                    "screen_id": {"type": "integer", "description": "IVPV screen ID for action='pv_mouse'."},
                    "x": {"type": "integer", "description": "Absolute X coordinate for action='pv_mouse'."},
                    "y": {"type": "integer", "description": "Absolute Y coordinate for action='pv_mouse'."},
                    "wheel": {"type": "integer", "description": "Optional wheel delta for action='pv_mouse'."},
                    "use_s7_type": {
                        "type": "boolean",
                        "description": "Use s7 (emu/type-line ...) for deterministic step-paced typing (default false).",
                        "default": False,
                    },
                    "gap_steps": {
                        "type": "integer",
                        "description": "Instruction gap between characters when use_s7_type=true (default 120000).",
                        "default": 120000,
                    },
                },
            },
        },
        {
            "name": "serial_io",
            "description": (
                "Inspect, configure, or communicate over DUSCC Serial Channel A/B (status, backend config, "
                "inject hex or UTF-8 text into RX, drain TX buffer, or deterministically wait for serial text via s7)."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["action"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "action": {
                        "type": "string",
                        "enum": ["status", "configure", "send_hex", "send_text", "read", "wait_text"],
                    },
                    "channel": {
                        "type": "string",
                        "enum": ["a", "b"],
                        "default": "b",
                    },
                    "spec": {"type": "string", "description": "Backend spec for action='configure' (e.g. 'script', 'tcp-listen:0', 'off')."},
                    "hex": {"type": "string", "description": "Hex-encoded bytes for action='send_hex'."},
                    "text": {"type": "string", "description": "Plain text to encode and inject for action='send_text'."},
                    "pattern": {"type": "string", "description": "Substring pattern to expect for action='wait_text'."},
                    "max_steps": {"type": "integer", "default": 50000000},
                    "slice_steps": {"type": "integer", "default": 50000},
                },
            },
        },
        {
            "name": "debug_inspect",
            "description": (
                "Read-only symbolic Ivory CPU & Genera debugging: full registers, raw/symbolic backtraces, "
                "40-bit instruction disassembly (compact or S-expr --lisp), tagged word/symbol inspection, and trap microstate."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["action"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "action": {
                        "type": "string",
                        "enum": ["regs", "bt", "bt-sym", "disasm", "inspect", "trap-info"],
                    },
                    "vma": {"type": "string", "description": "Hex VMA (e.g. '0xF8007162') for disasm/inspect."},
                    "count": {"type": "integer", "description": "Instruction count for disasm."},
                    "max_frames": {"type": "integer", "description": "Frame limit for bt / bt-sym."},
                    "lisp": {"type": "boolean", "description": "Emit canonical S-expression disassembly (--lisp).", "default": False},
                },
            },
            "annotations": {"readOnlyHint": True},
        },
        {
            "name": "read_memory",
            "description": (
                "Peek 40-bit Ivory words from virtual memory ('vma', stack-cache + Zone31 + PHT aware) "
                "or physical memory ('pma'). Automatically chunks reads larger than 128 words."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["address"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "space": {"type": "string", "enum": ["vma", "pma"], "default": "vma"},
                    "address": {"type": "string", "description": "Start address in hex (e.g. '0xF8007162') or decimal."},
                    "count": {"type": "integer", "default": 16, "minimum": 1, "maximum": 2048},
                },
            },
            "annotations": {"readOnlyHint": True},
        },
        {
            "name": "breakpoints",
            "description": "Manage up to 8 VMA breakpoints and up to 4 virtual/physical write watchpoints.",
            "inputSchema": {
                "type": "object",
                "required": ["action"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "action": {
                        "type": "string",
                        "enum": [
                            "break_add",
                            "break_del",
                            "break_clear",
                            "break_list",
                            "watch_vma",
                            "watch_pma",
                            "watch_list",
                            "watch_clear",
                        ],
                    },
                    "address": {"type": "string", "description": "Hex address for add/del/watch."},
                    "index": {"type": "integer", "description": "Optional watchpoint index for watch_clear."},
                },
            },
        },
        {
            "name": "profile",
            "description": "Run on-demand hot-PC ('sample') or symbolic flamegraph ('sample-sym') CPU profiling.",
            "inputSchema": {
                "type": "object",
                "required": ["action"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "action": {"type": "string", "enum": ["sample", "sample-sym"]},
                    "steps": {"type": "integer", "description": "Step count for 'sample' (default 20000)."},
                    "samples": {"type": "integer", "description": "Number of samples for 'sample-sym' (default 200)."},
                    "steps_per_sample": {"type": "integer", "description": "Steps per sample for 'sample-sym' (default 100)."},
                    "folded_path": {"type": "string", "description": "Optional output path for speedscope .folded stacks."},
                    "timeout": {"type": "number", "default": 60.0},
                },
            },
        },
        {
            "name": "framethrower",
            "description": "Inspect or step Symbolics FrameThrower (ASQ LLE, 8136/8137, scratchpad, BIT, hazards).",
            "inputSchema": {
                "type": "object",
                "required": ["action"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "action": {
                        "type": "string",
                        "enum": ["status", "regs", "disasm", "spad", "bit", "step", "hazards"],
                    },
                    "slot": {"type": "string", "description": "Optional VME slot number or 'all'."},
                    "address": {"type": "string", "description": "Optional start address for disasm/spad/bit."},
                    "count": {"type": "integer", "description": "Optional item/step count."},
                },
            },
        },
        {
            "name": "storage_and_devices",
            "description": (
                "Manage SCSI drives/CD-ROMs/tapes, disk image creation/probing, host keymaps, console audio, "
                "Y4M video recording, and diagnostic bug reports."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["subsystem"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "subsystem": {
                        "type": "string",
                        "enum": ["scsi", "disk", "keymap", "audio", "record", "bug-report"],
                    },
                    "args": {
                        "type": "string",
                        "description": "Subcommand arguments (e.g. 'list', 'attach 4 cdrom /path.iso', 'set mac', 'volume 50', 'start /tmp/out.y4m 15').",
                        "default": "",
                    },
                },
            },
        },
        {
            "name": "snapshot_and_checkpoint",
            "description": (
                "Manage in-memory COW time-travel checkpoints ('ckpt', 'rewind') and persistent "
                "versioned sparse .snap v2 snapshots ('save', 'load')."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["action"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "action": {
                        "type": "string",
                        "enum": [
                            "ckpt_take",
                            "ckpt_list",
                            "ckpt_config",
                            "ckpt_purge",
                            "ckpt_pin",
                            "ckpt_unpin",
                            "ckpt_del",
                            "ckpt_clear",
                            "rewind",
                            "save",
                            "load",
                        ],
                    },
                    "arg": {
                        "type": "string",
                        "description": "Optional label, checkpoint id/-N, config args, or .snap file path.",
                        "default": "",
                    },
                    "timeout": {"type": "number", "default": 60.0},
                },
            },
        },
        {
            "name": "run_command",
            "description": (
                "Send any raw debug_ctl IPC command line directly to an instance (100% coverage escape hatch)."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["command"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "command": {"type": "string", "description": "Exact debug_ctl command line (e.g. 'help', 'state', 'ft status')."},
                    "timeout": {"type": "number"},
                },
            },
        },
        {
            "name": "s7_eval",
            "description": (
                "Evaluate an s7 Scheme S-expression inside a running emulator's scripting workbench "
                "(e.g. '(emu/state)', '(emu/help)', '(emu/actions)', '(emu/chord \\'control \\'m)', '(emu/serial-read :b)')."
            ),
            "inputSchema": {
                "type": "object",
                "required": ["expr"],
                "properties": {
                    "instance": _INSTANCE_PROP,
                    "expr": {"type": "string", "description": "s7 Scheme S-expression starting with '('."},
                    "timeout": {"type": "number"},
                },
            },
        },
        {
            "name": "multi_exec",
            "description": (
                "Execute a debug_ctl command or s7 Scheme expression simultaneously across multiple "
                "running emulator instances in parallel. Supply either ('instances' + 'command'/'s7_expr') "
                "for broadcast, or 'commands' ({instance_id: cmd}) for heterogeneous parallel dispatch."
            ),
            "inputSchema": {
                "type": "object",
                "properties": {
                    "instances": {
                        "description": "Array of instance IDs/aliases, or 'all' (default 'all').",
                        "oneOf": [
                            {"type": "string"},
                            {"type": "array", "items": {"type": "string"}},
                        ],
                        "default": "all",
                    },
                    "command": {"type": "string", "description": "Broadcast debug_ctl command to run on all target instances."},
                    "s7_expr": {"type": "string", "description": "Broadcast s7 S-expression to evaluate on all target instances."},
                    "commands": {
                        "type": "object",
                        "additionalProperties": {"type": "string"},
                        "description": "Map of {instance_id: command_or_s7_expr} to execute simultaneously.",
                    },
                    "timeout": {"type": "number"},
                },
            },
        },
    ]


def _text_result(obj: Any, is_error: bool = False) -> Dict[str, Any]:
    txt = obj if isinstance(obj, str) else json.dumps(obj, indent=2)
    return {"content": [{"type": "text", "text": txt}], "isError": is_error}


def _escape_s7_string(s: str) -> str:
    return (
        s.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("\n", "\\n")
        .replace("\r", "\\r")
        .replace("\t", "\\t")
    )


def dispatch_tool(mgr: InstanceManager, name: str, args: Dict[str, Any]) -> Dict[str, Any]:
    args = args or {}

    if name == "list_instances":
        items = mgr.list_with_status(probe_state=bool(args.get("probe_state", True)))
        return _text_result({"count": len(items), "instances": items})

    if name == "register_instance":
        rec = mgr.register(
            alias=str(args["alias"]),
            endpoint=str(args["endpoint"]),
            transport=str(args.get("transport", "auto")),
        )
        return _text_result(
            {
                "id": rec.id,
                "transport": rec.transport,
                "endpoint": rec.endpoint,
                "pid": rec.pid,
                "registered": True,
            }
        )

    if name == "unregister_instance":
        removed = mgr.unregister(str(args["instance"]))
        return _text_result({"instance": args["instance"], "removed": removed}, is_error=not removed)

    if name == "launch_instance":
        info = mgr.launch_instance(
            alias=str(args["alias"]),
            headless=bool(args.get("headless", True)),
            binary=args.get("binary"),
            config=args.get("config"),
            rom=args.get("rom"),
            ram_mw=args.get("ram_mw"),
            disk=args.get("disk"),
            disk_overlay=args.get("disk_overlay"),
            cdrom=args.get("cdrom"),
            load_snap=args.get("load_snap"),
            debug_tcp=args.get("debug_tcp"),
            extra_args=args.get("extra_args"),
            startup_timeout=float(args.get("startup_timeout", 15.0)),
        )
        return _text_result(info)

    if name == "get_state":
        sections = args.get("sections") or ["state"]
        sec_cmds = {
            "state": "state",
            "hw": "hw",
            "vme-list": "vme-list",
            "pv-status": "pv-status",
            "scsi": "scsi list",
            "serial": "serial status",
            "keymap": "keymap status",
            "audio": "audio status",
            "clock": "clock",
            "idle-yield": "idle-yield status",
        }
        inst = args.get("instance")
        out: Dict[str, Any] = {}
        any_err = False
        resolved_id = None
        for sec in sections:
            cmd = sec_cmds.get(sec)
            if not cmd:
                out[sec] = {"ok": False, "error": f"unknown section '{sec}'"}
                any_err = True
                continue
            res = mgr.exec_command(inst, cmd)
            resolved_id = res.instance_id
            entry: Dict[str, Any] = {"ok": res.ok, "output": res.text}
            if sec == "state" and res.ok:
                entry["parsed"] = parse_kv_status(res.status_line)
            if not res.ok:
                any_err = True
                entry["error"] = res.error
            out[sec] = entry
        return _text_result({"instance": resolved_id, "sections": out}, is_error=any_err)

    if name == "execution_control":
        action = str(args["action"])
        inst = args.get("instance")
        timeout = args.get("timeout")
        if action == "step":
            steps = int(args.get("steps", 1))
            cmd = f"step {steps}"
        elif action == "wait-vram":
            max_steps = int(args.get("max_steps", 20000000))
            chunk = args.get("chunk")
            cmd = f"wait-vram {max_steps}" + (f" {int(chunk)}" if chunk is not None else "")
        elif action in ("clock", "idle-yield", "trace"):
            val = args.get("value", "")
            cmd = f"{action} {val}".strip()
        elif action == "reload":
            p = args.get("path", "")
            cmd = f"reload {p}".strip()
        else:
            cmd = action
        res = mgr.exec_command(inst, cmd, timeout=timeout)
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "screenshot":
        meta, png_bytes = capture_screenshot_png(
            mgr,
            instance_ref=args.get("instance"),
            mode=str(args.get("mode", "panel")),
            head=int(args.get("head", 0)),
            scale=float(args.get("scale", 1.0)),
            save_path=args.get("save_path"),
        )
        return {
            "content": [
                {"type": "text", "text": json.dumps(meta, indent=2)},
                {
                    "type": "image",
                    "data": base64.b64encode(png_bytes).decode("ascii"),
                    "mimeType": "image/png",
                },
            ],
            "isError": False,
        }

    if name == "multi_screenshot":
        targets = args.get("instances", "all")
        if targets == "all" or targets == ["all"] or targets is None:
            recs = mgr.discover()
            if not recs:
                return _text_result("No running instances found for multi_screenshot.", is_error=True)
            target_refs = [r.id for r in recs]
        elif isinstance(targets, str):
            target_refs = [targets]
        else:
            target_refs = list(targets)

        mode = str(args.get("mode", "panel"))
        head = int(args.get("head", 0))
        scale = float(args.get("scale", 1.0))

        def cap_one(ref: str) -> Tuple[str, Optional[Dict[str, Any]], Optional[bytes], Optional[str]]:
            try:
                m, b = capture_screenshot_png(mgr, ref, mode=mode, head=head, scale=scale)
                return ref, m, b, None
            except Exception as exc:
                return ref, None, None, str(exc)

        with concurrent.futures.ThreadPoolExecutor(max_workers=min(len(target_refs), 16)) as pool:
            results = list(pool.map(cap_one, target_refs))

        content: List[Dict[str, Any]] = []
        any_err = False
        for ref, meta, png_bytes, err in results:
            if err is not None or png_bytes is None:
                any_err = True
                content.append(
                    {"type": "text", "text": json.dumps({"instance": ref, "ok": False, "error": err})}
                )
            else:
                content.append({"type": "text", "text": json.dumps(meta, indent=2)})
                content.append(
                    {
                        "type": "image",
                        "data": base64.b64encode(png_bytes).decode("ascii"),
                        "mimeType": "image/png",
                    }
                )
        return {"content": content, "isError": any_err and len(results) == sum(1 for r in results if r[3])}

    if name == "send_input":
        inst = args.get("instance")
        action = str(args["action"])
        if action == "type":
            text = str(args.get("text", ""))
            if args.get("use_s7_type"):
                gap = int(args.get("gap_steps", 120000))
                expr = f'(emu/type-line "{_escape_s7_string(text)}" {gap})'
                res = mgr.exec_command(inst, expr)
                return _text_result(res.to_dict(), is_error=not res.ok)
            res = mgr.exec_command(inst, f"type {text}")
            return _text_result(res.to_dict(), is_error=not res.ok)

        if action in ("key", "keydown", "keyup"):
            k = str(args["key"]).strip()
            res = mgr.exec_command(inst, f"{action} {k}")
            return _text_result(res.to_dict(), is_error=not res.ok)

        if action == "chord":
            keys = [str(k).strip() for k in (args.get("keys") or []) if str(k).strip()]
            if not keys:
                return _text_result("chord requires non-empty 'keys' array", is_error=True)
            # Execute keydown sequence, brief step/edge, then keyup in reverse
            trace = []
            for k in keys:
                r = mgr.exec_command(inst, f"keydown {k}")
                trace.append(r.to_dict())
                if not r.ok:
                    return _text_result({"chord": keys, "steps": trace}, is_error=True)
            for k in reversed(keys):
                r = mgr.exec_command(inst, f"keyup {k}")
                trace.append(r.to_dict())
                if not r.ok:
                    return _text_result({"chord": keys, "steps": trace}, is_error=True)
            return _text_result({"chord": keys, "ok": True, "steps": trace})

        if action == "mouse":
            dx = int(args.get("dx", 0))
            dy = int(args.get("dy", 0))
            cmd = f"mouse {dx} {dy}"
            if args.get("buttons") is not None:
                cmd += f" {int(args['buttons'])}"
            res = mgr.exec_command(inst, cmd)
            return _text_result(res.to_dict(), is_error=not res.ok)

        if action == "pv_mouse":
            sid = int(args.get("screen_id", 0))
            x = int(args.get("x", 0))
            y = int(args.get("y", 0))
            cmd = f"pv-mouse {sid} {x} {y}"
            if args.get("buttons") is not None:
                cmd += f" {int(args['buttons'])}"
                if args.get("wheel") is not None:
                    cmd += f" {int(args['wheel'])}"
            res = mgr.exec_command(inst, cmd)
            return _text_result(res.to_dict(), is_error=not res.ok)

        return _text_result(f"unknown send_input action '{action}'", is_error=True)

    if name == "serial_io":
        inst = args.get("instance")
        action = str(args["action"])
        ch = str(args.get("channel", "b")).lower()
        if action == "status":
            res = mgr.exec_command(inst, "serial status")
        elif action == "configure":
            spec = str(args.get("spec", "")).strip()
            res = mgr.exec_command(inst, f"serial {ch} {spec}".strip())
        elif action == "send_hex":
            hex_s = str(args["hex"]).strip()
            res = mgr.exec_command(inst, f"serial-rx {ch} {hex_s}")
        elif action == "send_text":
            hex_s = str(args["text"]).encode("utf-8").hex()
            res = mgr.exec_command(inst, f"serial-rx {ch} {hex_s}")
        elif action == "read":
            res = mgr.exec_command(inst, f"(emu/serial-read :{ch})")
        elif action == "wait_text":
            pat = _escape_s7_string(str(args["pattern"]))
            max_steps = int(args.get("max_steps", 50000000))
            slice_steps = int(args.get("slice_steps", 50000))
            res = mgr.exec_command(
                inst,
                f'(emu/wait-serial-text :{ch} "{pat}" {max_steps} {slice_steps})',
                timeout=max(mgr.default_timeout, 60.0),
            )
        else:
            return _text_result(f"unknown serial_io action '{action}'", is_error=True)
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "debug_inspect":
        inst = args.get("instance")
        action = str(args["action"])
        if action in ("regs", "trap-info"):
            cmd = action
        elif action in ("bt", "bt-sym"):
            mf = args.get("max_frames")
            cmd = f"{action} {int(mf)}" if mf is not None else action
        elif action == "disasm":
            parts = ["disasm"]
            if args.get("lisp"):
                parts.append("--lisp")
            if args.get("vma"):
                parts.append(str(args["vma"]))
            if args.get("count") is not None:
                parts.append(str(int(args["count"])))
            cmd = " ".join(parts)
        elif action == "inspect":
            cmd = f"inspect {args['vma']}"
        else:
            return _text_result(f"unknown debug_inspect action '{action}'", is_error=True)
        res = mgr.exec_command(inst, cmd)
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "read_memory":
        inst = args.get("instance")
        space = str(args.get("space", "vma")).lower()
        cmd_name = "pma" if space == "pma" else "mem"
        addr_raw = str(args["address"]).strip()
        addr = int(addr_raw, 0)
        total = int(args.get("count", 16))
        all_lines: List[str] = []
        offset = 0
        last_res: Optional[CommandResult] = None
        while offset < total:
            chunk = min(128, total - offset)
            res = mgr.exec_command(inst, f"{cmd_name} 0x{addr + offset:X} {chunk}")
            last_res = res
            if not res.ok:
                return _text_result(res.to_dict(), is_error=True)
            # Strip intermediate OK lines except the last
            body = res.lines[:-1] if res.lines and _is_term(res.lines[-1]) else res.lines
            all_lines.extend(body)
            offset += chunk
        return _text_result(
            {
                "instance": last_res.instance_id if last_res else inst,
                "space": space,
                "address": f"0x{addr:X}",
                "count": total,
                "ok": True,
                "output": "\n".join(all_lines),
            }
        )

    if name == "breakpoints":
        inst = args.get("instance")
        action = str(args["action"])
        addr = str(args.get("address", "")).strip()
        idx = args.get("index")
        mapping = {
            "break_add": f"break {addr}",
            "break_del": f"break del {addr}",
            "break_clear": "break clear",
            "break_list": "break list",
            "watch_vma": f"watch vma {addr}",
            "watch_pma": f"watch pma {addr}",
            "watch_list": "watch list",
            "watch_clear": f"watch clear {int(idx)}" if idx is not None else "watch clear",
        }
        cmd = mapping.get(action)
        if not cmd:
            return _text_result(f"unknown breakpoints action '{action}'", is_error=True)
        res = mgr.exec_command(inst, cmd)
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "profile":
        inst = args.get("instance")
        action = str(args["action"])
        timeout = float(args.get("timeout", 60.0))
        if action == "sample":
            steps = args.get("steps")
            cmd = f"sample {int(steps)}" if steps is not None else "sample"
        else:
            s = int(args.get("samples", 200))
            k = int(args.get("steps_per_sample", 100))
            fp = args.get("folded_path")
            cmd = f"sample-sym {s} {k}" + (f" {fp}" if fp else "")
        res = mgr.exec_command(inst, cmd, timeout=timeout)
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "framethrower":
        inst = args.get("instance")
        action = str(args["action"])
        parts = ["ft", action]
        if args.get("slot") is not None:
            parts.append(str(args["slot"]))
        if args.get("address") is not None:
            parts.append(str(args["address"]))
        if args.get("count") is not None:
            parts.append(str(int(args["count"])))
        res = mgr.exec_command(inst, " ".join(parts))
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "storage_and_devices":
        inst = args.get("instance")
        sub = str(args["subsystem"])
        extra = str(args.get("args", "")).strip()
        cmd = f"{sub} {extra}".strip()
        res = mgr.exec_command(inst, cmd)
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "snapshot_and_checkpoint":
        inst = args.get("instance")
        action = str(args["action"])
        arg = str(args.get("arg", "")).strip()
        timeout = float(args.get("timeout", 60.0))
        if action.startswith("ckpt_"):
            sub = action[5:]
            cmd = f"ckpt {sub} {arg}".strip()
        else:
            cmd = f"{action} {arg}".strip()
        res = mgr.exec_command(inst, cmd, timeout=timeout)
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "run_command":
        res = mgr.exec_command(
            args.get("instance"),
            str(args["command"]),
            timeout=args.get("timeout"),
        )
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "s7_eval":
        expr = re.sub(r"[\r\n]+", " ", str(args["expr"])).strip()
        if not expr.startswith("("):
            return _text_result("s7_eval expects an S-expression starting with '('", is_error=True)
        res = mgr.exec_command(args.get("instance"), expr, timeout=args.get("timeout"))
        return _text_result(res.to_dict(), is_error=not res.ok)

    if name == "multi_exec":
        results = mgr.multi_exec(
            instances=args.get("instances", "all"),
            command=args.get("command"),
            s7_expr=args.get("s7_expr"),
            commands=args.get("commands"),
            timeout=args.get("timeout"),
        )
        any_err = any(not r.ok for r in results)
        all_err = bool(results) and all(not r.ok for r in results)
        return _text_result(
            {
                "count": len(results),
                "all_ok": not any_err,
                "results": [r.to_dict() for r in results],
            },
            is_error=all_err,
        )

    return _text_result(f"unknown tool '{name}'", is_error=True)


# =============================================================================
# MCP JSON-RPC 2.0 Stdio Server
# =============================================================================

class McpServer:
    def __init__(self, mgr: InstanceManager):
        self.mgr = mgr
        self.tools = build_tool_specs()
        self._write_lock = threading.Lock()

    def _send(self, payload: Dict[str, Any]) -> None:
        line = json.dumps(payload, separators=(",", ":")) + "\n"
        with self._write_lock:
            sys.stdout.write(line)
            sys.stdout.flush()

    def _reply(self, req_id: Any, result: Any) -> Dict[str, Any]:
        return {"jsonrpc": "2.0", "id": req_id, "result": result}

    def _error(self, req_id: Any, code: int, message: str, data: Any = None) -> Dict[str, Any]:
        err: Dict[str, Any] = {"code": code, "message": message}
        if data is not None:
            err["data"] = data
        return {"jsonrpc": "2.0", "id": req_id, "error": err}

    def handle_message(self, msg: Dict[str, Any]) -> Optional[Dict[str, Any]]:
        if not isinstance(msg, dict) or msg.get("jsonrpc") != "2.0":
            return self._error(msg.get("id") if isinstance(msg, dict) else None, -32600, "Invalid Request")

        method = msg.get("method")
        req_id = msg.get("id")
        params = msg.get("params") or {}

        # Notifications have no 'id'
        if req_id is None:
            return None

        if method == "initialize":
            client_ver = params.get("protocolVersion")
            proto = client_ver if client_ver in SUPPORTED_PROTOCOL_VERSIONS else DEFAULT_PROTOCOL_VERSION
            return self._reply(
                req_id,
                {
                    "protocolVersion": proto,
                    "capabilities": {
                        "tools": {"listChanged": False},
                        "resources": {"subscribe": False, "listChanged": False},
                    },
                    "serverInfo": {"name": SERVER_NAME, "version": SERVER_VERSION},
                    "instructions": SERVER_INSTRUCTIONS,
                },
            )

        if method == "ping":
            return self._reply(req_id, {})

        if method == "tools/list":
            return self._reply(req_id, {"tools": self.tools})

        if method == "tools/call":
            tool_name = params.get("name")
            tool_args = params.get("arguments") or {}
            if not isinstance(tool_name, str):
                return self._error(req_id, -32602, "tools/call requires string 'name'")
            try:
                result = dispatch_tool(self.mgr, tool_name, tool_args)
                return self._reply(req_id, result)
            except Exception as exc:
                return self._reply(req_id, _text_result(f"Tool error: {exc}", is_error=True))

        if method == "resources/list":
            resources: List[Dict[str, Any]] = [
                {
                    "uri": "xl1200://instances",
                    "name": "Running XL1200 Instances",
                    "description": "Live JSON inventory of discovered and registered emulator instances.",
                    "mimeType": "application/json",
                }
            ]
            for rec in self.mgr.discover():
                resources.append(
                    {
                        "uri": f"xl1200://instance/{rec.id}/state",
                        "name": f"XL1200 {rec.id} State",
                        "description": f"Live CPU and board state of {rec.id} ({rec.endpoint}).",
                        "mimeType": "application/json",
                    }
                )
                resources.append(
                    {
                        "uri": f"xl1200://instance/{rec.id}/screen.png",
                        "name": f"XL1200 {rec.id} Screen (PNG)",
                        "description": f"Live monochrome console + LED strip PNG screenshot of {rec.id}.",
                        "mimeType": "image/png",
                    }
                )
            return self._reply(req_id, {"resources": resources})

        if method == "resources/templates/list":
            return self._reply(
                req_id,
                {
                    "resourceTemplates": [
                        {
                            "uriTemplate": "xl1200://instance/{id}/state",
                            "name": "XL1200 Instance State",
                            "mimeType": "application/json",
                        },
                        {
                            "uriTemplate": "xl1200://instance/{id}/screen.png",
                            "name": "XL1200 Instance Screenshot (PNG)",
                            "mimeType": "image/png",
                        },
                    ]
                },
            )

        if method == "resources/read":
            uri = params.get("uri")
            if not isinstance(uri, str):
                return self._error(req_id, -32602, "resources/read requires string 'uri'")
            try:
                return self._reply(req_id, self._read_resource(uri))
            except Exception as exc:
                return self._error(req_id, -32603, f"failed to read resource '{uri}': {exc}")

        return self._error(req_id, -32601, f"Method not found: {method}")

    def _read_resource(self, uri: str) -> Dict[str, Any]:
        if uri == "xl1200://instances":
            items = self.mgr.list_with_status(probe_state=True)
            return {
                "contents": [
                    {
                        "uri": uri,
                        "mimeType": "application/json",
                        "text": json.dumps({"count": len(items), "instances": items}, indent=2),
                    }
                ]
            }

        m_state = re.match(r"^xl1200://instance/([^/]+)/state$", uri)
        if m_state:
            iid = m_state.group(1)
            res = self.mgr.exec_command(iid, "state")
            payload = res.to_dict()
            if res.ok:
                payload["parsed"] = parse_kv_status(res.status_line)
            return {
                "contents": [
                    {
                        "uri": uri,
                        "mimeType": "application/json",
                        "text": json.dumps(payload, indent=2),
                    }
                ]
            }

        m_screen = re.match(r"^xl1200://instance/([^/]+)/screen\.png$", uri)
        if m_screen:
            iid = m_screen.group(1)
            _, png_bytes = capture_screenshot_png(self.mgr, iid, mode="panel")
            return {
                "contents": [
                    {
                        "uri": uri,
                        "mimeType": "image/png",
                        "blob": base64.b64encode(png_bytes).decode("ascii"),
                    }
                ]
            }

        raise ValueError(f"unsupported resource URI '{uri}'")

    def serve_stdio(self) -> int:
        for raw_line in sys.stdin:
            line = raw_line.strip()
            if not line:
                continue
            try:
                msg = json.loads(line)
            except json.JSONDecodeError as exc:
                self._send(self._error(None, -32700, f"Parse error: {exc}"))
                continue
            try:
                resp = self.handle_message(msg)
            except Exception as exc:
                req_id = msg.get("id") if isinstance(msg, dict) else None
                resp = self._error(req_id, -32603, f"Internal error: {exc}")
            if resp is not None:
                self._send(resp)
        return 0


def parse_instance_spec(spec: str) -> Tuple[str, str]:
    if "=" not in spec:
        raise ValueError(f"expected ALIAS=ENDPOINT, got '{spec}'")
    alias, ep = spec.split("=", 1)
    return alias.strip(), ep.strip()


def main(argv: Optional[List[str]] = None) -> int:
    p = argparse.ArgumentParser(
        description="Zero-dependency MCP stdio server for operating one or more Ivory XL1200 emulator instances."
    )
    p.add_argument(
        "--instance",
        action="append",
        default=[],
        metavar="ALIAS=ENDPOINT",
        help="Pre-register an instance (e.g. nodeA=127.0.0.1:12345 or main=/tmp/ivory-xl1200-123.sock). Repeatable.",
    )
    p.add_argument(
        "--timeout",
        type=float,
        default=20.0,
        help="Default per-command IPC timeout in seconds (default: 20.0).",
    )
    p.add_argument(
        "--default-binary",
        help="Default ivory-xl1200 executable path for launch_instance.",
    )
    p.add_argument(
        "--version",
        action="version",
        version=f"{SERVER_NAME} {SERVER_VERSION}",
    )
    args = p.parse_args(argv)

    mgr = InstanceManager(default_timeout=args.timeout, default_binary=args.default_binary)

    env_specs = os.environ.get("XL1200_MCP_INSTANCES", "").strip()
    if env_specs:
        for item in env_specs.split(","):
            item = item.strip()
            if item:
                alias, ep = parse_instance_spec(item)
                mgr.register(alias, ep)

    for spec in args.instance:
        alias, ep = parse_instance_spec(spec)
        mgr.register(alias, ep)

    server = McpServer(mgr)
    return server.serve_stdio()


if __name__ == "__main__":
    sys.exit(main())

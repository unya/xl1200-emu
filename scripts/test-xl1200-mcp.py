#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""
Automated unit + live multi-instance integration tests for scripts/xl1200-mcp.py.

Runs pure-Python PNG codec tests, JSON-RPC 2.0 MCP stdio protocol tests, and
(when emu/build/ivory-xl1200 is present) simultaneous 2-instance headless
emulator puppetry, s7 eval, and PNG screenshot tests.
"""

from __future__ import annotations

import base64
import importlib.util
import json
import os
import struct
import subprocess
import sys
sys.dont_write_bytecode = True
import tempfile
import zlib
from typing import Any, Dict, List, Tuple


SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(SCRIPT_DIR)
MCP_SCRIPT = os.path.join(SCRIPT_DIR, "xl1200-mcp.py")


def load_mcp_module():
    spec = importlib.util.spec_from_file_location("xl1200_mcp", MCP_SCRIPT)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    sys.modules["xl1200_mcp"] = mod
    spec.loader.exec_module(mod)
    return mod


def verify_png_bytes(png: bytes) -> Tuple[int, int, int, int, bytes]:
    """Validate PNG signature, chunk CRCs, IHDR, IDAT zlib payload, and IEND.

    Returns (width, height, bit_depth, color_type, raw_scanlines).
    """
    assert png[:8] == b"\x89PNG\r\n\x1a\n", "invalid PNG signature"
    pos = 8
    ihdr_info = None
    idat_parts: List[bytes] = []
    saw_iend = False
    while pos < len(png):
        length = struct.unpack(">I", png[pos : pos + 4])[0]
        ctype = png[pos + 4 : pos + 8]
        data = png[pos + 8 : pos + 8 + length]
        crc_got = struct.unpack(">I", png[pos + 8 + length : pos + 12 + length])[0]
        crc_exp = zlib.crc32(ctype + data) & 0xFFFFFFFF
        assert crc_got == crc_exp, f"CRC mismatch on chunk {ctype!r}"
        pos += 12 + length
        if ctype == b"IHDR":
            w, h, bd, ct, comp, flt, inter = struct.unpack(">IIBBBBB", data)
            assert comp == 0 and flt == 0 and inter == 0
            ihdr_info = (w, h, bd, ct)
        elif ctype == b"IDAT":
            idat_parts.append(data)
        elif ctype == b"IEND":
            saw_iend = True
            break
    assert ihdr_info is not None, "missing IHDR"
    assert saw_iend, "missing IEND"
    assert pos == len(png), "trailing bytes after IEND"
    raw = zlib.decompress(b"".join(idat_parts))
    return ihdr_info[0], ihdr_info[1], ihdr_info[2], ihdr_info[3], raw


def test_png_codec(mod) -> None:
    # 1. P6 PPM (4x2 RGB with comment in header)
    rgb = bytes(
        [
            255, 0, 0,   0, 255, 0,   0, 0, 255,   128, 128, 128,
            10, 20, 30,  40, 50, 60,  70, 80, 90,  255, 255, 255,
        ]
    )
    ppm = b"P6\n# test comment\n4 2\n255\n" + rgb
    w, h, png = mod.pnm_to_png(ppm)
    assert (w, h) == (4, 2)
    pw, ph, bd, ct, raw = verify_png_bytes(png)
    assert (pw, ph, bd, ct) == (4, 2, 8, 2)
    assert raw == b"\x00" + rgb[:12] + b"\x00" + rgb[12:]

    # 2. P6 PPM downscaled 2x (scale=0.5 -> 2x1)
    w2, h2, png2 = mod.pnm_to_png(ppm, scale=0.5)
    assert (w2, h2) == (2, 1)
    pw2, ph2, bd2, ct2, raw2 = verify_png_bytes(png2)
    assert (pw2, ph2, bd2, ct2) == (2, 1, 8, 2)
    # Samples (0,0) = red and (2,0) = blue
    assert raw2 == b"\x00" + bytes([255, 0, 0, 0, 0, 255])

    # 3. P4 PBM (8x2 monochrome: row 0 = 0xAA black/white alternating, row 1 = 0xFF all black)
    pbm = b"P4\n# mono\n8 2\n" + bytes([0xAA, 0xFF])
    bw_w, bw_h, bw_png = mod.pnm_to_png(pbm)
    assert (bw_w, bw_h) == (8, 2)
    pw3, ph3, bd3, ct3, raw3 = verify_png_bytes(bw_png)
    assert (pw3, ph3, bd3, ct3) == (8, 2, 1, 0)
    # PBM 1=black -> PNG 0=black (XOR 0xFF): 0xAA^0xFF=0x55, 0xFF^0xFF=0x00
    assert raw3 == b"\x00\x55\x00\x00"

    # 4. P5 PGM (2x2 grayscale)
    pgm = b"P5\n2 2\n255\n" + bytes([0, 64, 128, 255])
    gw, gh, gpng = mod.pnm_to_png(pgm)
    assert (gw, gh) == (2, 2)
    pw4, ph4, bd4, ct4, raw4 = verify_png_bytes(gpng)
    assert (pw4, ph4, bd4, ct4) == (2, 2, 8, 0)
    assert raw4 == b"\x00\x00\x40\x00\x80\xff"
    print("[PASS] PNG codec tests (P4 PBM, P5 PGM, P6 PPM, comments, downscale, CRC32)")


class McpClient:
    def __init__(self, extra_args: List[str] = ()):
        self.proc = subprocess.Popen(
            [sys.executable, MCP_SCRIPT, *extra_args],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            bufsize=1,
        )
        self._next_id = 1

    def send_raw(self, line: str) -> None:
        assert self.proc.stdin is not None
        self.proc.stdin.write(line + "\n")
        self.proc.stdin.flush()

    def recv(self) -> Dict[str, Any]:
        assert self.proc.stdout is not None
        line = self.proc.stdout.readline()
        assert line, f"EOF from MCP server; stderr={self.proc.stderr.read() if self.proc.stderr else ''}"
        return json.loads(line)

    def call(self, method: str, params: Dict[str, Any] = None) -> Dict[str, Any]:
        rid = self._next_id
        self._next_id += 1
        msg: Dict[str, Any] = {"jsonrpc": "2.0", "id": rid, "method": method}
        if params is not None:
            msg["params"] = params
        self.send_raw(json.dumps(msg))
        resp = self.recv()
        assert resp.get("id") == rid, f"mismatched id: {resp}"
        return resp

    def notify(self, method: str, params: Dict[str, Any] = None) -> None:
        msg: Dict[str, Any] = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            msg["params"] = params
        self.send_raw(json.dumps(msg))

    def tool(self, name: str, arguments: Dict[str, Any] = None) -> Dict[str, Any]:
        resp = self.call("tools/call", {"name": name, "arguments": arguments or {}})
        assert "result" in resp, f"tool {name} returned protocol error: {resp}"
        return resp["result"]

    def close(self) -> None:
        if self.proc.stdin:
            self.proc.stdin.close()
        self.proc.wait(timeout=10)


def test_mcp_protocol_and_live_multi_instance() -> None:
    emu_bin = os.path.join(REPO_ROOT, "emu", "build", "ivory-xl1200")
    rom_candidates = [
        os.path.join(REPO_ROOT, "prom", "build", "custom-rom.dump"),
        os.path.join(REPO_ROOT, "ivory-fep-roms", "fep330", "rom.dump"),
    ]
    rom_path = next((p for p in rom_candidates if os.path.isfile(p)), None)

    cli = McpClient()
    try:
        # 1. Initialize & protocol checks
        init = cli.call(
            "initialize",
            {
                "protocolVersion": "2025-03-26",
                "capabilities": {},
                "clientInfo": {"name": "test-harness", "version": "1.0"},
            },
        )
        assert init["result"]["protocolVersion"] == "2025-03-26"
        assert init["result"]["serverInfo"]["name"] == "ivory-xl1200-mcp"
        cli.notify("notifications/initialized")

        ping = cli.call("ping")
        assert ping["result"] == {}

        tools_resp = cli.call("tools/list")
        tool_names = {t["name"] for t in tools_resp["result"]["tools"]}
        expected_tools = {
            "list_instances",
            "register_instance",
            "unregister_instance",
            "launch_instance",
            "get_state",
            "execution_control",
            "screenshot",
            "multi_screenshot",
            "send_input",
            "serial_io",
            "debug_inspect",
            "read_memory",
            "breakpoints",
            "profile",
            "framethrower",
            "storage_and_devices",
            "snapshot_and_checkpoint",
            "run_command",
            "s7_eval",
            "multi_exec",
        }
        assert expected_tools.issubset(tool_names), f"missing tools: {expected_tools - tool_names}"

        # Parse error & unknown method
        cli.send_raw("{not valid json")
        perr = cli.recv()
        assert perr["error"]["code"] == -32700
        merr = cli.call("no/such/method")
        assert merr["error"]["code"] == -32601

        # Resource templates
        rt = cli.call("resources/templates/list")
        assert len(rt["result"]["resourceTemplates"]) >= 2
        print("[PASS] MCP JSON-RPC 2.0 protocol & tool schema tests")

        if not os.path.isfile(emu_bin):
            print(f"[SKIP] Live multi-instance test ({emu_bin} not built)")
            return

        # 2. Launch TWO simultaneous headless ivory-xl1200 instances!
        launch_args_common: Dict[str, Any] = {
            "headless": True,
            "binary": emu_bin,
            "ram_mw": 4,
            "extra_args": ["--no-idle-yield"],
        }
        if rom_path:
            launch_args_common["rom"] = rom_path

        r_a = cli.tool("launch_instance", {**launch_args_common, "alias": "node-a"})
        assert not r_a["isError"], f"launch node-a failed: {r_a}"
        r_b = cli.tool("launch_instance", {**launch_args_common, "alias": "node-b"})
        assert not r_b["isError"], f"launch node-b failed: {r_b}"

        # 3. Verify list_instances discovers both in parallel
        lst = cli.tool("list_instances", {"probe_state": True})
        assert not lst["isError"]
        lst_data = json.loads(lst["content"][0]["text"])
        ids = {i["id"] for i in lst_data["instances"] if i.get("alive")}
        assert {"node-a", "node-b"}.issubset(ids), f"expected both nodes alive, got {ids}"

        # 4. Pause both simultaneously via multi_exec broadcast
        p_res = cli.tool("multi_exec", {"instances": ["node-a", "node-b"], "command": "pause"})
        assert not p_res["isError"]
        p_data = json.loads(p_res["content"][0]["text"])
        assert p_data["all_ok"], f"multi_exec pause failed: {p_data}"

        # 5. Heterogeneous simultaneous multi_exec (s7 eval on node-a + regs on node-b)
        m_res = cli.tool(
            "multi_exec",
            {
                "commands": {
                    "node-a": "(+ 40 2)",
                    "node-b": "(+ 100 23)",
                }
            },
        )
        assert not m_res["isError"]
        m_data = json.loads(m_res["content"][0]["text"])
        by_id = {r["instance"]: r for r in m_data["results"]}
        assert "42" in by_id["node-a"]["output"] and by_id["node-a"]["ok"]
        assert "123" in by_id["node-b"]["output"] and by_id["node-b"]["ok"]

        # 6. Direct s7_eval tool
        s7_r = cli.tool("s7_eval", {"instance": "node-a", "expr": "(list 'ok (emu/paused?))"})
        assert not s7_r["isError"]
        assert "(ok #t)" in json.loads(s7_r["content"][0]["text"])["output"]

        # 7. Screenshots (panel, bw, downscaled, save_path) & multi_screenshot
        with tempfile.TemporaryDirectory(prefix="xl1200-mcp-test-") as td:
            out_png = os.path.join(td, "node-a.png")
            sh_r = cli.tool(
                "screenshot",
                {"instance": "node-a", "mode": "panel", "scale": 0.5, "save_path": out_png},
            )
            assert not sh_r["isError"], f"screenshot failed: {sh_r}"
            assert sh_r["content"][1]["type"] == "image"
            assert sh_r["content"][1]["mimeType"] == "image/png"
            png_bytes = base64.b64decode(sh_r["content"][1]["data"])
            pw, ph, bd, ct, _ = verify_png_bytes(png_bytes)
            assert pw > 0 and ph > 0 and bd == 8 and ct == 2
            assert os.path.isfile(out_png) and os.path.getsize(out_png) == len(png_bytes)

            bw_r = cli.tool("screenshot", {"instance": "node-b", "mode": "bw"})
            assert not bw_r["isError"]
            bw_bytes = base64.b64decode(bw_r["content"][1]["data"])
            bw_w, bw_h, bw_bd, bw_ct, _ = verify_png_bytes(bw_bytes)
            assert bw_w > 0 and bw_h > 0 and bw_bd == 1 and bw_ct == 0

        msh_r = cli.tool(
            "multi_screenshot",
            {"instances": ["node-a", "node-b"], "mode": "panel", "scale": 0.5},
        )
        assert not msh_r["isError"]
        images = [c for c in msh_r["content"] if c.get("type") == "image"]
        assert len(images) == 2, f"expected 2 images from multi_screenshot, got {len(images)}"
        for img in images:
            assert img["mimeType"] == "image/png"
            verify_png_bytes(base64.b64decode(img["data"]))

        # 8. Resources read (state + screen.png)
        res_state = cli.call("resources/read", {"uri": "xl1200://instance/node-a/state"})
        assert res_state["result"]["contents"][0]["mimeType"] == "application/json"
        res_png = cli.call("resources/read", {"uri": "xl1200://instance/node-b/screen.png"})
        assert res_png["result"]["contents"][0]["mimeType"] == "image/png"
        verify_png_bytes(base64.b64decode(res_png["result"]["contents"][0]["blob"]))

        # 9. Puppetry & debugging spot checks (breakpoints, read_memory, ckpt, mouse/chord)
        bp_r = cli.tool("breakpoints", {"instance": "node-a", "action": "break_add", "address": "0xF8000000"})
        assert not bp_r["isError"]
        bpl_r = cli.tool("breakpoints", {"instance": "node-a", "action": "break_list"})
        assert "F8000000" in json.loads(bpl_r["content"][0]["text"])["output"].upper()
        cli.tool("breakpoints", {"instance": "node-a", "action": "break_clear"})

        mem_r = cli.tool("read_memory", {"instance": "node-a", "space": "pma", "address": "0x0", "count": 4})
        assert not mem_r["isError"]

        ck_r = cli.tool("snapshot_and_checkpoint", {"instance": "node-a", "action": "ckpt_take", "arg": "mcp-test"})
        assert not ck_r["isError"]
        rw_r = cli.tool("snapshot_and_checkpoint", {"instance": "node-a", "action": "rewind"})
        assert not rw_r["isError"]

        inp_r = cli.tool("send_input", {"instance": "node-a", "action": "mouse", "dx": 5, "dy": -3, "buttons": 0})
        assert not inp_r["isError"]
        ch_r = cli.tool("send_input", {"instance": "node-a", "action": "chord", "keys": ["control", "m"]})
        assert not ch_r["isError"]

        # 10. Cleanly quit both instances simultaneously
        q_res = cli.tool("multi_exec", {"instances": ["node-a", "node-b"], "command": "quit"})
        assert not q_res["isError"]
        print("[PASS] Live 2-instance simultaneous MCP integration tests (launch, multi_exec, s7_eval, PNG screenshots, resources, puppetry, ckpt/rewind, quit)")
    finally:
        cli.close()


def main() -> int:
    mod = load_mcp_module()
    test_png_codec(mod)
    test_mcp_protocol_and_live_multi_instance()
    return 0


if __name__ == "__main__":
    sys.exit(main())

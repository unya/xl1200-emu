# Ivory XL1200 MCP Server (`scripts/xl1200-mcp.py`)

A zero-dependency [Model Context Protocol (MCP)](https://modelcontextprotocol.io/) stdio server that exposes all `debug_ctl` IPC commands, `s7` Scheme scripting/evaluation, keyboard/mouse/serial puppetry, symbolic debugging, and PNG screenshot capture across **multiple running Ivory XL1200 emulator instances simultaneously**.

- **Zero external dependencies**: Pure Python 3 standard library (`socket`, `zlib`, `struct`, `json`, `concurrent.futures`). No `pip`, `npm`, `Pillow`, `ImageMagick`, or `ffmpeg` required.
- **Cross-platform**: Connects to POSIX `AF_UNIX` sockets (`/tmp/ivory-xl1200-<pid>.sock`), Windows Named Pipes (`\\.\pipe\ivory-xl1200-<pid>`), and dual-stack TCP (`--debug-tcp host:port`).
- **Built-in PNG screenshot encoding**: Converts the emulator's native `P4` PBM (`dump`) and `P6` PPM (`dump-panel`, `color-dump`) frames directly into compressed `image/png` (`ImageContent`) in pure Python (`zlib` + `struct`), with optional integer downscaling (`scale=0.5`) and optional `.png` disk output (`save_path`).
- **Simultaneous multi-instance operation**: Auto-discovers all live local instances, supports registering remote TCP/custom endpoints under aliases, launching managed headless/GUI instances, and executing commands or capturing screenshots across multiple instances in parallel (`exec`, `screenshot`).

---

## Quick Setup for AI Agents

### Direct Python (from repository or unpacked release bundle)

Add to your MCP client configuration (Antigravity, Claude Desktop, Claude Code, Cursor, Codex, etc.):

```json
{
  "mcpServers": {
    "xl1200": {
      "command": "python3",
      "args": ["/path/to/ivory/scripts/xl1200-mcp.py"]
    }
  }
}
```

On Windows:

```json
{
  "mcpServers": {
    "xl1200": {
      "command": "python",
      "args": ["C:\\path\\to\\ivory-xl1200\\scripts\\xl1200-mcp.py"]
    }
  }
}
```

### Nix Flake (`ivory-xl1200-mcp`)

```bash
# Run directly
nix run .#mcp

# Or install into your profile
nix profile install .#mcp
```

```json
{
  "mcpServers": {
    "xl1200": {
      "command": "ivory-xl1200-mcp"
    }
  }
}
```

### Pre-registering TCP / Custom Instances

Pass repeatable `--instance ALIAS=ENDPOINT` flags or set `XL1200_MCP_INSTANCES`:

```bash
python3 scripts/xl1200-mcp.py \
  --instance node-a=127.0.0.1:12345 \
  --instance node-b=127.0.0.1:12346
```

---

## Multi-Instance Addressing

Every operational tool accepts an optional `instance` parameter:

- **Alias**: e.g. `"node-a"` (assigned via `--instance` or `instances` `register`/`launch`).
- **Auto-discovered ID or PID**: e.g. `"pid-12345"` or `"12345"`.
- **Direct endpoint**: Unix socket path (`/tmp/ivory-xl1200-12345.sock`), Windows Named Pipe (`\\.\pipe\ivory-xl1200-12345`), or TCP `host:port` (`127.0.0.1:12345`).
- **Omitted**: Automatically targets the sole running instance if exactly one is active; otherwise returns a clear error listing all active instances.

Per-instance locks allow concurrent tool calls against *different* instances to execute in parallel while serializing calls to the *same* instance.

---

## Tool Reference

Five orthogonal tools cover 100% of `debug_ctl` IPC, `s7` Scheme evaluation, multi-instance orchestration, PNG screenshots, and puppetry with minimal prompt schema overhead:

| Tool | Purpose |
| :--- | :--- |
| `instances` | `list` (auto-discover local sockets/pipes + registered/launched instances and probe live `state`), `register` (alias a TCP/socket/pipe endpoint), `unregister`, or `launch` (spawn a headless/GUI `ivory-xl1200` and wait for IPC readiness) |
| `exec` | Run any `debug_ctl` command (`help`, `state`, `regs`, `bt-sym`, `disasm`, `pause`/`cont`/`step`, `break`/`watch`, `sample-sym`, `ft ...`, `serial ...`, `scsi ...`, `ckpt`/`rewind`/`save`/`load`, `quit`) or `s7` S-expression (`(...)`) on a single `instance` or across multiple `instances` in parallel (broadcast `command` or per-instance `commands` map) |
| `screenshot` | Capture `panel` (monochrome + LED bezel), `bw` (1-bit VRAM), or `color` (VME head 0..3) as inline `image/png` — pass `instance` for one machine or `instances` (`"all"` or array) for parallel capture |
| `send_input` | Keyboard & mouse puppetry: `type` (direct or `s7` step-paced), `key`, `keydown`, `keyup`, `chord`, `mouse`, `pv_mouse` |
| `read_memory` | Peek virtual (`vma`) or physical (`pma`) 40-bit words (auto-chunks requests > 128 words) |

## MCP Resources

- `xl1200://instances` — Live JSON inventory of all discovered and registered instances.
- `xl1200://instance/{id}/state` — Live state JSON for instance `{id}`.
- `xl1200://instance/{id}/screen.png` — Live `image/png` screenshot of instance `{id}`.

---

## Testing

```bash
python3 scripts/test-xl1200-mcp.py
```

Runs pure-Python PNG encoder verification (P4 PBM, P5 PGM, P6 PPM, comments, downscaling, CRC32), MCP stdio JSON-RPC 2.0 protocol tests, and (when `emu/build/ivory-xl1200` is built) live 2-instance simultaneous `instances` (`launch`/`list`), parallel `exec` (`debug_ctl` + `s7`), `screenshot`, resource reads, `send_input`, `read_memory`, and checkpoint/rewind verification.

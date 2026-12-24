# `scripts/` Index

Helper scripts grouped by role. All scripts assume invocation from the repository root unless noted otherwise.

## Build, Packaging & Release

| Script | Purpose |
| :--- | :--- |
| `stage-release-extras.sh` | Stages shared bundle extras (`prom/`, `xl1200.scm` derived from `emu/xl1200.scm.example`, scripts, `lisp/xl1200-emu/`, live debug skill) across release targets |
| `bundle-macos-dylibs.sh` | Rewrites and ad-hoc signs macOS `.dylib` dependencies inside release archives |
| `check-human-prose.sh` | Verifies immutable human-attributed prose markers (`> [!HUMAN]`, `<!-- HUMAN:START -->`) against a base revision |

## Genera Installation & Media

| Script | Purpose |
| :--- | :--- |
| `run-genera-autoinstall.sh` | Unattended Genera 8.3 installation driver (`--phase base\|layered\|personalize\|complete\|verify`) using `genera-autoinstall.scm` |
| `genera-autoinstall.scm` | `s7` Scheme automation script (also wired into the GUI **Actions** menu) |
| `build-xl1200-patch-tape.sh` | Packages `XL1200-EMU` + optional `framethrower-hd-sync.lisp` + curated patch sets into a distribution `.TAPE` / SIMH `.tap` |

## Live Debug, IPC & Testing

| Script | Purpose |
| :--- | :--- |
| `xl1200-ctl.py` | Cross-platform control client & interactive REPL (Unix sockets with liveness filtering, Windows Named Pipes, dual-stack TCP) |
| `xl1200-mcp.py` | Zero-dependency multi-instance MCP stdio server exposing all `debug_ctl` / `s7` puppetry operations and built-in PNG screenshot encoding |
| `test-xl1200-mcp.py` | Unit + live 2-instance integration test suite for `xl1200-mcp.py` and its pure-Python PNG encoder |
| `xl1200-test-eval.sh` | Fast snapshot-preload + Serial Ch.B Genera Lisp evaluation harness (~0.2 s resume) |
| `boot-and-eval.scm` | `s7` Scheme backend driven by `xl1200-test-eval.sh` |
| `test-framethrower-color-demos.py` | Compact FrameThrower color demo verification runner built on `xl1200-test-eval.sh` |

## Networking

| Script | Purpose |
| :--- | :--- |
| `xl1200-net.sh` | Unified Linux TAP, optional L2 bridge (`br-xl1200`), and optional IPv4 NAT setup/teardown helper |

## Reference Assets

| Script | Purpose |
| :--- | :--- |
| `assets.tsv` | Pinned SHA-256 manifest of Symbolics manuals and component datasheets (mounted by Hugo) |
| `fetch-assets.sh` | Downloads and verifies `--docs` and `--datasheets` into git-ignored local paths |
| `fetch-linux-vlm.sh` | Optional local reference fetcher for OpenGenera/VLM comparison |

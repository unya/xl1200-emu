# `scripts/` Index

Helper scripts grouped by role. All scripts assume invocation from the repository root unless noted otherwise.

## Build, Packaging & Release

| Script | Purpose |
| :--- | :--- |
| `build.sh` | Interactive / CLI Nix build helper for Linux, Windows, Linux self-contained bundle, and Hugo site |
| `stage-release-extras.sh` | Stages shared bundle extras (`prom/`, `xl1200.scm`, scripts, `lisp/xl1200-emu/`, live debug skill) across release targets |
| `bundle-macos-dylibs.sh` | Rewrites and ad-hoc signs macOS `.dylib` dependencies inside release archives |
| `check-human-prose.sh` | Verifies immutable human-attributed prose markers (`> [!HUMAN]`, `<!-- HUMAN:START -->`) against a base revision |

## Genera Installation & Media

| Script | Purpose |
| :--- | :--- |
| `run-genera-autoinstall.sh` | Unattended Genera 8.3 installation driver using `genera-autoinstall.scm` |
| `genera-autoinstall.scm` | `s7` Scheme automation script (also wired into the GUI **Actions** menu) |
| `build-complete-genera-image.sh` | Builds a patched 1.2 GiB Genera 8.3 image with layered products installed |
| `build-xl1200-patch-tape.sh` | Packages XL1200 patch sets into a SIMH `.tap` distribution tape |
| `install-genera-8.3-from-cdrom.sh` | Interactive/scripted Genera 8.3 CD-ROM install wrapper |
| `xl1200-disk.sh` | Disk image inspection, overlay, and FEPFS helper |
| `run-xl1200-clean.sh` | Launches an isolated clean test configuration |
| `run-xl1200-macivory.sh` | Launches an XL1200 configuration with converted MacIvory media |
| `genera-app-tour.sh` | Drives a scripted visual tour across Genera 8.3 applications |

## Live Debug, IPC & Testing

| Script | Purpose |
| :--- | :--- |
| `xl1200-ctl.sh` | Unix-socket live debugger/control CLI wrapper |
| `xl1200-ctl.py` | Cross-platform control client (Unix sockets, Windows Named Pipes, dual-stack TCP) |
| `xl1200-test-eval.sh` | Fast snapshot-preload + Serial Ch.B Genera Lisp evaluation harness (~0.2 s resume) |
| `boot-and-eval.scm` | `s7` Scheme backend driven by `xl1200-test-eval.sh` |
| `test-framethrower-color-demos.py` | Automated FrameThrower LLE/FPU/AVP color demo & capture verification runner |

## Networking

| Script | Purpose |
| :--- | :--- |
| `xl1200-net-bridge.sh` | Isolated Linux L2 bridge helper for multi-node IPv4/TCP, Chaosnet, and DECnet testing |
| `xl1200-net-tap.sh` | Host TAP interface setup/teardown helper for Ethernet emulation |

## Reference Assets

| Script | Purpose |
| :--- | :--- |
| `assets.tsv` | Pinned SHA-256 manifest of Symbolics manuals and component datasheets (mounted by Hugo) |
| `fetch-assets.sh` | Downloads and verifies `--docs` and `--datasheets` into git-ignored local paths |
| `fetch-linux-vlm.sh` | Optional local reference fetcher for OpenGenera/VLM comparison |

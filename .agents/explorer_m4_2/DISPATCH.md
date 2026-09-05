# Task Assignment: Milestone 4 Explorer 2 — Full System Integration, Bus Routing & Standalone CLI

## Identity
- Role: Technical Explorer
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m4_2/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m4_2/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m4_2/handoff.md`

## Objectives
Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and inspect `crates/xl1200-emu/src/main.rs`, `crates/xl1200-emu/src/bus.rs`, and `crates/xl1200-emu/src/hw/mod.rs`.
Investigate and design the full system integration and standalone CLI:
1. Assembly of all hardware components in `xl1200-emu`:
   - `BootRom` (`ivory-fep-roms/fep330/rom.dump` mapped at `0o777400000`)
   - `HardwareManager` owning `Wd33c93Controller`, `MerlinEsdiStub`, `MerlinIBusCsr`, `MerlinFramebuffer`, `ConsoleSlbQueue`, `Z8530Uart`, `Domino8032Controller`.
   - Guest physical RAM.
   - Virtual disk attachment via `bus.attach_disk()`.
2. Standalone CLI in `crates/xl1200-emu/src/main.rs`:
   - Design command-line flags using `clap`:
     `--rom <PATH>` (default `ivory-fep-roms/fep330/rom.dump`)
     `--disk <PATH>` (optional path to FEP filesystem disk image)
     `--machine <xl1200|nxp1000>` (default `xl1200`)
     `--debug-switch <on|off>` (default `on` for interactive debugging)
     `--serial <stdio|pty|none>` (default `none` or `stdio`)
     `--max-cycles <N>` (optional cycle limit)
     `--trace <N>` (optional execution trace interval)
3. Boot disk image generation workflow:
   - Tooling commands via `ivory-disk` to produce a bootable virtual disk image containing `IFEP-Kernel`.
4. Write your detailed technical recommendations to `/home/pl/projects/ivory/.agents/explorer_m4_2/report.md` and handoff report to `handoff.md`.

## 2026-09-05T21:09:35Z
You are Milestone 4 Explorer 2 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m4_2/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and inspect `crates/xl1200-emu/src/main.rs`, `crates/xl1200-emu/src/bus.rs`, and `crates/xl1200-emu/src/hw/mod.rs`.
Investigate and design full system integration and standalone CLI:
1. Hardware assembly in xl1200-emu: BootRom, HardwareManager (SCSI, ESDI, IBUS, Framebuffer, SLB, UART, Domino), RAM, attached virtual disk.
2. Standalone CLI options in `crates/xl1200-emu/src/main.rs`: --rom, --disk, --machine, --debug-switch, --serial, --max-cycles, --trace.
3. Boot disk generation workflow with `ivory-disk`.
Write your report to `/home/pl/projects/ivory/.agents/explorer_m4_2/report.md` and handoff to `/home/pl/projects/ivory/.agents/explorer_m4_2/handoff.md`.
When done, message your parent with your summary.

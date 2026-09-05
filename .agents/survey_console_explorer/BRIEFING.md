# BRIEFING — 2026-09-05T22:16:00Z

## Mission
Survey and specify the physical B/W video framebuffer, raster registers, keyboard routing, and serial UART controller for standalone XL1200 / NXP1000 hardware emulation.

## 🔒 My Identity
- Archetype: explorer
- Roles: Technical Investigation & Spec Mining
- Working directory: /home/pl/projects/ivory/.agents/survey_console_explorer
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: standalone XL1200 hardware emulation survey

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Strictly adhere to AGENTS.md

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: not yet

## Investigation State
- **Explored paths**:
  - `og2/combined-release/sys.sct/` (`i-sys/wired-screen.lisp`, `i-sys/wired-console.lisp`, `window/main-screen.lisp`, `window/bitmap-screen.lisp`, `embedding/keyboards/keyboards.lisp`)
  - `bitsavers/software/genera_8/` (`XL_User_s_Guide.pdf`, `NXP1000_User_s_Guide.pdf`)
  - `ivory-fep-roms/` (`fep330/rom.dump`, `fep320/`)
  - `crates/xl1200-emu/` (`src/bus.rs`, `src/gui/`, `src/life_support/`)
- **Key findings**:
  - XL1200 (Merlin): 1280x1024 1-bit monochrome video, stride 40 words/line (160 bytes), PMA 0x00880000, 163,840 bytes, BOW mode (0=white, 1=black). SLB 16-bit packet stream for keyboard/mouse. Z8530 SCC (Console Unit 0 DCE, Bulkhead Unit 1 DTE). Motherboard reg 0x0A000000 (Run light bit 1, Heartbeat bit 0).
  - NXP1000 (Domino): Headless compute server. No on-board framebuffer. Intel 8032 microcontroller. 9600-baud 8N1 serial console with 2-position Debug Switch (`Normal` vs `Debug`) and `Ctrl-_` ASCII escape table for Symbolics characters.
  - Integration blueprint for `crates/xl1200-emu/src/hw/` (`framebuffer.rs`, `console_slb.rs`, `uart_z8530.rs`, `domino_8032.rs`).
- **Unexplored areas**: Color VME FrameThrower registers (out of scope for base console boot).

## Key Decisions Made
- Documented full hardware taxonomy, video geometry, SLB protocol, scan code tables, Z8530 register model, and NXP1000 headless operation.
- Authored comprehensive `report.md` and 5-component `handoff.md`.

## Artifact Index
- `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md` — Full technical survey report
- `/home/pl/projects/ivory/.agents/survey_console_explorer/handoff.md` — 5-component handoff report
- `/home/pl/projects/ivory/.agents/survey_console_explorer/progress.md` — Liveness heartbeat

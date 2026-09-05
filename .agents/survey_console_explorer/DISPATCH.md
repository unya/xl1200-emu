# Task Assignment: Survey Explorer 3 — Physical Video Framebuffer & Serial UART Specifications

## Identity
- Role: Technical Investigation & Spec Mining
- Working Directory: `/home/pl/projects/ivory/.agents/survey_console_explorer/`
- Target Report: `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/survey_console_explorer/handoff.md`

## Objectives
Investigate the physical video console (B/W bitmapped framebuffer) and serial UART console specifications for standalone XL1200 / NXP1000 hardware:
1. Physical B/W Video Framebuffer:
   - What physical memory addresses or I/O ranges map to the video framebuffer?
   - What are the screen dimensions (e.g. 1280x1024, 1024x768?), stride, bit-depth (1-bit monochrome?), and polarity (0=black or 1=black)?
   - What raster timing, video control registers, or palette registers exist, and where are they mapped?
   - How does the physical keyboard connect and route events (keyboard controller chip, scan codes, registers)?
2. Serial UART Controller:
   - What UART chip is used on XL1200 / NXP1000 (e.g. Z8530 SCC, 16550 UART, or memory-mapped ASIC)?
   - What are the register base addresses, offsets, register meanings (data, status, line control, baud rate generator), and clock frequency?
   - How does the FEP 3.30 ROM initialize and communicate over UART (polling vs interrupts)?
   - How does headless NXP1000 console operation work over serial?
3. Codebase Integration:
   - How should `xl1200-emu` integrate the framebuffer (e.g., in headless/test mode vs GUI/window) and UART (stdin/stdout, pseudo-terminal, or stream buffers)?

## Authoritative Inputs
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read this first!)
- `docs/DEVELOPER_GUIDE.md`
- `docs/macivory-vs-xl1200-fep.md`
- `og2/combined-release/sys.sct/window/` and `og2/combined-release/sys.sct/i-sys/`
- `crates/xl1200-emu/`

## Requirements & Constraints
- Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` completely.
- Strictly adhere to AGENTS.md.
- Document exact addresses, register layouts, bitfields, and integration strategy in `report.md`.
- Write a complete `handoff.md` and `progress.md` in your working directory when finished.

## 2026-09-05T20:01:06Z
You are Survey Explorer 3 for the Symbolics Ivory XL1200 standalone emulation project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/survey_console_explorer/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `docs/DEVELOPER_GUIDE.md`, `docs/macivory-vs-xl1200-fep.md`, and references in `og2/combined-release/sys.sct/window/` and `crates/xl1200-emu/`.
Investigate the physical B/W video framebuffer (memory range, dimensions, stride, raster registers, keyboard routing) and serial UART controller (chip architecture, base address, registers, baud/status, headless NXP1000 operation).
Write your full findings to `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md`.
Write your handoff report to `/home/pl/projects/ivory/.agents/survey_console_explorer/handoff.md` and keep `/home/pl/projects/ivory/.agents/survey_console_explorer/progress.md` updated.
When done, message your parent with your summary.

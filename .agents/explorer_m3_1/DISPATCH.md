# Task Assignment: Milestone 3 Explorer 1 — Physical B/W Framebuffer & Video Memory Mapping

## Identity
- Role: Technical Explorer
- Working Directory: `/home/pl/projects/ivory/.agents/explorer_m3_1/`
- Target Report: `/home/pl/projects/ivory/.agents/explorer_m3_1/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/explorer_m3_1/handoff.md`

## Objectives
Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md`.
Investigate and design `crates/xl1200-emu/src/hw/framebuffer.rs`:
1. Physical memory mapping: `0x0088_0000` to `0x008A_7FFF` (PMA), 40,960 32-bit words (163,840 bytes, exactly 160 256-word Ivory pages).
2. Scanline geometry: 1280×1024 resolution, 40 32-bit words (160 bytes) per scanline.
3. Pixel bit order: Bit 0 = leftmost pixel (x=0), Bit 31 = rightmost pixel (x=31).
4. Display polarity (Black-on-White / BOW mode): 0 = White (background), 1 = Black (ink/text).
5. Dirty page tracking: 160-bit page dirty bitmask (or byte array) tracking pages modified by CPU writes.
6. Integration into `HardwareManager`: reading/writing words tagged as `DataType::Fixnum` with `CdrCode::Next`, Zone 31 transparent access (`0xF888_0000`–`0xF88A_7FFF`).
7. Write your detailed technical recommendations to `/home/pl/projects/ivory/.agents/explorer_m3_1/report.md` and handoff report to `handoff.md`.

## 2026-09-05T20:48:03Z
You are Milestone 3 Explorer 1 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/explorer_m3_1/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/survey_console_explorer/report.md`.
Investigate and design `crates/xl1200-emu/src/hw/framebuffer.rs`:
- Physical memory mapping: `0x0088_0000` to `0x008A_7FFF` (PMA), 40,960 32-bit words (163,840 bytes, exactly 160 256-word Ivory pages).
- Scanline geometry: 1280x1024 resolution, 40 32-bit words (160 bytes) per scanline.
- Pixel bit order: Bit 0 = leftmost pixel (x=0), Bit 31 = rightmost pixel (x=31).
- Display polarity: Black-on-White (0 = White, 1 = Black).
- Dirty page tracking: 160-bit page dirty bitmask.
- Word read/write tagged as DataType::Fixnum with CdrCode::Next.
Write your report to `/home/pl/projects/ivory/.agents/explorer_m3_1/report.md` and handoff to `/home/pl/projects/ivory/.agents/explorer_m3_1/handoff.md`.
When done, message your parent with your summary.

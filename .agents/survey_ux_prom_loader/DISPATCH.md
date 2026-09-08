# Task Assignment: Solstice Device PROM & Firmware Loader Investigation

You are `teamwork_preview_explorer` in `.agents/survey_ux_prom_loader`.

## Required Reading
- Path to authoritative user request: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (read this first!)
- `docs/DEVELOPER_GUIDE.md`
- `AGENTS.md`

## Mission
Investigate the authentic Sun-UX solstice device PROM and firmware loading requirements across `ivory-rom` and `xl1200-emu`:
1. Inspect `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` (18,464 words / 92,322 bytes, IFEP promE container).
2. Examine how `crates/ivory-rom` parses `Device-PROM` (MacIvory) vs what is needed to parse `solstice-device.prom`. Note header bytes, word count, 5-byte packing vs 4-byte/tag representation, and endianness.
3. Examine how `IFEP-Kernel` (`docs/reference/macivory/fep/IFEP-Kernel`, 49,019 words) should be mapped above the device PROM boundary (how is boundary handled in MacIvory at 17,120 words vs UX solstice at 18,464 words).
4. Review reset vector handling: how `0o777400100` executes into `solstice-device.prom`, and whether any byte-swapping or entry offset adjustments are needed.
5. Review `docs/reference/ux1200-hardware-memory-map.md` and `docs/memory-maps-and-io-spaces.md` for UX1200 VME memory mapping.

## Output
Write your detailed exploration report to:
`/home/pl/projects/ivory/.agents/survey_ux_prom_loader/prom_loader_report.md`
And write `handoff.md` summarizing your findings.
When done, send a message to orchestrator parent with the report path.

## 2026-09-08T11:03:56Z
Investigate solstice-device.prom format and loading requirements in ivory-rom and xl1200-emu, IFEP-Kernel mapping boundary, reset vector execution, and memory maps.
Write report to /home/pl/projects/ivory/.agents/survey_ux_prom_loader/prom_loader_report.md and handoff to handoff.md.
Report back to parent via send_message when done.


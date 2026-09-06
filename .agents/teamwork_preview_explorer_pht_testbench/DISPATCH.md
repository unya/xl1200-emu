## 2026-09-06T10:12:21Z

You are teamwork_preview_explorer_pht_testbench.
Working directory: /home/pl/projects/ivory/.agents/teamwork_preview_explorer_pht_testbench/
Read ORIGINAL_REQUEST.md at /home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md (specifically follow-up ## Follow-up — 2026-09-06T10:10:35Z).

Your mission is Technical Investigation for R2: Zone 2 to Physical RAM PHT Translation Testbench:
- Configures PHT base (0o1007) and mask (0o1010) registers in wired memory.
- Programs a PHT entry mapping virtual page VPN in Zone 2 (0x1000_0000 .. 0x17FF_FFFF) to physical RAM page PPN in 8MW physical memory.
- Writes test pattern via unmapped Zone 31 (0xF800_0000 | PMA) and reads back via virtual Zone 2 address.
- Writes test pattern via virtual Zone 2 and asserts bidirectional coherence in Zone 31 physical RAM.
- Verifies PhtError::PageNotResident fault handling when accessing unmapped Zone 2 pages.

Consult the codebase:
- crates/xl1200-emu/src/pht.rs
- crates/xl1200-emu/src/cpu.rs
- crates/xl1200-emu/src/bus.rs
- crates/xl1200-emu/tests/ (existing test architecture)
- docs/DEVELOPER_GUIDE.md

Deliverables:
1. Architectural analysis: How does `pht.rs` represent PHT entries, hashing, base, and mask? How are wired registers `0o1007` and `0o1010` accessed by the CPU or memory subsystem?
2. Address translation flow: How does `IvoryCpu` currently handle virtual addresses (Zone 2)? Is PHT translation already called in memory read/write or does it need to be hooked up?
3. Guest synthetic bring-up testbench design: How should the guest diagnostic program be structured in `crates/xl1200-emu/tests/pht_translation_testbench.rs`? Note the requirement: "Create a hardware bring-up synthetic diagnostic program (executed on the guest CPU)". Check AGENTS.md Rule 6 regarding permissible scope for synthetic instructions (isolated unit tests vs platform verification).
4. Save your comprehensive report to `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_pht_testbench/report.md` and complete your handoff in `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_pht_testbench/handoff.md`.
Communicate via send_message to orchestrator when done.

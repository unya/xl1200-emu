# Handoff Report: Milestone 3 Forensic Integrity Audit — Dual Physical Console & Serial UART Subsystems

**Agent**: `auditor_m3_1`  
**Role**: Forensic Auditor, Critic, Specialist  
**Milestone**: Milestone 3  
**Integrity Mode**: Development (per `ORIGINAL_REQUEST.md`, line 225)  
**Verdict**: **CLEAN**  
**Date**: 2026-09-05  

---

## 1. Observation

1. **Target Artifact Inspection**:
   - `crates/xl1200-emu/src/hw/framebuffer.rs` (263 lines): Implements `MerlinFramebuffer` with an authentic 163,840-byte memory array (`pub memory: [u8; FB_TOTAL_BYTES]`), big-endian 32-bit word read/write (`read_word`, `write_word_pma`), dual dirty tracking (`dirty_lines: [bool; 1024]` and `PageDirtyMask` 160-bit mask), `DisplayPolarity` (`BlackOnWhite` vs `WhiteOnBlack`), `render_rgba`, and Netpbm binary P4 `dump_pbm` (15-byte header + 163,840-byte raster = 163,855 bytes).
   - `crates/xl1200-emu/src/hw/console_slb.rs` (308 lines): Implements `ConsoleSlbQueue` backed by `VecDeque<u16>` with overrun detection and `meter_bad_bytes` counting; canonical 16-bit packet definitions in `slb_packet`; complete 88-key `symbolics_scan_code` matrix spanning contiguous integer range `0..=87` (`#o000`–`#o127`); and `HawleyMouseTracker` implementing both direct bit reversal (`reverse_3bits`) and authentic Genera `#o73516240` (`0x00EE_9CA0`) 24-bit rotation lookup (`reverse_3bits_rot`).
   - `crates/xl1200-emu/src/hw/uart_z8530.rs` (631 lines): Implements `Z8530Uart` dual-channel serial controller (`channel_a` at `0x00880200`/`0x00880201`, `channel_b` at `0x00880202`/`0x00880203`); internal register arrays `wr: [u8; 16]` and `rr: [u8; 16]`; WR0 command/pointer state machine; authentic baud time constant calculation ($\text{TC}=14$ for 9600 8N1 at 4.9152 MHz); and pluggable `SerialBackend` trait (`MemorySerialBackend`, `StdioSerialBackend`, `NullSerialBackend`).
   - `crates/xl1200-emu/src/hw/domino_8032.rs` (327 lines): Implements `Nxp1000SerialConsole` with chassis 2-position `DebugSwitchPosition` (`Normal` vs `Debug`); case-insensitive ASCII `Control-_` (`0x1F`) Symbolics escape sequence translator; sticky modifier toggles (`Control`, `Meta`, `Shift`); and `Domino8032Controller` managing calendar clock (7-tuple), interval timer, and `%domino-reset-register` at `0x0A00_0000`.
   - `crates/xl1200-emu/src/hw/mod.rs` (267 lines): Integrates peripheral controllers inside `HardwareManager` with interior mutability (`RefCell`), implementing discrete peripheral register precedence over video framebuffer memory in `0x0088_0000`..=`0x008A_7FFF` and hardware reset propagation.
   - `crates/xl1200-emu/src/bus.rs`: Integrates `HardwareManager` into `SystemBus`, routing Zone 31 (VMA=PMA) accesses transparently via `normalize_pma`.
   - `crates/xl1200-emu/tests/m3_console_integration_tests.rs` (603 lines): 22 automated integration tests verifying framebuffer, SLB, Z8530 UART, Domino 8032, and bus interconnect behaviors.

2. **Empirical Verification Commands & Execution Results**:
   - `nix develop --command cargo build --workspace`: Exit code 0, clean build.
   - `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`: Exit code 0, 22 passed, 0 failed.
   - `nix develop --command cargo test --workspace`: Exit code 0, 338+ passed across all crates, 0 failed.
   - `nix develop --command cargo clippy -p xl1200-emu`: Exit code 0, 0 linter warnings in Milestone 3 modules.

3. **Anti-Cheating & Prohibited Pattern Checks**:
   - Zero hardcoded test return values keyed on test names.
   - Zero synthetic guest instruction streams or mock command loops.
   - Zero pre-populated test artifacts or result files predating execution.
   - Zero facade/dummy implementations in Milestone 3 scope.

---

## 2. Logic Chain

1. **Authentic Data Structure & Mathematical Invariants**:
   - The video framebuffer allocates a genuine flat array of 163,840 bytes (`[u8; FB_TOTAL_BYTES]`), matching $1280 \times 1024 \text{ pixels} / 8 = 163,840\text{ bytes} = 40,960\text{ 32-bit words} = 160\text{ 256-word Ivory pages}$. All pixel operations manipulate individual bit offsets within this array; read and write operations serialize and deserialize 32-bit words in big-endian order matching hardware bus conventions.
   - The 88-key Symbolics keyboard scan code table was verified by set insertion to form a bijective mapping over the closed interval $[0, 87]$ without gaps or duplicate values.
   - Hawley mouse bit reversal was tested across all 8 possible 3-bit values ($0..=7$), proving that `reverse_3bits` and `reverse_3bits_rot` using Genera's `#o73516240` constant yield identical results and satisfy the involution property $f(f(x)) = x$.
   - Z8530 baud rate generator calculation strictly implements $\text{TC} = \lfloor \text{clock\_hz} / (2 \times \text{baud} \times \text{clock\_mode}) \rfloor - 2$, which evaluates to $\text{TC} = 14$ for Merlin defaults ($4.9152\text{ MHz}$, $9600\text{ baud}$, $\text{mode } 16$).

2. **Bus Precedence & Address Decoding**:
   - Multiple discrete motherboard peripherals (`SLB` at `0x00880020`, `UART` at `0x00880200`..=`0x00880203`, `IBUS` at `0x00880036`, `DMA` at `0x0088A0E8`) reside inside the physical address span of the video framebuffer (`0x0088_0000`..=`0x008A_7FFF`).
   - `HardwareManager` decodes discrete registers before falling through to the framebuffer check. Integration test `test_m3_bus_interconnect_peripheral_precedence_over_framebuffer` directly verifies that accessing these registers engages peripheral state machines rather than video memory.

3. **Integrity Mode Conformance**:
   - `ORIGINAL_REQUEST.md` (line 225) specifies `Integrity mode: development`. Under this mode, the core requirements are ensuring no fabricated outputs, no dummy facades, and genuine logic implementations.
   - The work product satisfies all development mode criteria and demonstrates genuine architectural fidelity.

---

## 3. Caveats

- **Stdio Serial Backend Stdin Non-Blocking Polling**: `StdioSerialBackend::read_byte` currently returns `None` for standard non-interactive test runs. When interactive terminal operation is hooked up in Milestone 4/5 CLI binaries, raw mode polling (via `crossterm` / `termios`) can be connected directly.
- **Host Window Presentation**: The video framebuffer provides contiguous RGBA rendering (`render_rgba`) and Netpbm P4 dumping (`dump_pbm`); presentation to a graphical host window (via `winit`/`pixels` or `miniquad`) is decoupled and scheduled for GUI integration.
- No other caveats.

---

## 4. Conclusion

**Verdict**: **CLEAN**

The Milestone 3 implementation of the Dual Physical Console & Serial UART Subsystems is genuine, architecturally authentic, free of prohibited cheating patterns, and fully verified by unit and integration test suites. The work product is approved for progression to Milestone 4.

---

## 5. Verification Method

To independently reproduce the forensic verification findings:

```bash
# 1. Compile the workspace
nix develop --command cargo build --workspace

# 2. Run Milestone 3 Integration Test Suite
nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests

# 3. Run Standalone Tier 1-4 Test Suites
nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests
nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests
nix develop --command cargo test -p xl1200-emu --test standalone_tier3_combinations_tests
nix develop --command cargo test -p xl1200-emu --test standalone_tier4_scenarios_tests

# 4. Run Entire Workspace Test Suite
nix develop --command cargo test --workspace

# 5. Check Linter Cleanliness
nix develop --command cargo clippy -p xl1200-emu
```

**Invalidation conditions**:
- Any test failure in `m3_console_integration_tests` or workspace test suites.
- Any out-of-bounds panics when accessing framebuffer addresses at or beyond `0x008A_7FFF`.
- Shadowing of discrete peripheral registers by video framebuffer memory.
- Discovery of hardcoded mock responses or synthetic guest code in Milestone 3 modules.

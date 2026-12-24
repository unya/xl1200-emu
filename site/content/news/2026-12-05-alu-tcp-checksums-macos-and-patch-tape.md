---
title: "Release v0.2: TCP/IP Checksum Fix (#13), Arithmetic Audit, Color/Audio/VMEbus, s7 Auto-Install & Dual-Node Networking"
date: 2026-12-05
commit: "e3c4a6209e1345d53ab776460cf6e58cf95ce8f4"
summary: "Tagged version 0.2 (0.2.0): fixed %%ALU-ENABLE-LOAD-CIN for Genera 8.3 IPv4/TCP checksums and macOS builds reported by Derrell Piper (ddp), completed a full C and Zen 4 ASM arithmetic audit, shipped sparse RAM expansion, VMEbus/VIC068 (ABI v5), Univision UDC-3400 color graphics, XL1200 console beeper audio, MIT XL1200-EMU IVPV + Distribution .TAPE builder, and verified an s7 Scheme Genera 8.3 auto-installer plus dual-node IPv4/TCP, Chaosnet (0x0804), and DECnet Phase IV (0x6003) networking over a Linux L2 bridge."
---

**Version `0.2` (`v0.2`) is tagged and ready for publication.** Together with the [2026-12-04 XL1200 hardware alignment, sparse expansion RAM, VMEbus/VIC068, Univision UDC-3400 color graphics, and console audio milestones](/news/2026-12-04-xl1200-hardware-alignment/), this release brings Genera 8.3 to full unattended installation and verified multi-protocol networking (IPv4/TCP, Chaosnet, and DECnet Phase IV).

Many thanks to **Derrell Piper (`ddp`)** for reporting [Issue #13](https://github.com/unya/xl1200-emu/issues/13) with a thorough root-cause analysis of Genera 8.3's IPv4/TCP checksum failure under Ivory Rev 4 (`%%ALU-ENABLE-LOAD-CIN`), a hot-reloadable fix, and concrete macOS build reports! That bug report prompted both an immediate fix for TCP/IP and macOS portability and a full audit of every arithmetic, ALU, loop, bignum, byte-field, and FPA instruction across the C core and x86-64 Zen 4 assembly loop.

### Ivory ALU `%%ALU-ENABLE-LOAD-CIN` & TCP/IP Checksums (Issue #13)

- **Primary-Source Verification**: Cross-checking `genera-original/sys.sct/sys/istack.lisp`, `debugger/itrap-dispatch.lisp`, `I-Machine Architecture Specification` (p. 75), and `Internals.pdf` (p. 1096) confirmed that Ivory has no hidden carry latch—carry-in lives directly in bit 10 (`function_bits<0>`) of `%REGISTER-ALU-AND-ROTATE-CONTROL` (`#o0013`) so stack-group switches and mid-checksum page faults preserve in-flight carries automatically.
- **Fix (`isa_arith.c`, `isa_sys.c`, `01-cpu-data-types-and-registers.md`)**: Adder-class (`function_class == 2`) operations with `enable_load_cin == 1` (bit 24) now latch raw 32-bit carry-out directly into `#o0013` bit 10 across `OP_ALU` and `OP_BLOCK_0..3_READ_{ALU,TEST}` strictly after trap checks succeed (keeping static `CIN = 1` loops intact when `enable_load_cin == 0`, with zero `IvoryCpu` ABI or `.data`/`.bss` changes). Genera 8.3's Rev 4 `TCP::BLOCK-CHECKSUM` (`#x01038000` → `%BLOCK-1-READ-ALU` → `%ALU sum 0`) now produces exact RFC 1071 IPv4 and TCP checksums.

### Full C & x86-64 Zen 4 ASM Arithmetic Audit

- **Zen 4 ASM & AVX-512 Fast-Path Verdict**: Auditing all 21 inlined arithmetic, predicate, byte-field, and branch handlers in `cpu_zen4_loop.S` and `cpu_zen4_avx512.c` (plus Win64/SysV ABI frames) confirmed zero critical or high fast-path-only discrepancies.
- **Unified Ivory ALU & Block-ALU Engine (`isa_arith.c`, `isa_sys.c`)**: Eliminated duplicated ALU logic by routing both `OP_ALU` and `OP_BLOCK_0..3_READ_{ALU,TEST}` through shared internal `ivory_alu_{eval_op,eval_condition,commit_side_effects}` helpers, fixing:
  - `OP_BLOCK_0..3_READ_ALU` swapped `OP1`/`OP2` operands (`OP1 = mem[BAR]`, `OP2 = stack[ea]`, preserving `stack[ea]` CDR code—fixing `%BLOCK-INCREMENT`), condition-exception trap vector (`#o4160..#o4163` passing `DTP_LOCATIVE(ea)` instead of `#o0000`), missing `DTP_FIXNUM` type checks on both operands, and ignored `output_condition` (bit 22).
  - ALU `BYTE`-class `DPB` wrapping mask `rotl32(UINT32_MAX >> (31 - s), r)` (fixing `general-fill-array` and `%ROTATE-LATCH`).
  - `%ALU-CONDITION-EQ` (`010`) requiring `res == 0 && op1.dtp == op2.dtp` (fixing `%BLOCK-SEARCH-DATA-TYPE`), adder-flag evaluation (`op2_invert ^ cout`) on conditions `000`/`001`/`004`/`005`, unified `014`/`015`/`023` (`trap_mode != 0`)/`025`/`026` (`zone_oldspace<0>`)/`030`, `:set-cdr-next` ordering before `RESULT-CDR-LOW` in `OP_BLOCK_n_READ_TEST`, and deferred `extension_reg` latch commits after trap checks.
- **Loops, Bignum-Step, `%P-DPB` & WTL3164 FPA (`isa_stack.c`, `cpu.c`, `fpa_w3x64.c`)**:
  - `OP_LOOP_DECREMENT_TOS` (`0175`) and `OP_LOOP_INCREMENT_TOS_LESS_THAN` (`0375`) now pass the **branch target (top of loop)** as `cpu->continuation` on instruction-exception traps (fixing float and bignum loops that previously exited after one iteration) and self-loop cleanly on `immed10 == 0`.
  - Added the `IVORY_REV4_USTATE_DIVIDE_OVERFLOW` (`0x07FB`) trap in `OP_DIVIDE_BIGNUM_STEP`, `DTP_FIXNUM` checks on `arg1` in `OP_P_DPB`/`OP_P_TAG_DPB`, and defined unsigned wrap / portable shift arithmetic in `OP_POINTER_DIFFERENCE` and `OP_ASH`.
  - Fixed quiet-NaN arithmetic and float-to-float conversion (`0440U`/`0450U`) in `fpa_w3x64.c` to raise `FPA_FLAG_NAN` without spurious `FPA_FLAG_INV` (fixing `(%CONVERT-SINGLE-TO-DOUBLE NaN)`), while confirming Weitek `WTL3167` after-rounding `SR2.UNF` behavior.
- **Lockstep Disassembler Signedness Sync (`ivory_disasm.c`, `tools/ivasm/`)**: Fixed inverted immediate signedness display for 10 opcodes (`OP_PUSH`, `OP_PUSH_ADDRESS_SP_RELATIVE`, `OP_UNARY_MINUS`, `OP_ADD`, `OP_SUB`, `OP_32_BIT_PLUS`, `OP_32_BIT_DIFFERENCE` → unsigned; `OP_ROT`, `OP_LSH`, `OP_LSHC_BIGNUM_STEP` → signed) in both C and `tools/ivasm/` simultaneously.

### macOS Build & Portability Fixes (Issue #13)

- **`emu/include/emu_os.h`**: Defined `_DARWIN_C_SOURCE 1` on `__APPLE__`, avoided missing `pthread_condattr_setclock`, switched `emu_cond_timedwait_us` to monotonic `pthread_cond_timedwait_relative_np`, and added `_NSGetExecutablePath` in `emu_exe_dir`.
- **`emu/src/eth_slirp.c` & `emu/Makefile`**: Added `<netinet/in.h>` + `#ifndef INADDR_LOOPBACK` fallback, detected Clang via `CC_IS_CLANG` so Clang / Apple Clang uses `-flto` without GCC-only `-ffat-lto-objects`, added Darwin-safe flags (`-D_DARWIN_C_SOURCE`, no `-ldl`, portable default on Intel Macs), and replaced the silent `libslirp` stub fallback with `pkg-config --exists slirp` plus a visible build notice when `libslirp` is absent.

### `XL1200-EMU` System, Genera Distribution `.TAPE` Builder & Documentation

- **Native `ivory-fep-convert` Upgrades (`fep_convert.c`)**: Added `--inject --text` / `--extract --text` using the exact 6-byte `si:*unix-translation-table*` mapping (preserving embedded LispM `0x1C`/`0x1D`/`0x18`/`0x19` bytes), `--create-dist-tape` emitting uncompressed Genera Release 7/8 `EMBEDDED-LENGTH-STREAM VERSION 1` `.TAPE` images (`CHARACTER`, `(LISP:UNSIGNED-BYTE 8)`, and `(LISP:UNSIGNED-BYTE 16)` with halfword `:LENGTH-IN-BYTES`), and `--wrap-simh-tap` (8192-byte SIMH `.tap` framing).
- **MIT `XL1200-EMU` ("XL1200 Emulator Support", `lisp/xl1200-emu/`)**: New in-repo Genera 8.3 system safely probing the Wave 1B `IVPV` VME card (`#x10000000`), enabling immediate paravirtual idle yield via `si:advise` `:after` on `process::idle-poll-wait-functions` (plus `:warm` re-probe), and adding `Show Emulator Status` / `Set Emulator Idle Yield` Command Processor commands.
- **4-System Distribution Tape Builder (`scripts/build-xl1200-patch-tape.sh`)**: Packages `XL1200-EMU`, curated `XL1200-PATCHES` (with staging-time `SCT:BEGIN-PATCH-SECTION` wrapping of `y2k-parser.lisp`), `XL1200-XLIB-PATCHES`, and opt-in `XL1200-BIG-LMFS-PATCH` (or standalone MIT `--emu-only`), outputting `PATCHES.TAPE`, optional SIMH `.tap`, standalone `FEP8:` disk or `--inject-disk`, zero-prompt `INSTPTCH.LISP`, and a `Distribute Systems` binary re-export helper.
- **New Architecture Docs**: Published [FrameThrower Execution Pipelines, Command Queues & Microcode](/docs/framethrower-architecture-and-pipelines/) and the optional hypothetical [Multithreaded Peripherals & Asynchronous Host I/O Plan](/docs/multithreaded-io-plan/).

### s7 Scheme Genera 8.3 Auto-Installer & Dual-Node Bridge Networking (IPv4/TCP, Chaosnet & DECnet Phase IV)

- **In-Process `s7` Serial Expect & Ethernet Idle-Yield Hardening (`serial_host.c`, `emu_script.c`, `eth_82586.c`, `eth_tap_linux.c`, `main.c`)**: Added `SERIAL_MODE_SCRIPT` (`--serial-b script`) with 16 KiB lock-free TX/RX rings plus `emu/serial-read`, `emu/serial-write`, `emu/wait-serial-text`, `emu/chord`, `emu/attach-{cdrom,disk}`, and `--mac` CLI alias. Fixed `IVPV`/hardware idle-yield to wake immediately on TAP `POLLIN` (capping sleep to 1 ms when Ethernet is attached, bringing host↔guest ping to ~1.3–1.5 ms), zero-padded short `<60 B` host TAP frames, and bounds-checked i82586 `CMD_MC_SETUP`.
- **Parameterized `s7` Auto-Installer (`scripts/genera-autoinstall.scm`, `scripts/run-genera-autoinstall.sh`)**: Drives a blank FEPFS disk through FEP/LMFS setup, `XL1200-EMU` + `XL1200-PATCHES` (`y2k-fix`, `comm-chip-hung-fix`, etc.), Symbolics DECnet `DNA 434.0` from `layered_products01.iso`, and unattended standalone-site + multi-node Namespace setup (`Local.boot` + `standalone-objects.text`), synchronizing deterministically over DUSCC Ch.B serial streams and saving cold-bootable worlds that boot straight into real 2026 RTC without `--rtc-y2k-shift`.
- **Live Dual-Node Bridge Verification (`scripts/xl1200-net-bridge.sh`)**: Connected two simultaneous Genera 8.3 XL1200 instances (`XL-A` `10.12.0.10` / Chaos `401` / DNA `1.10` / `AA-00-04-00-0A-04` on `tap-xl0` and `XL-B` `10.12.0.11` / Chaos `402` / DNA `1.11` / `AA-00-04-00-0B-04` on `tap-xl1`) to isolated Linux L2 bridge `br-xl1200` (`10.12.0.1/24`), verifying all three protocols live in `tshark` (`143` frames):
  - **IPv4 / ICMP / TCP (`0x0800`/`0x0806`)**: `69/69` IPv4 and `27/27` TCP checksums **GOOD** (`0` bad), host↔guest ping (~1.3–1.5 ms), bidirectional guest↔guest ICMP, FTP port 21, and custom Lisp TCP socket (`tcp:tcp-listen` / `tcp:open-tcp-stream`).
  - **Chaosnet (`0x0804`)**: `28` bidirectional frames (`chaos:hostat` `lost 0 crc 0`, `TIME`, `UPTIME`, and `:SHOW-USERS`).
  - **DECnet Phase IV (`0x6003`)**: `31` live `dec_dna` frames—periodic Endnode Hellos to multicast `AB:00:00:03:00:00` plus full bidirectional unicast NSP sessions (`connect` → `link control` → `data` → `ACK` → `disconnect`, `0` bad RL data packets).

### Verification

- **Linux GCC (`SDL_AUDIODRIVER=dummy make -C emu clean all test test-e2e`)**: `19/19` unit suites passed (`test_fep_convert` `13/13`, RFC 1071 IPv4/TCP checksum & unified ALU/loop/FPA regressions across `step`, `portable`, `avx512_c`, and `avx512`), `6/6` puppet E2E checks passed, and `5/5` live `fep330/rom.dump` s7 E2E checks passed.
- **Windows MinGW-w64 + Wine (`TARGET_OS=windows all test-win`)**: `19/19` Wine suites passed (`0` skipped).
- **Linux Clang 22.1.8**: Full `-flto -Wall -Wextra -Werror` build + `test_isa_ops` + `test_cpu_core` passed cleanly.
- **`tools/ivasm/` & `prom/`**: `25/25` unit tests across SBCL, ECL, and CLISP, `34/34` CLI tests, `304/304` C↔CL golden checks, `34/34` real-media checks, `1,354/1,354` Genera `.IBIN`/`.SYNC` corpus round-trips (`0` diffs), and clean `prom/` rebuild.
- **ELF/ABI Hygiene**: `0` writable `.data`/`.bss` bytes across `emu/build/obj/core/*.o`; `libivory_core.so` exports only `ivory_core_get_api` and links only `libc`/`libm`.

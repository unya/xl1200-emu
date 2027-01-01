# Engineering Roadmap (Completed)

All planned architectural milestones for the Symbolics Ivory XL1200 emulator have been **completed**.

- **Live Core ABI & VMEbus A32 Address Registry**: moved to [`docs/DEVELOPER_GUIDE.md`](DEVELOPER_GUIDE.md#10-core-abi--vmebus-a32-address-registry).
- **Live Component Docs**: [`docs/emulator/`](emulator/README.md) and [`docs/hardware-reference/`](hardware-reference/README.md).
- **Archived Historical Plans**: [`docs/archive/plans/`](archive/plans/) (Hugo aliases preserve all prior `/docs/<stem>/` and `/docs/plans/<stem>/` URLs).

## Completed Milestones

| Plan | Status | Summary |
| :--- | :---: | :--- |
| [`cpu-acceleration-plan.md`](archive/plans/cpu-acceleration-plan.md) | `[DONE]` | Multi-tier execution, `512×4` `IvoryDcache`, split I/D map cache, strict-W^X x86-64 JIT, ARM64 ASM. |
| [`avx512.md`](avx512.md) | `[DONE]` | Empirical Zen 4 AVX-512 postmortem (superseded by x86-64-v3 + `JIT_X64`). |
| [`gui-scripting-windows-plan.md`](archive/plans/gui-scripting-windows-plan.md) | `[DONE]` | SDL3 + `microui` workbench (with tabbed display docking and `Net & Serial` tab), `s7` Scheme runtime, 7-channel serial host (`dev:`/`pty:`/TCP/HDLC), Windows MinGW-w64 + Wine CI. |
| [`debugger-profiler-plan.md`](archive/plans/debugger-profiler-plan.md) | `[DONE]` | Disassembler, read-only Genera symbol/stack/trap walker, `sample-sym`, bug reports, live IPC (with `s7` eval), and multi-instance MCP server ([`MCP_SERVER.md`](MCP_SERVER.md)). |
| [`assembler-disassembler-plan.md`](archive/plans/assembler-disassembler-plan.md) | `[DONE]` | Multi-arch ANSI CL assembler/disassembler (`tools/ivasm/`: Ivory Rev 4, OpenGenera VLM / Alpha AXP / `.vbin` / `.vlod`, FrameThrower ASQ/FPU/AVP). |
| [`custom-boot-prom-plan.md`](archive/plans/custom-boot-prom-plan.md) | `[DONE]` | Clean-room XL1200 Boot PROM v1.2 (`prom/`), `.flod` SDK, diagnostic PROM (`prom/diag/`). |
| [`memory-expansion-plan.md`](archive/plans/memory-expansion-plan.md) | `[DONE]` | Sparse RAM expansion up to 776 MW (`Mem0..2`), `.snap` v2 `EBNK`. |
| [`vme-bus-plan.md`](archive/plans/vme-bus-plan.md) | `[DONE]` | Shared Merlin-II VMEbus & Cypress VIC068 bridge (`vme_bus.c`). |
| [`audio-plan.md`](archive/plans/audio-plan.md) | `[DONE]` | Authentic XL1200 console beeper via SDL3 + `.wav` recording sidecar. |
| [`genera-pv.md`](genera-pv.md) | `[DONE]` | `IVPV` paravirtualization + decoupled `IVFB` multi-head linear color + `lisp/xl1200-emu/`. |
| [`color-graphics-plan.md`](archive/plans/color-graphics-plan.md) | `[DONE]` | Univision UDC-3400 & Symbolics FrameThrower VME color hardware. |
| [`framethrower-lle-design.md`](designs/framethrower-lle-design.md) | `[DONE]` | 56-bit ASQ LLE, optional TI `TMS34082` FPU, 3 AVP boards & live capture. |
| [`genera-autoinstall-plan.md`](archive/plans/genera-autoinstall-plan.md) | `[DONE]` | Unattended `s7` Genera 8.3 + layered-products auto-installer. |
| [`networking-chaosnet-plan.md`](archive/plans/networking-chaosnet-plan.md) | `[DONE]` | Intel 82586 Ethernet (`libslirp`, TAP, PCAP, `CHUDP`, `eth_mux`) + `tools/gns/`. |
| [`platforms-and-ci-plan.md`](archive/plans/platforms-and-ci-plan.md) | `[DONE]` | Linux/Windows/macOS builds, ARM64 ASM, release CI. *(Pre-v3 amd64 JIT sub-tiers and Intel macOS Mach-O ASM deferred as non-scheduled future work.)* |

# Symbolics XL1200 / Ivory Hardware Emulator & Reverse Engineering

This repository contains the ongoing reverse engineering effort and hardware-level emulator for **Symbolics Lisp Machines** (specifically the **Symbolics XL1200** workstation powered by the Ivory VLSI Lisp processor).

The primary goal is to run **unmodified** Symbolics XL1200 system software by emulating the machine at the hardware level, starting from the physical Front End Processor (FEP) boot ROMs.
 
---
 
## Documentation & Developer Guide

Before working on the codebase, please consult the comprehensive master reference:
- **[Architecture & Developer Master Guide (`docs/DEVELOPER_GUIDE.md`)](file:///home/pl/projects/ivory/docs/DEVELOPER_GUIDE.md)**: Authoritative documentation of 40-bit word structures, 5-byte physical EPROM packing, instruction decoding invariants (fullwords vs packed halfwords, `CdrCode::Jump`), virtual Boot ROM addressing, life-support channels (`embCommunicationArea`), and CLI tooling.
- **[Architecture Hub (`docs/architecture.md`)](file:///home/pl/projects/ivory/docs/architecture.md)**: Index of all subsystem specifications (registers, paging, stacks, traps, and ROM analysis).
 
---

## Repository Structure

```text
.
├── Cargo.toml               # Cargo workspace configuration
├── flake.nix                # Nix devShell providing Rust toolchain & analysis tools
├── .envrc                   # direnv integration
├── docs/                    # Architecture & reverse-engineering notes
│   ├── architecture.md      # Ivory processor & XL1200 hardware architecture
│   └── boot-rom.md          # FEP Boot ROM layout and address mapping
├── crates/
│   ├── ivory-core/          # 40-bit tagged words, CDR codes, DTP tags, PC, instructions
│   ├── ivory-rom/           # Motorola S-Record parser & boot ROM loader
│   ├── ivory-disasm/        # Disassembly library and CLI for Ivory instructions
│   └── xl1200-emu/          # System bus, FEP, and Ivory CPU hardware emulator
├── ivory-fep-roms/          # Recovered physical boot ROM dumps (FEP 3.20 & 3.30)
│   ├── fep320/              # FEP 3.20 ROMs (115988-B, 115989-B)
│   └── fep330/              # FEP 3.30 ROMs (115988-E, 115989-E, rom.dump)
├── I_Machine/               # Recovered architecture & microinstruction PDF documentation
├── ivory.hexpat             # ImHex pattern for Ivory memory dumps
├── ivory.pk                 # GNU Poke pickle for Ivory 40-bit words
├── genera-original/         # Canonical Genera 8.3 distribution (sys.sct, worlds, ifep, sun-ux-support)
└── macivory/                # MacIvory Virginal 9GB disk image (MacIvory_Virginal_9GB.img)
```

---

## Hardware Specifications & Boot Sequence

- **Word Size**: 40 bits (2-bit CDR code, 6-bit DTP tag, 32-bit data payload).
- **Boot ROM Mapping**: Octal `777400000` - `777577777` (65,536 words / 128 KiB).
- **Reset Vector**: Octal `777400100` (Even phase). Upon cold reset/power-on, the Ivory CPU fetches instructions starting from this vector.

---

## Getting Started

### Development Environment (Nix)

Enter the development shell with all tools pre-configured:
```bash
nix develop
# or with direnv: direnv allow
```

### Building the Project

```bash
cargo build --workspace
```

### Disassembling Boot ROMs

Disassemble instructions starting at the boot vector (`0o777400100`):
```bash
cargo run --bin ivory-disasm -- --rom ivory-fep-roms/fep330/rom.dump -a 0o777400100 -n 32
```

### Running the Emulator

Initialize the XL1200 bus, load the boot ROM, trigger hardware reset, and step execution:
```bash
cargo run --bin xl1200-emu -- --rom ivory-fep-roms/fep330/rom.dump -s 16
```

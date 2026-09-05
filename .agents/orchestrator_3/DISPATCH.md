## 2026-09-05T20:00:15Z

You are the Project Orchestrator for the Symbolics Ivory XL1200 project.

Your assigned working directory is:
`/home/pl/projects/ivory/.agents/orchestrator_3/`

Your authoritative task requirements are recorded in:
`/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
(under section `## Follow-up — 2026-09-05T19:59:42Z`).

### Task Summary
Implement standalone XL1200 / NXP1000 hardware platform emulation in `xl1200-emu`, executing authentic FEP 3.30 boot PROMs (`ivory-fep-roms/fep330/rom.dump`), booting from a synthetic or authentic FEP filesystem disk image containing `IFEP-Kernel`, implementing either SCSI or ESDI storage as determined by ROM routine analysis while stubbing the other, and providing dual support for the physical B/W video framebuffer and serial UART console.

### Key Requirements
1. **FEP Filesystem Disk Image Tooling & Image Generation**: Create tooling within the workspace to format and generate virtual disk images containing a valid FEP filesystem with `IFEP-Kernel` (from `docs/reference/macivory/fep/IFEP-Kernel` or extracted boot files) so the FEP PROM bootloader can locate and load the kernel file.
2. **Storage Subsystem Emulation (SCSI vs ESDI)**: Analyze the FEP 3.30 ROM probing routines to identify whether SCSI (WD33C93) or ESDI (Merlin) is simpler or probed first. Implement full read-path emulation for that primary controller sufficient to serve FEP filesystem disk read requests, and provide a clean register stub for the secondary controller.
3. **Dual Physical Console & Serial UART Emulation**: Implement both the physical B/W bitmapped video console (framebuffer memory, raster timing/registers, and keyboard event routing) and the serial UART controller (supporting headless NXP1000-style FEP console interaction over standard serial I/O or terminal streams).
4. **Authentic Reset & Boot Execution Fidelity**: Run the emulator starting from reset vector `0o777400100` (Even phase) with authentic FEP 3.30 ROM binaries without synthetic guest instruction injections. The CPU must execute authentic ROM startup routines, configure hardware registers, probe disk storage, load `IFEP-Kernel`, and output diagnostic/prompt text through the console and serial UART.

### Acceptance Criteria
- `cargo build --workspace` compiles cleanly without warnings or errors.
- `cargo test` passes across all workspace crates.
- Tooling exists producing virtual disk images with valid FEP partition map, volume header, and directory entries referencing `IFEP-Kernel`.
- Verification test confirms partition layout, block checksums, and file stream readability.
- `xl1200-emu` execution with FEP 3.30 ROM and generated disk image advances through cold boot sequence past `0o777400100` for at least 50,000 genuine CPU cycles without encountering an illegal instruction, bus lockup, or `%halt`.
- Emulator demonstrates active storage controller register reads/writes and transfers blocks from virtual disk into guest memory.
- Boot diagnostic output or prompt characters are actively emitted to serial UART stream and/or rendered into B/W video framebuffer.

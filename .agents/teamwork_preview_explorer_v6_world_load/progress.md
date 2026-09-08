# Progress — Explorer v6 (World Load)

Last visited: 2026-09-08T15:17:40Z
Status: In progress

- [x] Initialized DISPATCH.md and BRIEFING.md
- [x] 1. Examine `crates/xl1200-emu/src/life_support/` channels (ColdLoad, Disk, HostFile, SCSI)
  - Documented base addresses, channel types (Disk=1, Console=2, Network=3, Command=4, SCSI=5, ColdLoad=6, HostFile=7), EmbQueue circular FIFO structure, command block formats, and polling dispatch.
- [x] 2. Examine `macivory/MacIvory_Virginal_9GB.img` partitions/filesystems and CLI attachment
  - Discovered 8.5 GB Apple Partition Map layout with 4 HFS partitions (Mac-OS-8, FEP0, FEP1, FEP2).
  - Reverse engineered MacIvory contiguous invisible 'IVRY' files (`MacIvory FEP0` at image offset `0x87d4bb00`).
  - Decoded 27-entry FEP Directory at DPN 65 (`0x87d60000`) containing `I328-LOADERS.FLOD` (DPN 860), `Genera-8-3.ilod` (DPN 1000921), `Genera-8-3-Y2K-fixed.ilod` (DPN 1045324), `Hello.boot` (DPN 1126658), and `Boot.boot` (DPN 1126656).
- [x] 3. Examine FEP command loop progression from prompt (`FEP> `) to autoboot
  - Traced FEP startup banner, prompt emission to ColdLoad display queue, and autoboot triggers.
- [x] 4. Review Sun-UX `autoboot.c` scripting/driving of FEP boot commands
  - Examined `manage_autoboot_input` in `autoboot.c` and host event loop in `genera.c`.
  - Documented keystroke injection pacing gated on `RunningFEPStatus && !fep_busy && !fep_error`.
- [x] 5. Trace how FEP reads FEP files/overlays (`.flod`) or world images (`.vlmf`, `.ilod`)
  - Ground truth: FEP uses `DiskChannel` (Channel Type 1) via `PMACIVORY-PSEUDO-DISK` for all `FEP0:>` file accesses.
  - `HostFileChannel` (Type 7) is only for `HOST:` filesystem access; `SCSIChannel` (Type 5) is only for raw SCSI bus devices.
- [x] 6. Identify wiring, configuration, or fixes in `xl1200-emu` for disk requests and world loading
  - Identified critical bugs and missing capabilities in `disk.rs`: 1024-byte vs 1280-byte page sizing error, 0-offset vs `0x87d4bb00` partition offset, multi-DAP scatter-gather, and missing `DiskSignal` in `status_queue`.
- [ ] 7. Synthesize findings into `analysis.md` and `handoff.md`

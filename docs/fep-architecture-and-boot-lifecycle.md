# Ivory Front End Processor (FEP) Architecture & Boot Lifecycle

## 1. Architectural Philosophy of the Ivory FEP

Unlike the older Symbolics 3600 architecture (which used an auxiliary Motorola 68000 Front End Processor board to control the CPU), on the **Ivory architecture**, the Front End Processor is **executed natively by the Ivory processor itself**.

When an Ivory machine powers on or resets, the Ivory CPU runs in **FEP Mode** (`TRAP-MODE-FEP` in the Control Register), executing 40-bit Ivory tagged instructions directly out of physical Boot PROMs mapped into the Zone 31 (`VMA=PMA`) window. The FEP provides:
- Low-level hardware diagnostic self-tests.
- Device probing (SCSI, ESDI, Ethernet, serial UART, video framebuffer).
- The FEP Filesystem driver (`FEPF` blocks, directory extents).
- Dynamic command overlay execution (`.flod` modules).
- Virtual memory initialization (Page Hash Table, map cache, wired memory zones).
- World image loading (`.ilod` files) and handoff to the Genera Lisp Operating System.

```
+-----------------------------------------------------------------------------+
|                      Ivory Hardware Power-On / Reset                        |
+-----------------------------------------------------------------------------+
                                      |
                                      v
+-----------------------------------------------------------------------------+
| Phase 1: Boot ROM Reset & Diagnostic Self-Test                              |
| - PC = 0o777400100 -> Jump to unswapped entry 0o777425542                    |
| - Stack cache init (SP=0o20240), memory control, hardware model probing      |
| - Diagnostic return (Cycle 151) -> Primary boot dispatch                    |
+-----------------------------------------------------------------------------+
                                      |
                                      v
+-----------------------------------------------------------------------------+
| Phase 2: Disk Controller Probing & FEP Label Lookup                         |
| - Probes WD33C93 SCSI or Merlin ESDI disk controllers                       |
| - Reads Disk Sector 0 ("LABL") -> Extracts `labl-fep-dpn` (kernel DPN)     |
+-----------------------------------------------------------------------------+
                                      |
                                      v
+-----------------------------------------------------------------------------+
| Phase 3: Loading `kernel.fep` into Zone 31 RAM                              |
| - Reads 1,280-byte sectors from `labl-fep-dpn`                              |
| - Unpacks 20-byte chunks (4 tags + 4 data words) into 40-bit memory         |
| - Transfers control to FEP Kernel entry (0o777550473 / KERNEL_RAM_BASE)     |
+-----------------------------------------------------------------------------+
                                      |
                                      v
+-----------------------------------------------------------------------------+
| Phase 4: Resident FEP Command Loop & Dynamic Overlays                       |
| - Starts interactive console (UART, Symbolics keyboard, or Mac RPC)        |
| - Dynamically loads `.flod` overlays into shared window 0xF800_1100         |
| - Verifies 64-bit Kernel Build Compatibility UID                            |
+-----------------------------------------------------------------------------+
                                      |
                                      v
+-----------------------------------------------------------------------------+
| Phase 5: World Loading & Genera Launch                                      |
| - `Load World <world.ilod>` via `loaders.flod`                              |
| - Allocates pages across Zones 1..30 via Page Hash Table (PHT)              |
| - `Start` via `lisp.flod`: Reverts trap mode to `TRAP-MODE-EMULATOR`        |
| - Genera 8.3 executes native Lisp processes                                 |
+-----------------------------------------------------------------------------+
```

---

## 2. Phase 1: Boot ROM Reset & Diagnostic Self-Test

### 2.1 Reset Vector & Address Bus Decoding
- The Ivory reset vector is fixed in silicon at **`0o777400100`** (Even phase).
- On standalone Merlin, Domino, and Zora boards, Boot PROMs `115988` (low 64K) and `115989` (high 64K) are mapped to `0o777400000`..`0o777577777` in the unmapped **Zone 31 VMA=PMA window** (`0xF800_0000`..`0xFFFF_FFFF`).
- The 16-bit hardware data bus swaps the lower 16 bits of EPROM payloads:
  `0x00f8622b` $\Longleftrightarrow$ `0x00f82b62` (Word offset `0x2b62` = `0o777425542`).
- Sequential execution branches immediately to the diagnostic routine entry at `0o777425542`.

### 2.2 Hardware Initialization
1. **Control Register (`%REGISTER-CONTROL-REGISTER`)**:
   Sets trap mode to `TRAP-MODE-FEP` (Mode 3), disabling virtual memory faults and user traps.
2. **Stack Cache Setup**:
   Writes `%REGISTER-STACK-CACHE-LOWER-BOUND` = `0o20000`. Sets initial `SP`, `FP`, and `LP` to `0o20240`.
3. **Platform Identification**:
   Reads ROM word `0o777400040` (or `0o777400060`) to determine machine type:
   - `:|XL400|`, `:|XL1200|`, `:|UX400S|`, `:|UX1200S|`, `:|MB400|`, or `:|NXP1000|`.
4. **Memory Sizing**:
   Tests RAM presence starting at PMA 0 up to 8 MegaWords (standard physical RAM limit) or 64/128 MW expansion.

---

## 3. Phase 2: Disk Boot & FEP Label Lookup

1. **Controller Probing**:
   The ROM probes for the **WD33C93 SCSI controller** by reading SASR (SCSI Auxiliary Status Register) at physical address `0o0042000010` (`0x0088_0008`). If absent, it checks the Merlin ESDI controller.
2. **Reading the Disk Label**:
   The FEP issues a SCSI `READ (6)` command for Logical Block 0 (Sector 0, 1,280 bytes).
3. **Validating Disk Magic**:
   Sector 0 must start with the authentic ASCII magic bytes `b"LABL"`.
4. **Extracting the Kernel Disk Page Number (DPN)**:
   The FEP label structure contains:
   - `labl-fep-dpn` (Bytes 508..511): Physical disk sector where `kernel.fep` begins.
   - `labl-backup-fep-dpn`: Fallback kernel if primary kernel loading fails.

---

## 4. Phase 3: Loading `kernel.fep` into Zone 31 RAM

1. **Sector-by-Sector Transfer**:
   The bootloader reads `kernel.fep` starting from `labl-fep-dpn` using SCSI DMA into physical buffer memory.
2. **20-Byte Chunk Decoding**:
   Each 1,280-byte sector contains 64 chunks of 20 bytes. For each chunk, 4 tag/CDR bytes are unpacked and combined with 4 32-bit little-endian data words to form 4 authentic 40-bit Ivory words (256 words per page).
3. **Mapping into Zone 31 RAM**:
   The kernel words are loaded into contiguous RAM starting above the ROM boundary (`KERNEL_RAM_BASE` = `0o777441340`).
4. **Handoff to Kernel**:
   The ROM executes a jump call to the resident FEP cold boot entry point at **`0o777550473`** (`0xF800_D13B`).

---

## 5. Phase 4: FEP Command Loop & Dynamic Overlays

### 5.1 Interactive Console Stream
The resident FEP initializes the cold-load console stream:
- **Merlin / Domino**: Serial UART (Z8530 Channel A/B) or Symbolics keyboard shift register (`0o0042000000`).
- **MacIvory / UX**: Shared memory ring buffers (`fep_to_host_queue` and `host_to_fep_queue`) in `EMB-COMMUNICATION-AREA`.

### 5.2 Dynamic Overlay Architecture (`.flod`)
To minimize resident memory overhead, the FEP splits its command suite into dynamic overlays:
- All overlays dynamically map to the same shared memory buffer at **`0xF800_1100`** (`0o37000010400`).
- When a user types a command (e.g. `Load World` or `Disk Format`), the FEP opens the corresponding `.flod` file (`loaders.flod`, `disk.flod`, `debug.flod`).
- **Kernel Build UID Verification**:
  Before loading the payload, the FEP verifies that the 64-bit UID in bytes 16..24 of the `.flod` header (`5c3931aef3e75a93`) matches the running kernel's build signature.
- **Section Loading**:
  The FEP loads the section words into `0xF800_1100`, verifies the section trailer checksum, and executes the command entry address extracted from the FLOD command directory.

---

## 6. Phase 5: Genera World Booting & Handoff

1. **Paging File Declaration**:
   `loaders.flod` registers paging partitions on disk via `Declare Paging Files`.
2. **World Image Reading (`.ilod`)**:
   `Load World` reads the Genera world image:
   - Reads the world header and storage category descriptors.
   - Paginates 256-word data pages into physical RAM.
   - Populates Page Hash Table entries (`PHT0`/`PHT1`) in Zone 0, establishing virtual-to-physical address translations for Zones 1..30.
3. **Stack & Process Frame Initialization**:
   Sets `%REGISTER-STACK-CACHE-LOWER-BOUND` and wires the initial Lisp control stack.
4. **Entering Genera 8.3**:
   `Start` executes:
   - Sets the Control Register trap mode to **`TRAP-MODE-EMULATOR`** (Mode 0).
   - Enables hardware address translation and preempt interrupts.
   - Jumps to the Genera initial process entry point, launching the full Symbolics Genera 8.3 environment.

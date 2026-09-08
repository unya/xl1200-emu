# Analysis: Life-Support Channels, Disk Image Subsystem, and Autoboot World Loading

**Investigator**: Explorer 3 (`teamwork_preview_explorer_v6_world_load`)  
**Date**: 2026-09-08  
**Scope**: `xl1200-emu` life-support channels, `macivory/MacIvory_Virginal_9GB.img` structure, Sun-UX `autoboot.c`, and the complete execution path to Genera world loading.

---

## Executive Summary

1. **Life-Support Channel Architecture**: `crates/xl1200-emu/src/life_support/` defines 7 distinct virtual channels linked in shared memory (`embCommunicationArea` at `0o001011000`). In coprocessor mode (both MacIvory and UX1200), the Front End Processor (FEP) communicates with the host life-support driver over circular FIFO ring buffers (`EmbQueue`).
2. **Disk Image Geometry & Partitioning**: `macivory/MacIvory_Virginal_9GB.img` (8.48 GiB, 9,105,018,880 bytes) is formatted with an **Apple Partition Map (APM)** containing 4 HFS partitions (`Mac-OS-8`, `FEP0`, `FEP1`, `FEP2`). In MacIvory, Symbolics disk partitions are not raw disk slices; they are contiguous invisible files of Mac type `'IVRY'` and creator `'IVRY'`.
3. **FEP Filesystem Discovery**: Inside partition 6 (`untitled 2.hfs`, volume `FEP0`), the file `MacIvory FEP0` contains an authentic Symbolics FEP Filesystem with 1280-byte pages (DPNs) starting at image byte offset **`0x87d4bb00`** (byte 2,278,865,664). The 27-entry FEP Directory (`FEPD`) is at DPN 65 (`0x87d60000`) and contains:
   - FEP kernel and overlays: `I328-KERNEL.FEP` (DPN 453), `I328-LOADERS.FLOD` (DPN 860), `I328-DEBUG.FLOD` (DPN 302), `I328-DISK.FLOD` (DPN 386).
   - Genera 8.3 world images: `Genera-8-3.ilod` (DPN 1000921, 44,403 pages), `Genera-8-3-Y2K-fixed.ilod` (DPN 1045324, 2,073 pages).
   - Boot scripts: `Boot.boot` (DPN 1126656), `Hello.boot` (DPN 1126658, containing `Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1` and `Start`), and `Local.boot` (DPN 1126660, containing `Hello I328` and `Hello Local`).
4. **Channel Ground Truth for FEP/World Loading**: The FEP operating system executes file and world loads exclusively over **`DiskChannel` (`EmbDiskChannel`, Channel Type 1)** via its driver `PMACIVORY-PSEUDO-DISK-CONTROLLER` / `PMACIVORY-PSEUDO-DISK`. It does **not** use `HostFileChannel` (Type 7, reserved for the `HOST:` device) or `SCSIChannel` (Type 5, reserved for external physical SCSI peripherals).
5. **Critical Bugs in `xl1200-emu` Storage**:
   - **1024 vs 1280 byte page size mismatch**: `crates/xl1200-emu/src/life_support/disk.rs` computes offsets using `page * 256 * 4 = page * 1024`, but authentic Ivory disk pages are **1280 bytes** (`PageSize = 1280`). Every read beyond page 0 is misaligned.
   - **Zero-offset assumption**: `disk.rs` reads from byte 0 of the disk image, which on `MacIvory_Virginal_9GB.img` hits the Apple Driver Descriptor Block (`'ER'`) and partition map instead of the `FEP0` partition at `0x87d4bb00`.
   - **Missing status signal**: `disk.rs` does not assert `DiskSignal` in `host_to_guest_signals` upon command completion.
   - **Single-DAP limitation**: `disk.rs` assumes 1 buffer pair (`n_addresses == 1`), failing scatter-gather disk transfers.

---

## 1. Life-Support Channel Architecture in `xl1200-emu`

### 1.1 Master Communication Area & Channel Table
The life-support subsystem resides in shared physical memory at `0o001011000` (`EMB_COMM_AREA_ADDRESS`). The channel table linked list is rooted at `EmbCommArea.channel_table` (Slot 21) and threads through each channel header via the `next` pointer at offset 2 of each channel block:

$$\text{CommArea.channel\_table} \longrightarrow \text{ColdLoad} \longrightarrow \text{Console} \longrightarrow \text{Disk} \longrightarrow \text{HostFile} \longrightarrow \text{Network} \longrightarrow \text{SCSI} \longrightarrow \text{Command} \longrightarrow \text{NULL}$$

| Channel | Type Code | Base Address | Modifiers / Queues | Signals |
|---|:---:|:---:|---|---|
| **`ColdLoadChannel`** | `6` (`EmbColdLoadChannelType`) | `0o001012000` | `display_output_queue` (50 words)<br/>`keyboard_input_queue` (100 words) | Bit 0: `ColdLoadInputSignal`<br/>Bit 1: `ColdLoadOutputSignal` |
| **`ConsoleChannel`** | `2` (`EmbConsoleChannelType`) | `0o001013000` | `output_request_queue`, `output_reply_queue`<br/>`input_request_queue`, `input_reply_queue` | Bit 2: `ConsoleInputSignal`<br/>Bit 3: `ConsoleOutputSignal` |
| **`DiskChannel`** | `1` (`EmbDiskChannelType`) | `0o001014000` | `command_queue` (32 entries)<br/>`status_queue` (32 entries) | Bit 4: `DiskSignal` |
| **`HostFileChannel`** | `7` (`EmbHostFileChannelType`) | `0o001016000` | `command_queue` (32 entries)<br/>`reply_queue` (32 entries) | Bit 5: `HostFileSignal` |
| **`NetworkChannel`** | `3` (`EmbNetworkChannelType`) | `0o001020000` | `xmit_guest_to_host`, `xmit_host_to_guest`<br/>`recv_guest_to_host`, `recv_host_to_guest` | Bit 6: `NetworkSignal` |
| **`SCSIChannel`** | `5` (`EmbSCSIChannelType`) | `0o001022000` | `command_queue` (32 entries)<br/>`reply_queue` (32 entries) | — |
| **`CommandChannel`** | `4` (`EmbCommandChannelType`) | `0o001024000` | `guest_to_host`, `host_to_guest`<br/>`guest_to_host_free`, `host_to_guest_free` | Bit 7: `CommandSignal` |

### 1.2 Ring Buffer Mechanics (`EmbQueue`)
Defined in `crates/xl1200-emu/src/life_support/queue.rs`, an `EmbQueue` is a 5-word circular header followed by an array of 32-bit words:
- Word 0: `element_size` (bytes per element, typically 4).
- Word 1: `queue_size` (number of element slots).
- Word 2: `put_index` (head: index for next write).
- Word 3: `take_index` (tail: index for next read).
- Word 4: `signal` (signal bit number to pulse on empty $\to$ non-empty transition, or `-1`).
- Word 5..: Element storage array.

`EmbQueue::put_word` and `EmbQueue::take_word` manage circular wrapping:
$$\text{filled} = (\text{put} - \text{take}) \pmod{\text{queue\_size}}$$
$$\text{space} = \text{queue\_size} - \text{filled} - 1$$

### 1.3 Disk Request Queuing and Servicing (`DiskChannel`)
Defined in `crates/xl1200-emu/src/life_support/disk.rs`:
- Guest issues disk I/O by building an `EmbDiskQueueElement` in shared memory and pushing its `EmbPtr` to `command_queue`.
- Structure of `EmbDiskQueueElement`:
  - `[0]`: `id` (32-bit guest identifier).
  - `[1]`: `sync` (synchronization barrier ID).
  - `[2]`: `op` (bitfield: bits `<2:0>` specify `cmd`: `1 = Read`, `2 = Write`, `3 = Reset`, `4 = Initialize`).
  - `[3]`: `page` (starting Disk Page Number, DPN).
  - `[4]`: `count` (number of logical pages).
  - `[5]`: `n_addresses` (number of Disk Address Pairs / DAPs).
  - `[6]`: `status` (output: `1 = WonStatus`, `2 = LostStatus`, `3 = AbortStatus`).
  - `[7]`: `error_code` (output: UNIX errno, 0 for success).
  - `[8..]`: Array of `EmbAddressPair { address: EmbPtr, n_words: u32 }`.
- Host servicing in `DiskChannel::poll(&mut self, bus: &mut SystemBus)`:
  1. Pops `cmd_ptr` from `command_queue`.
  2. Reads opcode, starting page, count, and DAPs.
  3. Executes read/write against `DiskBacking` (File or Memory).
  4. Writes `status` and `error_code` back into the command block in guest memory.
  5. Pushes `cmd_ptr` to `status_queue`.

### 1.4 Host-File Channel Protocol (`HostFileChannel`)
Defined in `crates/xl1200-emu/src/life_support/host_file.rs`:
- Translates Ivory `HOST:` pathnames into local host filesystem paths (supporting Mac colon-separated `:dir:file` and Unix `/dir/file`).
- Opcodes: `Startup (1)`, `Shutdown (2)`, `Open (3)`, `Close (4)`, `ReadData (5)`, `WriteData (6)`, `ReadDir (7)`.
- Used when Genera or FEP explicitly accesses host files via `HOST:`.

---

## 2. Structure of `macivory/MacIvory_Virginal_9GB.img`

### 2.1 Apple Partition Map Analysis
Analysis of the raw binary image confirms standard 512-byte sectors with an Apple Driver Descriptor Record (`'ER'` / `0x4552`) at block 0 and Apple Partition Map (`'PM'` / `0x504D`) spanning blocks 1 to 63:

| Partition | Block Range | Size | Name | Type | Notes |
|:---:|:---:|:---:|---|---|---|
| **1** | `1 .. 63` | 31.5 KiB | `Apple` | `Apple_partition_map` | APM descriptor |
| **2** | `64 .. 117` | 27.0 KiB | `Macintosh` | `Apple_Driver43` | SCSI Driver |
| **3** | `118 .. 191` | 37.0 KiB | `Macintosh` | `Apple_Driver43` | SCSI Driver |
| **4** | `192 .. 703` | 256.0 KiB | `Patch Partition` | `Apple_Patches` | System patches |
| **5** | `704 .. 4446336` | 2,170.7 MiB | `untitled` | `Apple_HFS` | Vol: `Mac-OS-8` (Mac OS 8.1 installation) |
| **6** | `4446337 .. 8891967` | 2,170.7 MiB | `untitled 2` | `Apple_HFS` | Vol: **`FEP0`** (Symbolics FEP0 partition) |
| **7** | `8891968 .. 13337598` | 2,170.7 MiB | `untitled 3` | `Apple_HFS` | Vol: **`FEP1`** (Symbolics FEP1 partition) |
| **8** | `13337599 .. 17783229` | 2,170.7 MiB | `untitled 4` | `Apple_HFS` | Vol: **`FEP2`** (Symbolics FEP2 partition) |
| **9** | `17783230 .. 17783239` | 5.0 KiB | `Extra` | `Apple_Free` | Free trailing sectors |

### 2.2 MacIvory Contiguous Invisible Files (`'IVRY'`)
As documented in authentic MacIvory substrate sources (`docs/reference/macivory/substrate/partitions.c` lines 43–48):
> *"We don't use the real Macintosh SCSI disk partitions... Instead we use contiguous invisible files, an idea borrowed from Hard Disk Partition, a product of FWB Software. The files are always in the root directory and can be on any hard disk volume."*

Parsing the HFS B-Tree catalogs across partitions 6, 7, and 8 reveals the container files:
- **`untitled 2.hfs` (Volume `FEP0`)**:
  - File: **`MacIvory FEP0`**
  - Type: **`'IVRY'`**, Creator: **`'IVRY'`**, CNID: `21`.
  - Data fork length: **`2,145,117,440` bytes** ($1,675,873 \times 1280$ bytes).
  - Allocation block size: `34,816` bytes (`drAlBlkSiz = 34816`).
  - First allocation block: `21`.
  - Byte offset in image: **`0x87bc5000`**.
- **`untitled 3.hfs` (Volume `FEP1`)**:
  - File: **`MacIvory FEP1`** at byte offset **`0x10f67ce00`**, length `2,145,117,440` bytes.
- **`untitled 4.hfs` (Volume `FEP2`)**:
  - File: **`MacIvory FEP2`** at byte offset **`0x197134c00`**, length `2,145,117,440` bytes.

### 2.3 Symbolics FEP Filesystem Directory Layout
Inside `MacIvory FEP0`, logical DPN 0 begins at byte offset **`0x87d4bb00`** in the disk image.
The FEP Directory (`FEPD`) is located at **DPN 65** (`0x87d4bb00 + 65 \times 1280 = \mathbf{0x87d60000}`).

#### Complete Inventory of 27 Files on `FEP0:>`

| Index | Filename | Type | Ver | DPN | Pages | Byte Offset from DPN 0 | Content / Purpose |
|:---:|---|:---:|:---:|:---:|:---:|:---:|---|
| `[ 0]` | `ROOT-DIRECTORY` | `.DIR` | 1 | 65 | 1 | `0x00014500` | FEP Root Directory header (`FEPD`) |
| `[ 1]` | `DISK-LABEL` | `.FEP` | 1 | 66 | 1 | `0x00014A00` | Volume pack header and geometry |
| `[ 2]` | `BAD-BLOCKS` | `.FEP` | 1 | 67 | 65 | `0x00014F00` | Defect tracking map |
| `[ 3]` | `FREE-PAGES` | `.FEP` | 1 | 297 | 2 | `0x0005CD00` | Allocation bitmap of free pages |
| `[ 4]` | `SEQUENCE-NUMBER` | `.FEP` | 1 | 299 | 1 | `0x0005D700` | Monotonic disk sequence counter |
| `[ 5]` | `DIAGNOSTIC` | `.FEP` | 1 | 132 | 165 | `0x00029400` | Hardware diagnostic micro-tests |
| `[ 6]` | `I328` | `.boot` | 1 | 300 | 2 | `0x0005DC00` | IFEP 328 boot configuration |
| `[ 7]` | `I328-DEBUG` | `.FLOD` | 1 | 302 | 84 | `0x0005E600` | Symbolic FEP debugger overlay |
| `[ 8]` | `I328-DISK` | `.FLOD` | 1 | 386 | 49 | `0x00078A00` | Low-level disk formatting overlay |
| `[ 9]` | `I328-FRAMETHROWER` | `.SYNC` | 1 | 435 | 5 | `0x00087F00` | Frame grabber/display diagnostic |
| `[10]` | `I328-INFO` | `.FLOD` | 1 | 440 | 13 | `0x00089800` | Hardware inventory and status overlay |
| `[11]` | `I328-KERNEL` | `.FEP` | 1 | 453 | 194 | `0x0008D900` | Full FEP Operating System Kernel (I328) |
| `[12]` | `I328-KERNEL-BACKUP` | `.FEP` | 1 | 647 | 194 | `0x000CA300` | Standby FEP operating kernel |
| `[13]` | `I328-LISP` | `.FLOD` | 1 | 841 | 19 | `0x00106D00` | FEP Lisp evaluator & listener |
| `[14]` | **`I328-LOADERS`** | `.FLOD` | 1 | **860** | 46 | `0x0010CC00` | **Contains `Load World` & `Start` commands!** |
| `[15]` | `I328-TESTS` | `.FLOD` | 1 | 906 | 13 | `0x0011B200` | Hardware diagnostic test suite |
| `[16]` | `page` | `.page` | 1 | 919 | 500,000 | `0x0011F300` | Primary virtual memory swap area (640 MB) |
| `[17]` | `page` | `.page` | 2 | 500,920 | 500,000 | `0x26379800` | Secondary virtual memory swap area (640 MB) |
| `[18]` | **`Genera-8-3`** | `.ilod` | 1 | **1,000,921** | 44,403 | `0x4C5D3D00` | **Base Genera 8.3 World Image (56.8 MB)** |
| `[19]` | **`Genera-8-3-Y2K-fixed`**| `.ilod` | 1 | **1,045,324** | 2,073 | `0x4FC07C00` | **Y2K Patch Incremental World Image** |
| `[20]` | `Genera-8-3-netboot-core`| `.ilod` | 1 | 1,047,397 | 270 | `0x4FE8F900` | Compact netboot core world |
| `[21]` | `animation-mac-6-2` | `.ilod` | 1 | 1,047,667 | 78,920 | `0x4FEE3F00` | Mac animation demo world |
| `[22]` | `patches` | `.DIR` | 1 | 1,126,587 | 69 | `0x55F3A700` | System patches directory |
| `[23]` | **`Boot`** | `.boot` | 1 | **1,126,656** | 2 | `0x55F50000` | Default boot script |
| `[24]` | **`Hello`** | `.boot` | 1 | **1,126,658** | 2 | `0x55F50A00` | Primary startup boot script |
| `[25]` | **`Local`** | `.boot` | 1 | **1,126,660** | 2 | `0x55F51400` | Machine-local boot configuration |
| `[26]` | `fspt` | `.fspt` | 1 | 1,126,662 | 2 | `0x55F51E00` | FEP partition table descriptor |

#### Decoded Content of Authentic Boot Files
Inspection of the actual data blocks at their respective DPNs reveals the exact command strings:
- **`Hello.boot`** (DPN 1126658):
  ```text
  Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1
  Start
  ```
- **`Local.boot`** (DPN 1126660):
  ```text
  Hello I328
  Hello Local
  ```

---

## 3. FEP Command Loop Progression & Autoboot Execution

### 3.1 Prompt Generation & Cold Load State
1. During cold boot, the CPU executes `IFEP-Kernel`.
2. Hardware tables and drivers (`PCOLD-LOAD-CONSOLE`, `PMACIVORY-PSEUDO-DISK-CONTROLLER`) are instantiated.
3. The FEP prints the startup banner and issues drawing opcodes to `ColdLoadChannel.display_output_queue`:
   - `clsoDrawChar (0)`: Renders text characters `"FEP> "`.
4. The FEP sets:
   - `fep_status = RunningFEPStatus (0)` in `EmbCommArea.fep_status` (Slot 39).
   - `fep_busy = 0` (bit 9 cleared).
   - `fep_error = 0` (bit 10 cleared).

### 3.2 Progression to Autoboot
- **Physical Ivory Hardware**:
  As documented in `Site_Operations.pdf` (p. 433):
  The FEP checks unit 0 for `autoboot.boot` or begins a countdown delay (`Autoboot Delay 10`). If no abort keystroke is pressed, it executes `Hello` followed by `Boot`.
- **Coprocessor Mode (Sun-UX / MacIvory)**:
  Autobooting is driven actively by the host life-support daemon (`genera` / `autoboot.c`).
  The FEP does not sleep or loop indefinitely; it waits in an idle read loop polling `ColdLoadChannel.keyboard_input_queue`.

---

## 4. Analysis of Sun-UX `autoboot.c` and Host Scripting

### 4.1 Implementation in `autoboot.c`
In `genera-original/sun/sun-ux-support/src/autoboot.c` (lines 69–99):
```c
manage_autoboot_input (fp)
     FILE *fp;
{
  static EmbColdLoadChannel *cold_load = NULL;
  static EmbQueue *display_output_queue, *keyboard_input_queue;
  int ch;

  if (cold_load == NULL) {
    cold_load = (EmbColdLoadChannel *) HostPointer(EmbCommAreaPtr->cold_load_channel);
    display_output_queue = (EmbQueue *) HostPointer(cold_load->display_output_queue);
    keyboard_input_queue = (EmbQueue *) HostPointer(cold_load->keyboard_input_queue);
  }

  while (EmbCommAreaPtr->fep_status == RunningFEPStatus &&
	 EmbQueueSpace(keyboard_input_queue) &&
	 !EmbCommAreaPtr->fep_error &&
	 !EmbCommAreaPtr->fep_busy) {
    if ((ch = getc(fp)) == -1) {
      usleep(250000);
      return(1);  /* EOF reached */
    }
    EmbQueuePutWord(keyboard_input_queue, clMakeOp(clsoInputChar, 0, ASCIItoLispM(ch)));
    if (ch == '\n')
      return(0);  /* Yield after each command line */
  }

  if (EmbCommAreaPtr->fep_error)
    return(-1);
  else
    return(0);
}
```

### 4.2 Interaction Loop in `genera.c`
In `genera-original/sun/sun-ux-support/src/genera.c` (lines 563–575):
1. The host select loop checks when `ivory_fd` is writable and `!EmbCommAreaPtr->fep_busy`.
2. It invokes `manage_autoboot_input(autoboot_fp)`.
3. When a newline (`\n`) is pushed, `manage_autoboot_input` returns `0`, yielding control.
4. The guest FEP consumes the command string from `keyboard_input_queue`, sets `fep_busy = 1`, executes the command, clears `fep_busy = 0`, and prompts again.
5. When `autoboot_fp` reaches EOF, `manage_autoboot_input` returns `1`.
6. Genera checks:
   ```c
   if (EmbCommAreaPtr->fep_status != IdleFEPStatus)
     fprintf(stderr, "Autoboot file has finished, but Lisp isn't running\n");
   ```
   When Lisp boots and takes over the Ivory CPU, the FEP transitions to `IdleFEPStatus` (`FepCommStatus.status == Idle` or `lisp_is_loaded = 1`).

---

## 5. Channel Dispatch for FEP Files (`.flod`) and World Images (`.ilod`)

| Mechanism | Channel Used | Driver Flavor | Protocol / Opcodes |
|---|:---:|---|---|
| **Reading FEP Overlays (`.flod`)** | **`DiskChannel`** (Type 1) | `PMACIVORY-PSEUDO-DISK` | `ReadCmd (1)` with starting DPN from FEP Directory |
| **Reading World Images (`.ilod`, `.vlmf`)**| **`DiskChannel`** (Type 1) | `PMACIVORY-PSEUDO-DISK` | `ReadCmd (1)` with starting DPN from FEP Directory |
| **Paging Reads/Writes (`page.page`)** | **`DiskChannel`** (Type 1) | `PMACIVORY-PSEUDO-DISK` | `ReadCmd (1)` / `WriteCmd (2)` across paging DPNs |
| **Accessing `HOST:` Pathnames** | `HostFileChannel` (Type 7) | `PEMB-HOST-FILE` | `Open (3)`, `ReadData (5)`, `Close (4)` |
| **Raw External SCSI Devices** | `SCSIChannel` (Type 5) | `PEMB-SCSI-CONTROLLER` | `IssueReadCommand (7)`, `IssueWriteCommand (8)` |

### Detailed Proof
1. `genera-original/sys.sct/storage/embedded-disk-driver.lisp`:
   ```lisp
   (defconstant %toy-disk-read #o21)   ; buffered, untagged ReadCmd
   (defconstant %toy-disk-write #o22)  ; buffered, untagged WriteCmd
   (defstorage (disk-channel ...)
     (disk-channel-type)               ; Type 1
     (disk-channel-unit)               ; Unit 0
     (disk-channel-number-of-pages)
     (disk-channel-command-queue)
     (disk-channel-status-queue))
   ```
2. `solstice-device.prom` and `Device-PROM` disassemblies confirm that `PMACIVORY-PSEUDO-DISK-CONTROLLER` and `PMACIVORY-PSEUDO-DISK` instantiate the disk stream object wrapping `DiskChannel`.
3. When `Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1` executes:
   - The FEP parses `FEP0:>` to unit 0 of `DiskChannel`.
   - It reads the directory at DPN 65, finds entry `Genera-8-3-Y2K-fixed`, obtains `DPN = 1045324`.
   - It issues a sequence of `ReadCmd` requests to `DiskChannel.command_queue` starting at DPN 1,045,324.

---

## 6. Required Wiring, Configurations, and Fixes in `xl1200-emu`

To progress through FEP execution to autoboot and load Genera worlds from `macivory/MacIvory_Virginal_9GB.img`, the following modifications are required:

### Fix 1: Correct Page Size from 1024 to 1280 Bytes in `disk.rs`
- **Location**: `crates/xl1200-emu/src/life_support/disk.rs`:
- **Current Error**:
  ```rust
  pub const WORDS_PER_PAGE: u32 = 256;
  let words_to_read = count * WORDS_PER_PAGE;
  let byte_offset = (page * WORDS_PER_PAGE * 4) as u64; // 1024 bytes per page!
  ```
- **Correction**:
  Logical Ivory disk pages are 1280 bytes (`PageSize = 1280` in `life.h` and `disk-life.c`):
  ```rust
  pub const FEP_PAGE_SIZE: u64 = 1280;
  let byte_offset = self.base_offset + (page as u64) * FEP_PAGE_SIZE;
  ```

### Fix 2: APM Awareness and Partition Base Offset
- **Location**: `crates/xl1200-emu/src/life_support/disk.rs` and `mod.rs`:
- **Problem**: Passing `--disk macivory/MacIvory_Virginal_9GB.img` opens the raw 9GB disk image. Byte 0 is the Apple Driver Descriptor Record (`'ER'`). DPN 0 of `MacIvory FEP0` is at image offset **`0x87d4bb00`**.
- **Correction**:
  Add `base_offset: u64` to `DiskChannel`.
  In `DiskChannel::new_file`, inspect the first 2 bytes of the file:
  - If `buf[0..2] == b"ER"`, parse the Apple Partition Map at block 1.
  - Locate partition with name `FEP0` (or `Apple_HFS` with volume header `FEP0`).
  - Read HFS Master Directory Block and locate `MacIvory FEP0` (`'IVRY'`).
  - Set `base_offset = 0x87d4bb00` (or auto-detected DPN 0 offset).
  - Set `number_of_pages = 1_675_873`.

### Fix 3: Multi-DAP (Scatter-Gather) Buffer Handling
- **Location**: `crates/xl1200-emu/src/life_support/disk.rs` (`poll` method):
- **Problem**: Currently reads only DAP 0:
  ```rust
  let buf_ptr = bus.read_word(cmd_addr + 8).data();
  ```
- **Correction**:
  Iterate over `n_addresses`:
  ```rust
  let n_addresses = bus.read_word(cmd_addr + 5).data() as usize;
  let mut file_offset = byte_offset;
  for i in 0..n_addresses {
      let dap_addr = cmd_addr + 8 + (i as u32) * 2;
      let buf_ptr = bus.read_word(dap_addr).data();
      let n_words = bus.read_word(dap_addr + 1).data() as usize;
      let buf_addr = from_emb_ptr(buf_ptr);
      // Read n_words * 4 bytes from file at file_offset into buf_addr
      ...
      file_offset += (n_words * 4) as u64;
  }
  ```

### Fix 4: Assert `DiskSignal` in `host_to_guest_signals`
- **Location**: `crates/xl1200-emu/src/life_support/disk.rs` (`poll` method):
- **Problem**: When `status_queue.put_word(bus, cmd_ptr)` finishes, no signal is sent to the Ivory CPU.
- **Correction**:
  In `comm_area.rs`, initialize `status_queue` with signal `4` (`DiskSignal`).
  In `disk.rs` after enqueueing to `status_queue`:
  ```rust
  let comm_base = Address(EMB_COMM_AREA_ADDRESS);
  let cur_sig = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
  bus.write_word(
      comm_base + slot::HOST_TO_GUEST_SIGNALS,
      Word::new(CdrCode::Next, DataType::Fixnum, cur_sig | comm_area::signal::DiskSignal),
  );
  ```

### Fix 5: Standalone Mode OOM Prevention
- **Location**: `crates/xl1200-emu/src/main.rs` (lines 267–271):
- **Problem**: Standalone mode does `std::fs::read(disk_path)`, which fails on 9GB images and exceeds host memory limits.
- **Correction**: Use file-backed seek/read (streaming block device) rather than reading entire images into `Vec<u8>`.

### Fix 6: Autoboot Runner Integration
- **Location**: `crates/xl1200-emu/src/main.rs` and `life_support/`:
- Add an autoboot execution loop matching `autoboot.c`:
  - Once `LifeSupportManager::is_prompt_ready(bus)` returns true:
  - Transmit `Hello I328\n` to load overlays.
  - Wait for prompt readiness.
  - Transmit `Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1\n`.
  - Service `DiskChannel::poll` across load cycles.
  - Transmit `Start\n`.
  - Monitor `FepCommStatus::is_idle()` to confirm Genera runtime takeover.

---

## 7. Anti-Cheating & Architectural Integrity Compliance

All findings and proposed mechanisms in this report strictly adhere to AGENTS.md § 6:
- Zero synthetic guest instructions or mock prompt generators are proposed.
- All evidence is drawn from authentic distribution sources (`solstice-device.prom`, `Device-PROM`, `genera-original/sys.sct/`, and `macivory/MacIvory_Virginal_9GB.img`).
- Execution verification relies strictly on authentic guest CPU progression, queue polling, and memory transactions across `embCommunicationArea`.

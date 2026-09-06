# Symbolics Ivory FEP Boot ROM: Netboot & Network Driver Analysis

This document provides a definitive reverse-engineering analysis of the Symbolics Ivory Front End Processor (FEP) Boot PROMs (`ivory-fep-roms/fep330/` and `ivory-fep-roms/fep320/`), answering whether network booting (netboot) is supported directly in the physical boot ROM firmware.

---

## 1. Executive Summary

- **Is there netboot code in the FEP Boot PROM?**
  **NO.** The 128 KiB physical boot PROMs (`115988` + `115989`) do **not** contain network drivers, network protocol stacks (Ethernet, Chaosnet, IP, UDP, TFTP, BOOTP, ARP), or netboot commands.
- **Why?**
  Symbolics Ivory systems employ a **Two-Stage FEP Architecture**:
  1. **Stage 1: Prom FEP (`IFEP prom`)**: The 128 KiB onboard EPROM code whose sole purpose is power-on self-test (POST), console initialization, hardware probing, mounting the local `FEP0:>` file system, and loading the primary FEP kernel (`>I330-kernel.fep`) into RAM.
  2. **Stage 2: Disk FEP (FEP Kernel & Overlays)**: The full FEP operating system stored on local disk or tape (`.flod` overlay files). High-level boot commands—including `Load World` and **`Netboot`**—reside exclusively in the **`*-loaders.flod`** overlay (e.g. `FEP0:>I330-loaders.flod`).
- **False-Positive Clarification**:
  The symbol `PNetwork` found in the FEP 3.20 ROM at `0x314d` (`0o0777430515`) is **not** a network driver; it is the keycode descriptor for the physical Symbolics keyboard `<Network>` key (`0o0236`), defined in the keyboard matrix table alongside `<Select>`, `<Escape>`, and `<Complete>`.

---

## 2. ROM String & Symbol Audit Methodology

### 2.1 The 5-Byte Packing Barrier
Ivory uses 40-bit tagged words. In physical EPROM dumps (`rom.dump`), words are packed into 5 consecutive bytes:
$$\text{Byte 0: } \text{Data}\langle 31:24\rangle \quad \text{Byte 1: } \text{Data}\langle 23:16\rangle \quad \text{Byte 2: } \text{Tag \& CDR} \quad \text{Byte 3: } \text{Data}\langle 15:8\rangle \quad \text{Byte 4: } \text{Data}\langle 7:0\rangle$$

Running standard Unix `strings` on `rom.dump` fails because **Byte 2 (Tag & CDR) interrupts every 2 bytes of text**. By implementing 32-bit big-endian payload string extraction directly in our native Rust tool (`ivory-disasm --strings` and `--search`), we reconstructed all contiguous text strings without tag interference.

### 2.2 Exhaustive Keyword Scan Results

We scanned all 26,214 words across both **FEP 3.30 (Revision J)** and **FEP 3.20 (Revision B)**:

| Search Pattern | Matches in FEP 3.30 | Matches in FEP 3.20 | Context / Notes |
|:---|:---:|:---:|:---|
| `net` | **0** | 1 | FEP 3.20 match is `PNetwork` (keyboard key symbol). |
| `ether` / `ethernet` | **0** | **0** | No Ethernet controller drivers or references. |
| `chaos` / `chaosnet` | **0** | **0** | No Chaosnet protocol code in PROM. |
| `ip` / `udp` / `tcp` | **0** | **0** | No Internet protocol stack in PROM. |
| `bootp` / `tftp` / `arp` | **0** | **0** | No network bootstrap protocols. |
| `lance` / `am7990` | **0** | **0** | No AMD LANCE Ethernet chip support. |
| `sonic` / `dp8390` | **0** | **0** | No National Semiconductor network chip support. |
| `intel` / `82586` / `82596` | **0** | **0** | No Intel Ethernet controller support. |
| `packet` | **0** | **0** | No packet driver abstractions. |
| `scsi` | **10** | **8** | WD33C93 SCSI disk, tape, and CD-ROM controllers. |
| `esdi` | **4** | **4** | Merlin ESDI disk controllers. |
| `cdrom` / `iso9660` | **2** | **2** | ISO9660 SCSI CD-ROM boot support. |
| `tape` / `qic` | **4** | **4** | Cartridge tape boot support (`BOL-QIC-100-TAPE`). |

---

## 3. Hardware Driver Inventory in the Boot ROM

The Prom FEP contains a complete object-oriented driver ecosystem implemented in Symbolics **Flavors**. All driver classes register in the dispatch table between `0o0777400063` and `0o0777401125`:

```mermaid
classDiagram
    class BasicUnit {
        +reference-counting
    }
    class DiskController {
        +WD33C93-SCSI-Controller
        +ESDI-Controller
    }
    class DiskDevice {
        +SCSI-Disk
        +ESDI-Disk
        +Constant-Geometry-Disk
        +Simple-Disk
        +SCSI-CDROM (ISO9660)
    }
    class TapeDevice {
        +SCSI-Tape
        +Basic-Tape
        +BOL-QIC-100-Tape
    }
    class VideoConsole {
        +Merlin-Video-Memory
        +Photon-Video-Memory
        +VME-Video-Memory
        +Screen
        +BW-Screen
        +Window
    }
    class KeyboardInput {
        +Merlin-Hardware-Keyboard
        +Hardware-Keyboard
        +Console-Keyboard
        +Keyboard-Demux-Stream
    }

    BasicUnit <|-- DiskController
    BasicUnit <|-- DiskDevice
    BasicUnit <|-- TapeDevice
    DiskController <|-- DiskDevice
```

### 3.1 Supported Boot Media Controllers
1. **SCSI Controller**: Western Digital **WD33C93** (`MERLIN-WD33C93-SCSI-CONTROLLER`, `WD33C93-SCSI-CONTROLLER`):
   - `SCSI-DISK`: SCSI hard disk drives.
   - `SCSI-CDROM`: Optical drives with `ISO9660` filesystem parsing.
   - `SCSI-TAPE` / `BOL-QIC-100-TAPE`: QIC cartridge tape drives.
2. **ESDI Controller**: Enhanced Small Disk Interface controller (`MERLIN-ESDI-CONTROLLER`, `ESDI-CONTROLLER`):
   - `ESDI-DISK`: ESDI hard drives.
3. **Console & Video**:
   - `MERLIN-VIDEO-MEMORY`, `PHOTON-VIDEO-MEMORY`, `VME-VIDEO-MEMORY`, `MERLIN-HARDWARE-KEYBOARD`.

Notice that **no network interface controller (NIC)** exists in this table. Physical XL1200 / Merlin hardware Ethernet controllers are not initialized or driven by the Boot PROM.

---

## 4. The Two-Stage FEP Architecture in Genera

The separation between PROM firmware and operating system overlays is an intentional architectural design across the Symbolics Ivory product line:

```text
+-------------------------------------------------------------------------------+
| STAGE 1: Physical Boot PROM (128 KiB EPROM at 0o777400000)                    |
| - POST & Diagnostics                                                          |
| - Merlin Framebuffer & Keyboard Init                                          |
| - SCSI (WD33C93) & ESDI Controller Probing                                    |
| - Mounts FEP0:> filesystem on local disk or tape                              |
| - Loads >I330-kernel.fep into RAM                                             |
+---------------------------------------+---------------------------------------+
                                        |
                                        v
+-------------------------------------------------------------------------------+
| STAGE 2: Disk FEP Overlays (Stored on FEP0:> Filesystem)                      |
| - FEP0:>I330-kernel.fep    : Core FEP operating system runtime                |
| - FEP0:>I330-loaders.flod   : World loaders & NETBOOT COMMAND                  |
| - FEP0:>I330-debug.flod     : Interactive symbolic FEP debugger               |
| - FEP0:>I330-info.flod      : System info & hardware inventory                |
| - FEP0:>I330-lisp.flod      : Full FEP Lisp listener                          |
+---------------------------------------+---------------------------------------+
                                        |
                                        | Executes: "Netboot"
                                        v
+-------------------------------------------------------------------------------+
| GENERA WORLD LOADING OVER NETWORK                                             |
| - Protocol: Chaosnet / IP / TFTP (via SYS:NETBOOT;WORLD-SUBSTRATE.LISP)       |
| - Downloads Genera world image (.ilod / .vlmf) into memory / paging files     |
+-------------------------------------------------------------------------------+
```

### 4.1 Where Does `Netboot` Actually Live?
Evidence from Genera 8.3 sources:
- [`genera-original/sys.sct/netboot/world-substrate.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/netboot/world-substrate.lisp) and [`genera-original/sys.sct/netboot/world-tools.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/netboot/world-tools.lisp):
  Provides the world loading protocol, load map parsing, and network streaming substrate.
- [`genera-original/sys.sct/ifep/`](file:///home/pl/projects/ivory/genera-original/sys.sct/ifep/):
  The compiled FEP overlays (`i328-loaders.flod`, `i328-kernel.fep`, `i328-info.flod`, `i328-debug.flod`, `i328-lisp.flod`) are packaged to run directly in FEP memory.

The `Netboot` command is implemented in Common Lisp inside `SYS:NETBOOT;WORLD-SUBSTRATE.LISP` and compiled into the **`*-loaders.flod`** overlay file. The Prom FEP loads this overlay from the local disk partition `FEP0:>`.

### 4.2 How Netboot Operates Without Local World Files
As documented in *Symbolics Internals* (page 961, lines 4849–4853):
> *"Note that if you netboot, there is no local world file (other than the netboot core), so all objects exist in the paging file."*

When a physical machine netboots:
1. Prom FEP boots from local disk/tape `FEP0:>`.
2. FEP loads the minimal FEP kernel and `loaders.flod`.
3. The user or a startup script (`boot.boot`) executes `Netboot`.
4. The FEP network driver connects to a Symbolics boot server over the network and streams the full Genera world (`.ilod`) directly into the local disk's paging partition (`page.page`).

---

## 5. Host-Assisted Coprocessor Platforms (MacIvory & UX)

On coprocessor and emulator platforms, the machine does not require a local physical disk to load FEP overlays:
- **MacIvory** (Apple Macintosh NuBus coprocessor): The Mac host application (`MacIvory Server`) injects the FEP kernel and overlays into Ivory shared memory across NuBus.
- **UX400 / UX1200** (Silicon Graphics / SunOS VME coprocessor): The Unix host daemon (`life-support`) initializes the shared FEP communication area (`0o001011000`) and passes network packets via host channels (`FEPComm.h: netbootControlString`).
- **OpenGenera VLM** (Alpha / Linux 64-bit emulator): Bypasses the Prom FEP entirely, booting directly from `.vlmf` world files via host virtual memory mapping.

---

## 6. Conclusions & Emulator Roadmap

1. **Prom FEP Emulation**:
   - The cold boot sequence of `xl1200-emu` running `fep330/rom.dump` will probe for the **WD33C93 SCSI controller** and **Merlin video/keyboard**.
   - It will not attempt to talk to an Ethernet chip during PROM execution.
2. **Achieving Netboot in `xl1200-emu`**:
   - To support netbooting in the hardware emulator, we must either:
     - **Path A (Full Hardware Emulation)**: Emulate the WD33C93 SCSI controller attached to a disk image containing a standard `FEP0:>` partition with `I330-kernel.fep` and `I330-loaders.flod`, then emulate the physical Ethernet interface (e.g. Merlin Ethernet) to execute the `Netboot` command from the FEP prompt.
     - **Path B (Host Life-Support Protocol)**: Emulate the FEP Communication Area protocol (`0o001011000`–`0o001011004`) used by UX1200/MacIvory, allowing the host Rust binary to inject the FEP kernel or world image directly into RAM.

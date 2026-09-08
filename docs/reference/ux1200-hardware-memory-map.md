# UX1200 / UX400 Hardware Memory Map & Life Support Architecture

The Symbolics UX1200 (and UX400) is a **Merlin-II coprocessor board** installed into Sun-3 or Sun-4 workstations running SunOS. It couples Ivory high-performance Lisp processing with Sun workstation host resources (disks, network adapters, and X11/SunView graphics) using the **Embedding Life Support Protocol**.

Ground truth sources:
- Sun host support daemon: [`genera-original/sun/sun-ux-support/`](file:///home/pl/projects/ivory/genera-original/sun/sun-ux-support/)
- Lisp embedding substrate: [`genera-original/sys.sct/embedding/`](file:///home/pl/projects/ivory/genera-original/sys.sct/embedding/)
- Merlin I/O register definitions: [`genera-original/sys.sct/i-sys/io-register-definitions.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/io-register-definitions.lisp)

---

## 1. Physical Bus Architecture & VMEbus Mapping

The UX1200 hardware uses a Merlin-II board modified with a VMEbus slave/master interface rather than standalone workstation video hardware:

```
+-------------------------------------------------------------------------------+
|                               Sun Host System                                 |
|                   (Sun-3 680x0 / Sun-4 SPARC running SunOS)                   |
+---------------------------------------+---------------------------------------+
                                        |
                             VMEbus A24/A32, D32
                                        |
+---------------------------------------v---------------------------------------+
|                       UX1200 Merlin-II Coprocessor Board                      |
+-------------------------------------------------------------------------------+
| Physical Window                       | Description                           |
|---------------------------------------+---------------------------------------|
| 0x0000_0000 - 0x007F_FFFF (8 MW)      | Onboard Main RAM                      |
| 0x0A00_000C                           | Merlin-II Interrupt Status Register   |
| 0x07F8_0000 (0o777400000, 64 KW)      | Boot ROM Window                       |
| 0x07FC_0000 (0o777600000, 64 KW)      | I-Bus Registers & VME Bus Interface   |
+-------------------------------------------------------------------------------+
```

### A. VMEbus Bidirectional Windows
1. **Host-to-Ivory Slave Window**:
   - SunOS kernel driver (`/dev/ivory` or `/dev/ux1200`) maps Ivory onboard RAM and control registers into Sun user-space virtual memory using `mmap()`.
   - The Sun host initializes memory, sets up the `EMB-COMMUNICATION-AREA`, deposits the FEP kernel, and releases the reset line.
2. **Ivory-to-Host Master Window**:
   - Ivory can access configured Sun host memory buffers directly over VMEbus for high-speed DMA packet transfers.

### B. VME Interrupt Signaling
- VME interrupt lines from the Sun host are routed to Ivory via `%merlin-ii-interrupt-register` (`#x0A00000C`):
  - **Bit 2**: `merlin-ii-low-priority-vme-interrupt` (used for background I/O completions).
  - **Bit 3**: `merlin-ii-high-priority-vme-interrupt` (used for high-priority life support events and console input).
- Ivory writes to a dedicated VME interrupt trigger register to assert host VME IRQ lines (typically VME IRQ level 3 or 4 on Sun-4).

---

## 2. Shared Memory Life Support (`EMB-COMMUNICATION-AREA`)

The UX1200 communicates with the Sun host support daemon (`uxsupport`) through a wired communication area in shared RAM.

### A. Magic Identifier & Endianness
- Sun-3 (Motorola 68020/68030) and Sun-4 (SPARC) are **Big-Endian**.
- Ivory is **Little-Endian**.
- Host writes the magic 32-bit integer `'DBME'` (`0x44424D45`):
  - Byte sequence in Sun RAM: `[0x44, 0x42, 0x4D, 0x45]`.
  - When Ivory reads this 32-bit payload, it evaluates as `'EMBD'` (`0x44424D45`).
  - Both sides confirm shared memory synchronization through this handshake.

### B. Communication Channels

```
+-------------------------------------------------------------------------------+
|                      EMB-COMMUNICATION-AREA ('EMBD')                          |
+-------------------------------------------------------------------------------+
| Header & Version Info                                                         |
| Guest & Host Operating Status                                                 |
| Pointer to FEP-to-Host Character Queue (Console Output)                      |
| Pointer to Host-to-FEP Character Queue (Console Input)                       |
| Pointer to Disk Channel Block (embDiskChannel)                                |
| Pointer to Network Channel Block (embNetworkChannel)                          |
| Pointer to Display / Framebuffer Descriptor (embDisplayChannel)               |
| Pointer to RPC Channel Block (embRpcChannel)                                  |
+-------------------------------------------------------------------------------+
```

1. **Console Queues (`fep_to_host_queue` / `host_to_fep_queue`)**:
   - Circular FIFO character buffers with head and tail pointers.
   - Text streams sent by FEP or Genera terminal processes are read by `uxsupport` and displayed in a SunView or X11 terminal window.
2. **Disk Channel (`embDiskChannel`)**:
   - Ivory issues block read/write commands containing:
     - Command opcode (Read Block, Write Block, Seek).
     - Target disk/partition ID.
     - 32-bit block address.
     - Buffer physical address on Ivory or Sun memory.
   - `uxsupport` executes the I/O using SunOS raw disk partitions (`/dev/rsd...`) or virtual disk container files and signals completion via VME interrupt.
3. **Network Channel (`embNetworkChannel`)**:
   - Circular ring of transmit and receive packet descriptors.
   - Transmit packets prepared by Ivory Chaosnet/IP stacks are passed to SunOS and injected into the Sun physical network interface (`le0` / `ie0`).
   - Inbound packets from the wire are copied by SunOS into Ivory receive buffers.
4. **Display Channel (`embDisplayChannel`)**:
   - Virtual bitmap screen allocated in shared memory.
   - The Sun host displays this framebuffer inside an X11 window (`XSun`) or SunView window, forwarding host mouse and keyboard events into Ivory input queues.

---

## 3. Comparison: UX1200 vs XL1200

| Subsystem | XL1200 (Standalone) | UX1200 (Coprocessor) |
|---|---|---|
| **Video Display** | Native 1280x1024 monochrome FB at `0x0088_0000` | Virtual framebuffer in host Sun X11 window |
| **Console Stream** | Onboard Z8530 serial UART or native screen | `fep_to_host_queue` in `EMB-COMMUNICATION-AREA` |
| **Disk Subsystem** | Direct WD33C93 SCSI controller & ESDI hardware | Host SunOS disk RPC proxying (`embDiskChannel`) |
| **Network Interface** | Direct Intel 82586 / 82596 Ethernet hardware | SunOS packet bridging (`le0`/`ie0` via `embNetworkChannel`) |
| **Host Operating System** | None (Ivory runs bare metal) | SunOS 4.1.x on Sun-3 / Sun-4 host |
| **Reset / Boot Source** | Onboard Boot ROM EPROMs at `0o777400100` | Host `uxsupport` downloads FEP and initializes PC |

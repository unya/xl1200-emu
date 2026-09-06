# Symbolics Ivory Paging & Memory Architecture

This document describes the virtual memory, paging architecture, and address translation mechanisms of the Symbolics Ivory processor (I-Machine), synthesized from the *I-Machine Architecture Specification* (Chapter 2) and compared against OpenGenera VLM emulator sources.

---

## 1. Architectural Address Space (4 Gigawords)

The Ivory processor provides a unified 32-bit address space shared by all processes. Every address identifies a **40-bit tagged word** (2-bit CDR code, 6-bit DTP tag, 32-bit payload).

The 4-gigaword ($2^{32}$) address space is divided into **32 zones** of **128 megawords** ($2^{27}$ words) each:

| Zone | Octal Address Range | Designation | Functional Description |
|:---:|:---|:---|:---|
| **0** | `0o00000000000` .. `0o00777777777` | **Ephemeral Space** | Dynamic space partitioned into 32 ephemeral GC levels. |
| **1 – 30** | `0o01000000000` .. `0o36777777777` | **Virtual Dynamic / Static Space** | Normal demand-paged Lisp object allocation. |
| **31** | `0o37000000000` .. `0o37777777777` | **Unmapped Space (VMA=PMA)** | High 128 MW mapped directly to low physical memory. |

```text
+-------------------------------------------------------------------------------+
| Zone 0 (128 MW) | Zones 1 - 30 (3,840 MW)                | Zone 31 (128 MW)   |
| Ephemeral GC    | Virtual Demand-Paged Dynamic / Static  | VMA=PMA (Physical) |
+-------------------------------------------------------------------------------+
0x00000000                                                 0xF8000000       0xFFFFFFFF
```

---

## 2. Page Structure & Virtual Address Fields

On physical Ivory hardware (Revisions 0 through 4), virtual memory is paged at **256 words per page** ($2^8$ words = 1,280 bytes of 40-bit tagged data):

```text
 31            27 26                                   8 7            0
+----------------+--------------------------------------+--------------+
|  Zone Number   |      Virtual Page Number (VPN)       | Page Offset  |
|    (5 bits)    |         (19 bits / 24 bits VPN)      |   (8 bits)   |
+----------------+--------------------------------------+--------------+
```

- **Bits <31:27>**: Zone number (0 to 30 for virtual space, 31 for unmapped).
- **Bits <31:8>**: Virtual Page Number (**VPN**, 24 bits total; 512K virtual pages per 128 MW zone).
- **Bits <7:0>**: Word offset within the page (0 to 255).

### 2.1 Ephemeral Address Layout (Zone 0)

Zone 0 provides architectural support for generational garbage collection. It is organized into:
- **32 Ephemeral Levels**: Distinguishing object lifespans / generations.
- **Old vs. New Space Halves**: Each level is divided into two halves; the `Ephemeral Oldspace` register (`0o0016`) dictates which half is condemned.
- **4 Ephemeral Groups**: Grouped into clusters of 8 levels for efficient cross-generation pointer tracking in the PHT.

```text
 31            27 26          25            24 23                      8 7            0
+----------------+--------------+-------------+-------------------------+--------------+
| 0 0 0 0 0 (Z0) | Half (Old/New)| Group (0..3)| Level & Word in Level   | Page Offset  |
+----------------+--------------+-------------+-------------------------+--------------+
```

---

## 3. Wired Physical Memory Map (VMA=PMA)

Zone 31 (`0o37000000000`–`0o37777777777`, or `0xF8000000`–`0xFFFFFFFF`) is the **VMA=PMA (Virtual Memory Address = Physical Memory Address)** window. When an address in Zone 31 is accessed:
1. The top 5 bits (`<31:27>`) are translated from `11111_2` to `00000_2`.
2. The remaining 27 bits directly address physical memory pins without passing through PHT translation.
3. This prevents recursive translation faults when executing paging code or accessing hardware tables.

A fixed portion of physical memory is **wired** (never paged out):

| Physical Address Range (Octal) | Word Count | Purpose / Resident Subsystem |
|:---|:---:|:---|
| `0o000000000` .. `0o000777777` | 256 Kwords | Front End Processor (FEP) runtime code, data, and stacks. |
| `0o001000000` .. `0o001007777` | 4 Kwords   | Hardware trap & exception vector table. |
| `0o001010000` .. `0o001010377` | 256 words  | FEP communication area (handshake with host/Merlin). |
| `0o001010400` .. `0o001010777` | 256 words  | System communication area. |
| `0o001011000` .. `0o001011004` | 5 words    | Canonical Symbol `NIL` stored representation. |
| `0o001011005` .. `0o001011011` | 5 words    | Canonical Symbol `T` stored representation. |
| `0o777400000` .. `0o777577777` | 64 Kwords  | Physical FEP Boot EPROMs (115988/115989 paired chips). |
| `0o777600000` .. `0o777777777` | 64 Kwords  | I-Bus I/O configuration & device registers. |

> [!IMPORTANT]
> **Cold Reset PC**: Upon hardware reset, the Program Counter is hardwired to **`0o777400100`** in VMA=PMA boot PROM space (Even halfword).

### 3.1 Physical RAM Sizing & Active 8 MegaWord Configuration

In `xl1200-emu`, the emulator implements an active **8 MegaWord (8MW)** physical RAM configuration (`MemoryConfig::Ram8Mw`), accurately modeling physical Symbolics XL1200 / Merlin hardware and MacIvory Model 3 coprocessor boards:

- **Active RAM Range**: `0x0000_0000` .. `0x007F_FFFF` (`0o000000000` .. `0o0037777777`).
- **Word Count**: 8,388,608 40-bit words (32,768 pages = 128 quanta).
- **Byte Equivalents**: 40 MiB raw 40-bit tagged payload data / 64 MiB host 64-bit storage.
- **Hardware Boundary**: Contiguous low RAM terminates cleanly at 8.0 MW (`0x007F_FFFF`), preserving an unmapped 0.5 MW guard gap (`0x0080_0000` .. `0x0087_FFFF`) before the physical monochrome video framebuffer and motherboard I/O registers at `0x0088_0000` (`0o0042000000`).

#### Roadmap for Future Memory Expansion:
The emulator's underlying `PhysicalMemory` linear array and `MemoryConfig` architecture provide clean parameters for expanding beyond 8MW in future development phases:

1. **64 MegaWords (`MemoryConfig::Ram64Mw`)**:
   - `0x0000_0000` .. `0x03FF_FFFF` (67,108,864 words = 1,024 quanta = 262,144 pages).
   - Standard power-of-two memory expansion for Genera world images expecting power-of-two memory geometry.
2. **127 MegaWords / 127.875 MegaWords (`MemoryConfig::Ram127Mw`)**:
   - `0x0000_0000` .. `0x07EE_FFFF` (133,169,152 words = 2,032 quanta) or up to `0x07FD_FFFF` (134,086,656 words = 2,046 quanta).
   - Represents the **absolute architectural maximum memory that fits in the 27-bit VMA=PMA window (Zone 31)** without colliding with the Boot ROM (`0o777400000`) and high I-Bus registers (`0o777600000`). Applicable when the video framebuffer is remapped to high I-Bus space or on headless server platforms (NXP1000).
3. **256 MegaWords (`MemoryConfig::Ram256Mw`)**:
   - `0x0000_0000` .. `0x0FFF_FFFF` (268,435,456 words = 4,096 quanta = 2 GiB host storage).
   - Utilizing the 28-bit physical bus. Addresses $\ge 128\text{ MW}$ (`0x0800_0000`..`0x0FFF_FFFF`) cannot be mapped 1:1 via Zone 31 (which is strictly 27 bits wide); memory beyond 128 MW is addressed through **demand-paged virtual memory using the Page Hash Table (PHT)** in Zones 1..30.

---

## 4. Hardware Map Cache & Address Translation

To translate a virtual memory access:
1. **Physical & Unmapped Fast Path**:
   - If accessed via `dtp-physical-address`, translation is bypassed.
   - If in Zone 31 (VMA=PMA), the physical address is `VMA & 0x07FFFFFF`.
2. **On-Chip Map Cache**:
   - Ivory includes a hardware map cache (TLB) storing recently translated virtual page tags, physical page numbers (PPN), and permission bits.
   - On a map hit, the physical address is computed as `(PPN << 8) | Offset`.
3. **Map Cache Miss**:
   - A map cache miss triggers the hardware / on-chip microcode to search the **Page Hash Table (PHT)**.
   - The map cache is updated directly from the resident PHT entry using a write-through protocol.

---

## 5. The Page Hash Table (PHT)

The Page Hash Table is the memory-resident backing store for all resident page mappings in physical RAM.

### 5.1 Bucket & Entry Layout

- **Bucket Organization**:
  - The PHT is structured as a power-of-two number of **buckets**.
  - Each bucket contains **4 entries**.
  - Each entry consists of **2 words**: `PHT0` and `PHT1` (total of 8 words per bucket).
- **Target Density**: Maintained between **38% and 70%** (`physical_pages / pht_entries`).
- **PHT Base & Mask**:
  - Register `PHT Base` (`0o1007`) holds the physical memory base address of the PHT.
  - Register `PHT Mask` (`0o1010`) holds `(pht_buckets - 1) << 3`.

```text
PHT Bucket Layout (8 consecutive words):
+-------------------+-------------------+
| Entry 0: PHT0     | Entry 0: PHT1     |
+-------------------+-------------------+
| Entry 1: PHT0     | Entry 1: PHT1     |
+-------------------+-------------------+
| Entry 2: PHT0     | Entry 2: PHT1     |
+-------------------+-------------------+
| Entry 3: PHT0     | Entry 3: PHT1     |
+-------------------+-------------------+
```

### 5.2 Word Definitions: PHT0 and PHT1

#### `PHT0` Word (Lookup Key & Status):
- **Bits <31:8>**: **Virtual Page Number (VPN)**. A value of `-1` (`0x00FFFFFF`) marks a deleted/empty entry.
- **Bit <7>**: `FaultRequest`: Software-requested trap flag on access.
- **Bit <6>**: `EndCollisionChain`: Asserted (`1`) on the last entry of a bucket if no further collisions overflow into the rehash chain.
- **Bits <5:2>**: Ephemeral generation reference bits.
- **Bits <1:0>**: Page aging counter bits.

#### `PHT1` Word (Mapping & Protection):
- **Bits <31:8>**: **Physical Page Number (PPN)**.
- **Bits <7:0>**: Access attributes:
  - `WriteProtect`: Disallows write cycles.
  - `TransportTrap`: Generates GC transport trap on read.
  - `Modified`: Set when the page has been dirtied.
  - `Wired`: Prevents page eviction.

### 5.3 Hardware Hashbox Function

The initial bucket probe is computed by a specialized bit-shuffle-and-XOR hardware hashbox. It mixes quantum and zone address bits to eliminate clustering:

```text
HASH<3>  = VMA<12> XOR VMA<27>
HASH<4>  = VMA<11> XOR VMA<28>
HASH<5>  = VMA<10> XOR VMA<29>
HASH<6>  = VMA<9>  XOR VMA<30>
HASH<7>  = VMA<8>  XOR VMA<31>
HASH<8>  = VMA<13> XOR VMA<20>
HASH<9>  = VMA<14> XOR VMA<22>
HASH<10> = VMA<15> XOR VMA<21>
HASH<11> = VMA<16> XOR VMA<26>
HASH<12> = VMA<17> XOR VMA<25>
HASH<13> = VMA<18> XOR VMA<24>
HASH<14> = VMA<19> XOR VMA<23>
HASH<15> = VMA<12> XOR VMA<16>
HASH<16> = VMA<11> XOR VMA<17>
HASH<17> = VMA<10> XOR VMA<18>
HASH<18> = VMA<9>  XOR VMA<19>
HASH<19> = VMA<8>  XOR VMA<20>
HASH<20> = VMA<13> XOR VMA<25>
HASH<21> = VMA<14> XOR VMA<26>
HASH<22> = VMA<15> XOR VMA<27>
HASH<23> = VMA<21> XOR VMA<31>
HASH<24> = VMA<22> XOR VMA<30>
HASH<25> = VMA<23> XOR VMA<29>
```

The bucket byte offset is obtained by masking the hash output with `PHT-MASK`:
$$\text{Offset}_0 = \text{Hashbox}(\text{VPN}) \ \& \ \text{PHT-MASK}$$

### 5.4 PHT Rehash Sequence

If none of the 4 entries in the initial bucket match the VPN:
- If `EndCollisionChain == 1`, the page is not in physical memory $\rightarrow$ triggers **`PageNotResidentTrap`**.
- If `EndCollisionChain == 0`, the lookup continues by stepping a 32-bit linear congruential pseudo-random generator:
  $$x_{k+1} = (17 \cdot x_k + 1) \pmod{2^{32}}$$
  $$\text{Offset}_{k+1} = (x_{k+1} \ll 3) \ \& \ \text{PHT-MASK}$$
- Each probed bucket is scanned across its 4 entries. Every bucket in the hash table is guaranteed to be probed without looping.

---

## 6. Hardware Ivory vs. OpenGenera VLM Paging

| Architectural Property | Physical Ivory Hardware (Rev 0–4) | OpenGenera VLM (Rev 5 / `linux-vlm`) |
|:---|:---|:---|
| **Page Size** | **256 words** ($2^8$ words = 1,280 bytes) | **8,192 words** ($2^{13}$ words = 64 KiB) |
| **Page Offset** | Bits `<7:0>` | Bits `<12:0>` |
| **VPN Width** | 24 bits (`<31:8>`) | 19 bits (`<31:13>`) |
| **Paging Architecture** | Hardware PHT + Map Cache | Host OS Virtual Memory (`mmap`/VM) |
| **Address Translation** | On-chip hashbox + PHT walker | Linear host page table pointer array |
| **Boot Mechanism** | Cold reset executes Boot PROM at `0o777400100` | Unix process boots `.vlmf` world file |
| **Hardware I/O** | Dedicated physical controller chips (WD33C93, ESDI) | Host Unix system calls / RPC emulation |

> [!TIP]
> **Why VLM Uses 8,192 Words**:
> In 1993, when Symbolics designed the Virtual Lisp Machine for the 64-bit DEC Alpha AXP architecture running DEC OSF/1 (and later Linux), host memory management operated with 64 KiB pages (8,192 64-bit quadwords). By adjusting Ivory Rev 5's page size to 8,192 words, VLM mapped Genera pages 1:1 with host OS pages, enabling native MMU protection traps for GC barriers without emulating a software PHT.

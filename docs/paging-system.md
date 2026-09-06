# Symbolics Ivory Paging & Virtual Memory Architecture

This document specifies the virtual memory architecture, page translation hardware, Page Hash Table (PHT), Main Memory Page Table (MMPT), and address mapping structures of the Symbolics Ivory processor (I-Machine).

All structures and constants are derived from canonical Genera 8.3 sources:
- [`genera-original/sys.sct/i-sys/sysdef.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/sysdef.lisp) (`PHT0`, `PHT1`, `MMPT`, `SMPT`, `*PAGE-FAULT-TYPES*`, memory quanta)
- [`genera-original/sys.sct/i-sys/sysdf1.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/sysdf1.lisp) (PHT register pointers, BAR hash boxes, VMA=PMA layout)
- [`genera-original/sys.sct/sys/i-allocate.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/sys/i-allocate.lisp) (dynamic/ephemeral allocation and area descriptors)
- [`genera-original/sys.sct/sys2/memory-cold.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/sys2/memory-cold.lisp) (cold storage initialization and initial map setup)
- [`genera-original/sys.sct/sys2/storage-categories.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/sys2/storage-categories.lisp) (storage category definitions)

---

## 1. Architectural Address Space (4 Gigawords)

The Ivory processor provides a unified 32-bit address space. Every address references a **40-bit tagged word** (2-bit CDR code, 6-bit DTP tag, 32-bit payload).

The 4-gigaword ($2^{32}$) address space is divided into **32 zones** of **128 megawords** ($2^{27}$ words) each:

```text
 31            27 26                                   8 7            0
+----------------+--------------------------------------+--------------+
|  Zone Number   |      Virtual Page Number (VPN)       | Page Offset  |
|    (5 bits)    |         (19 bits / 24 bits VPN)      |   (8 bits)   |
+----------------+--------------------------------------+--------------+
```

| Zone | Octal Address Range | Designation | Functional Purpose |
|:---:|:---|:---|:---|
| **0** | `0o00000000000` .. `0o00777777777` | **Ephemeral Space** | Partitioned into 32 ephemeral GC levels. |
| **1 – 30** | `0o01000000000` .. `0o36777777777` | **Virtual Dynamic / Static Space** | Normal demand-paged Lisp object allocation. |
| **31** | `0o37000000000` .. `0o37777777777` | **Unmapped Space (VMA=PMA)** | High 128 MW mapped directly to low physical bus memory. |

```text
+-------------------------------------------------------------------------------+
| Zone 0 (128 MW) | Zones 1 - 30 (3,840 MW)                | Zone 31 (128 MW)   |
| Ephemeral GC    | Virtual Demand-Paged Dynamic / Static  | VMA=PMA (Physical) |
+-------------------------------------------------------------------------------+
0x00000000                                                 0xF8000000       0xFFFFFFFF
```

---

## 2. Page Structure: 256 Words per Page

Physical Ivory hardware (Revisions 0 through 4) pages virtual memory at **256 words per page** ($2^8$ words = 1,280 bytes of 40-bit tagged data):
- **Page Offset**: Bits `<7:0>` of the Virtual Memory Address (VMA).
- **Virtual Page Number (VPN)**: Bits `<31:8>` of the VMA (24 bits total), containing:
  - `Zone Number`: Bits `<31:27>` (5 bits).
  - `Page within Zone`: Bits `<26:8>` (19 bits = 524,288 pages per zone).

---

## 3. Zone 31 (VMA=PMA) 27-Bit Physical Window

Zone 31 (`0xF8000000` through `0xFFFFFFFF`, octal `0o37000000000` through `0o37777777777`) is the hardwired, unmapped direct physical memory window:
- When the processor accesses an address in Zone 31, the top 5 bits `<31:27>` are stripped to 0, emitting a 27-bit unmapped address onto the physical bus:
  $$\text{PMA} = \text{VMA} \ \& \ \mathtt{0x07FFFFFF}$$
- The 27-bit physical window allows addressing up to **128 MegaWords** of physical memory.

### 3.1 Zone 31 Sub-Allocations (from `sysdf1.lisp`)
- **Low 256 Kwords (`0xF8000000` .. `0xF803FFFF`)**: Reserved for FEP runtime and communications.
  - `0o001011000`..`0o001011004`: Boot ROM / FEP communication area.
- **High 128 Kwords (`0xFFFE0000` .. `0xFFFFFFFF`)**:
  - `0o777400000` .. `0o777577777` (64 KW): **Boot ROM** (EPROMs `115988` + `115989`, reset vector at `0o777400100`).
  - `0o777600000` .. `0o777777777` (64 KW): **I-Bus I/O & Device Registers**.
- **Main Motherboard RAM Boundary**:
  - On physical Merlin motherboards (XL1200 / XL1201 / UX1200) and MacIvory Model 3 coprocessors, contiguous RAM is configured up to **8 MegaWords** (`0x00000000` .. `0x007FFFFF`).
  - A 0.5 MW guard gap (`0x00800000` .. `0x0087FFFF`) precedes the video framebuffer and motherboard peripheral registers at `0x00880000` (`0o0042000000`).

---

## 4. Hardware Page Hash Table (PHT) Architecture

Virtual-to-physical address translation is performed through the **Page Hash Table (PHT)** located in physical memory, referenced by `%REGISTER-PHT-BASE` (`0o1007`) and masked by `%REGISTER-PHT-MASK` (`0o1010`).

### 4.1 PHT Bucket & Entry Layout
The PHT is organized as an array of buckets, where each bucket consists of **4 entries** (8 words total):
- Each entry is an 80-bit pair (two 40-bit tagged words):
  - **`PHT0` (Key Word)**: Holds the Virtual Page Number, collision chain flag, and paging status.
  - **`PHT1` (Value Word)**: Holds the Physical Page Number, memory protections, and GC reference masks.

#### PHT0 (Key Word) Fields (from `sysdef.lisp`)
```text
 39 38 37                                       8 7  6  5  4  3        0
+-----+------------------------------------------+--+--+-----+----------+
| CDR |        Virtual Page Number (VPN)         |FR|PD|spare|   Age    |
+-----+------------------------------------------+--+--+-----+----------+
```
- `%%PHT0-VPN` (24 bits, `<31:8>`): Virtual page described by this entry (or `%PHT0-INVALID-VPN` = all 1s if entry is free/empty).
- `%%PHT0-ZONE-NUM` (5 bits, `<31:27>`): Zone portion of the VPN.
- `%%PHT0-CHAIN` (1 bit, bit 38 / CDR `<0>`): `0` = keep searching (collision chain continues); `1` = end of collision chain.
- `%%PHT0-FAULT-REQUEST` (1 bit, `<7>`): Forces a page fault trap upon any attempt to load this entry into the map cache.
- `%%PHT0-PENDING` (1 bit, `<6>`): Set while the page is actively being swapped in from disk.
- `%%PHT0-AGE` / `%%PHT0-REFERENCE-BITS` (4 bits, `<3:0>`): Reference and aging counter, reset to 0 whenever loaded into the map cache.

#### PHT1 (Value Word) Fields (from `sysdef.lisp`)
```text
 39 38 37                                       8 7  6  5  4  3        0
+-----+------------------------------------------+--+--+--+--+----------+
| CDR |       Physical Page Number (PPN)         |M |WP|CI|TT| Eph Ref  |
+-----+------------------------------------------+--+--+--+--+----------+
```
- `%%PHT1-PPN` (24 bits, `<31:8>`): Physical page number corresponding to the VPN.
- `%%PHT1-MODIFIED` (1 bit, `<7>`): Page dirty bit (1 if page has been written).
- `%%PHT1-WRITE-PROTECT` (1 bit, `<6>`): Write protection bit (1 prevents writes, causes `%PAGE-WRITE-FAULT`).
- `%%PHT1-CACHE-INHIBIT` (1 bit, `<5>`): Disables caching in data cache for this page.
- `%%PHT1-TRANSPORT-TRAP` (1 bit, `<4>`): Enables GC transport traps for words on this page.
- `%%PHT1-EPHEMERAL-REFERENCE` (4 bits, `<3:0>`): Bitmask indicating which ephemeral generations are referenced by this page.

---

## 5. Hardware Address Translation Algorithm

When an instruction references a virtual memory address $\text{VMA}$:
1. **Map Cache Lookup**: Ivory first tests the on-chip hardware map cache (`%REGISTER-MAP-CACHE-CONTROL`). If hit, the PPN is produced in a single cycle.
2. **Hash Box Computation**: If map cache miss, the on-chip hash box generates a hash offset:
   $$\text{BucketOffset}_0 = \text{HashBox}(\text{VPN}) \ \& \ \mathtt{\%REGISTER-PHT-MASK}$$
   (Also readable directly through BAR hash registers `0o0007`, `0o0207`, `0o0407`, `0o0607`).
3. **Bucket Search**: The processor scans the 4 entries in the bucket:
   - If an entry matches `entry.VPN == VPN`, translation succeeds:
     - Check `entry.FAULT-REQUEST` $\rightarrow$ if set, trigger `%PAGE-FAULT-REQUESTED`.
     - Check write protection if store $\rightarrow$ if set, trigger `%PAGE-WRITE-FAULT`.
     - Load entry into hardware map cache; clear `PHT0.AGE` to 0.
   - If an entry is empty (`entry.VPN == %PHT0-INVALID-VPN`), or `entry.CHAIN == 1`, the chain ends:
     - Page is not resident in memory $\rightarrow$ trigger `%PAGE-PHT-MISS` trap.
4. **Rehash Loop**: If none of the 4 entries match and `entry.CHAIN == 0`:
   - Step linear congruential generator:
     $$x_{k+1} = (17 \cdot x_k + 1) \pmod{2^{32}}$$
     $$\text{BucketOffset}_{k+1} = (x_{k+1} \ll 3) \ \& \ \mathtt{\%REGISTER-PHT-MASK}$$
   - Scan the 4 entries of the new bucket. Loop until match or chain end (maximum collision limit `%PHT-COLLISION-COUNT-MAX` = 15).

---

## 6. Main Memory Page Table (MMPT) & Swap Management

The **Main Memory Page Table (MMPT)** describes every physical page frame in main memory. As defined in `sysdef.lisp`, it is structured as a two-dimensional table:
- Lower `%MMPT-X-BITS` (8 bits = 256 pages = 64K words) forms the $X$ subscript.
- Upper bits form the $Y$ subscript indexed into `MMPT-Y`. Each quantum represents 64K words (`%MAIN-MEMORY-MAP-QUANTUM-SIZE` = `0o200000`).

### 6.1 MMPT Word Format
- `%%MMPT-VPN` (24 bits, `<23:0>`): Virtual Page Number currently occupying this physical frame.
- `%%MMPT-STATUS` (4 bits, `<27:24>`): Frame operational status:
  - `0`: `%MMPT-STATUS-NORMAL` (Normal resident page)
  - `1`: `%MMPT-STATUS-FLUSHABLE` (Clean frame eligible for eviction)
  - `2`: `%MMPT-STATUS-PREFETCHED` (Prefetched page, not yet referenced)
  - `3`: `%MMPT-STATUS-PREFETCHED-MARK` (Prefetched; reference triggers further prefetching)
  - `4`: `%MMPT-STATUS-WIRED` (Wired into physical RAM; cannot be paged out)
  - `5`: `%MMPT-STATUS-WRITING` (Disk write actively in progress)
  - `6`: `%MMPT-STATUS-READING` (Disk read actively in progress)
  - `7`: `%MMPT-STATUS-DATA-ERROR` (Frame intact, page data corrupted)
  - `8`: `%MMPT-STATUS-FRAME-ERROR` (Physical RAM frame failed hardware testing)
  - `9`: `%MMPT-STATUS-PREPARING` (Active in frame allocation)
- `%%MMPT-WRITE-LOCK` (1 bit, `<28>`): Background disk write in progress.
- `%%MMPT-INVALID-VPN` (1 bit, `<29>`): `1` if VPN is invalid.
- `%%MMPT-FLUSHING` (1 bit, `<30>`): Flush-write in progress.
- `%%MMPT1-THREAD` (24 bits, `<23:0>`): Index of next frame in flushable queue.
- `%%MMPT1-WIRED-COUNT` (3 bits, `<26:24>`): Number of active lock requests holding the page wired in RAM.

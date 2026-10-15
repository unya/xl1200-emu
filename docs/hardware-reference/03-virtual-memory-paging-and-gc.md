# Volume 3: Virtual Memory, Page Hash Table (PHT), Map Cache & Garbage Collection

**Target Platforms:** Symbolics XL1200 / XL1201 Workstation & UX1200S VMEbus Coprocessor  
**Primary Ground-Truth Sources:**
- `I_Machine/I-Machine_Architecture_Specification.pdf` (Chapter 2: Memory System, pp. 80–94)
- `genera-original/sys.sct/i-sys/sysdef.lisp` (Lines 1630–1695: VMA/PHT/Map definitions)
- `genera-original/sys.sct/storage/i-storage-defs.lisp` & `genera-original/sys.sct/storage/storage.lisp`
- `genera-original/sys.sct/gc/igc.lisp` (Ivory Ephemeral Garbage Collector)

---

## 1. 32-Bit Virtual Address Space Hierarchy

Every pointer data type in Ivory contains a 32-bit **Virtual Memory Address (`VMA`)** in bits `<31:0>`, addressing $2^{32} = 4,294,967,296$ (4 GigaWords) of 40-bit memory. The 32-bit VMA is partitioned into hierarchical storage subdivisions (`sysdef.lisp:1630-1663`, `I-Machine Spec` p. 86):

```
 31        27 26             21 20               16 15                8 7                 0
+------------+-----------------+-------------------+-------------------+-------------------+
|    ZONE    | EPHEMERAL LEVEL |  QUANTUM IN LVL   |  PAGE IN QUANTUM  |  WORD IN PAGE     |
|    (5b)    |   (Zone 0: 6b)  |       (5b)        |       (8b)        |       (8b)        |
+------------+-----------------+-------------------+-------------------+-------------------+
 \____ _____/ \________________ __________________/ \________ ________/ \________ ________/
      V                        V                             V                   V
32 Zones (128 MW)   65,536 Quanta (64 KW each)        16,777,216 Pages     256 Words/Page
```

| Subdivision | Bit Field (`sysdef.lisp`) | Size in Words | Count in 32-Bit Space | Architectural Role |
| :--- | :--- | :--- | :--- | :--- |
| **Word in Page** | `%%Q-POINTER-WITHIN-PAGE = (byte 8 0)` (`<7:0>`) | $1$ word | 256 per page | Offset within a single virtual/physical page |
| **Virtual Page (`VPN`)** | `%%Q-PAGE-NUMBER = (byte 24. 8)` (`<31:8>`) | $2^8 = 256$ words (1,280 bytes) | $2^{24} = 16,777,216$ pages | Unit of PHT address translation, map caching, and protection |
| **Quantum** | `%%VMA-QUANTUM-NUMBER = (byte 16. 16.)` (`<31:16>`) | $2^{16} = 65,536$ words (256 pages) | $2^{16} = 65,536$ quanta | Unit of area allocation, disk swap partition mapping, and stack dumping |
| **Ephemeral Half-Level** | `%%VMA-EPHEMERAL-HALF-LEVEL = (byte 5 21.)` (`<25:21>`) | $2^{21} = 2,097,152$ words (32 quanta) | 32 half-levels (in Zone 0) | Unit of ephemeral garbage collection aging and oldspace tracking |
| **Zone** | `%%VMA-ZONE-NUMBER = (byte 5 27.)` (`<31:27>`) | $2^{27} = 134,217,728$ words (128 MW) | 32 zones (`0..31`) | Top-level virtual space partition and dynamic GC oldspace unit |

---

## 2. Special Virtual Zones & Unmapped Physical Windows

### 2.1 Zone 0: Ephemeral Space (`0x00000000`–`0x07FFFFFF`)
- **Zone Number**: `%EPHEMERAL-ZONE = 0` (`VMA<31:27> == 00000_2`).
- Newly allocated short-lived Lisp objects are created in Zone 0.
- Divided into **16 Ephemeral Levels**, each split into **2 Half-Levels** (`0..31` selected by `VMA<25:21>`).
- The hardware groups the 16 Ephemeral Levels into **5 Ephemeral Level Groups (`0..4`)** so each physical page in the PHT can track references to ephemeral objects using a 5-bit mask (`%%PHT1-EPHEMERAL-REFERENCE <26:22>`).

### 2.2 Zones 1..30: Paged Virtual Storage (`0x08000000`–`0xF7FFFFFF`)
- Mapped through the hardware Map Cache and Page Hash Table (PHT).
- Used for Dynamic spaces, Static areas, Wired Lisp areas, Copy space, and PHT/MMD tables.

### 2.3 Zone 31: Wired Unmapped `VMA=PMA` Space (`0xF8000000`–`0xFFFFFFFF`)
- **Zone Number**: `%WIRED-ZONE = 31` (`VMA<31:27> == 11111_2`, octal `#o37000000000`–`#o37777777777`).
- Any memory access to a VMA in Zone 31 **bypasses the map cache and PHT completely**, stripping the upper 5 bits (`<31:27>`) to zero to form a 27-bit Physical Memory Address (`PMA`):
  $$\text{PMA} = \text{VMA} \ \& \ \text{0x07FFFFFF}$$
- **Top 128 KWords Reserved in Zone 31 / 27-Bit Physical Space**:
  - **`0xF8000000`–`0xFFF7FFFF` (PMA `0x00000000`–`0x07F7FFFF`)**: Up to 127.875 MegaWords of physical RAM and low-address memory-mapped I/O (note: on Merlin-II XL1200/UX1200S hardware, contiguous main DRAM occupies `0x00000000`–`0x007FFFFF` [8 MegaWords], followed by a 0.5 MW guard gap and the monochrome console framebuffer at `0x00880000`).
  - **`0xFFF80000`–`0xFFF9FFFF` (PMA `0x07F80000`–`0x07F9FFFF`, octal `#o777400000`–`#o777577777`)**: 64 KWords of physical **FEP Boot PROM** (`115988` + `115989`), including the CPU Reset Vector at **`0xFFF80040` (PMA `#o777400100`, Even phase)**.
  - **`0xFFFA0000`–`0xFFFFFFFF` (PMA `0x07FA0000`–`0x07FFFFFF`, octal `#o777600000`–`#o777777777`)**: 64 KWords of **I-Bus On-Board I/O Registers** (`#xFFFE0000` Processor Config/Control/Memory Control, `#xFFFF0120` Console Shape).

### 2.4 `DTP-PHYSICAL-ADDRESS` (`#o40`)
- When a memory reference uses an address word whose tag is `DTP-PHYSICAL-ADDRESS` (`#o40`), the processor uses all **32 bits** of `VMA<31:0>` directly as the physical address (`PMA = VMA<31:0>`), bypassing Zone 31's 27-bit truncation as well as the map cache and PHT.
- Used by Genera device drivers to reach physical C-Bus/I/O addresses above 128 MW (`0x08000000`+), such as `#x09000000` (AIC-6250 SCSI), `#x0A000000` (Merlin C-Bus timers/interrupts), `#x0B000000` (WD33C93A SCSI), `#x0E000000` (MK48T02 NVRAM/TOD), `#x0F000000` (82586 Ethernet), and `#x20000000`–`#x3FFFFFFF` (VMEbus Master Windows).

---

## 3. Page Hash Table (PHT) Structure & Hardware Hash Box

Ivory replaces the two-table design of the 3600 (which used a prime-sized 1-word PHT plus a separate Main Memory Page Table) with a unified, power-of-two-sized **Page Hash Table (`PHT`)** residing in wired physical memory (addressed via Zone 31 in `%REGISTER-PHT-BASE`, `#o1007`).
- Each PHT entry is **2 words** (`PHT0` and `PHT1`), tagged as `DTP-FIXNUM` (`#o10`).
- Each hash **bucket** contains **4 entries** (**8 words** total), aligned on an 8-word boundary (`offset<2:0> == 000_2`).
- The PHT is sized to at least $2 \times$ the number of physical memory pages ($\le 50\%$ load factor). `%REGISTER-PHT-MASK` (`#o1010`) holds `(pht_size_in_words - 8)`, which has bits `<2:0> = 000_2`.

### 3.1 Two-Word PHT Entry Layout (`sysdef.lisp:1665-1691`)

#### Word 0 (`PHT0` — Virtual Tag & Bucket Chain State):
```
 31                                              8  7   6    5   4   3    2             0
+-------------------------------------------------+---+----+-------+----+----------------+
|           VIRTUAL-PAGE-NUMBER (VPN)             | 0 |FLT |  AGE  |END | COLLISION-CNT  |
|                    (24b)                        |   |REQ | (2b)  |CHN |      (3b)      |
+-------------------------------------------------+---+----+-------+----+----------------+
```

| Bit Field | Symbolic Name | Description |
| :--- | :--- | :--- |
| `<2:0>` | `%%PHT0-COLLISION-COUNT` | Number of entries that hashed to this bucket (`0..7`, saturated/tracked on only the first entry of a bucket or per-bucket) that overflowed into a rehash chain. |
| `<3>` | `%%PHT0-END-COLLISION-CHAIN` | `1` on the 4th entry of a bucket if `collision_count == 0` (terminates lookup on miss); `0` if rehash probing must continue. |
| `<5:4>` | `%%PHT0-AGE` | Page replacement aging counter (`0` = newly referenced; incremented by background page ager). |
| `<6>` | `%%PHT0-FAULT-REQUEST` | `1` to force a `%TRAP-VECTOR-PAGE-FAULT-REQUEST` (`#o0062`) even though VPN matches. |
| `<7>` | *(Unused)* | Reserved (`0`). |
| `<31:8>` | `%%PHT0-VIRTUAL-PAGE-NUMBER` | 24-bit `VPN` (`VMA<31:8>`). Unused/deleted entries have **`VPN = 0xFFFFFF` (`-1`)** (which is Zone 31 and can never be looked up in the PHT) and `FAULT-REQUEST = 1`. |

#### Word 1 (`PHT1` — Physical Page & Access/GC Attributes):
```
 31  30  29   28   27  26                 22 21                                         0
+------+----+----+----+---------------------+--------------------------------------------+
|  00  |TRNS| WR |MOD | EPHEMERAL-REFERENCE |        PHYSICAL-PAGE-NUMBER (PPN)          |
|      |TRAP|PROT|    |        (5b)         |                   (22b)                    |
+------+----+----+----+---------------------+--------------------------------------------+
```

| Bit Field | Symbolic Name | Description |
| :--- | :--- | :--- |
| `<21:0>` | `%%PHT1-PHYSICAL-PAGE-NUMBER` | 22-bit Physical Page Number (`PPN`, addressing up to $2^{22} \times 256 = 1\text{ GigaWord}$ physical space). |
| `<26:22>` | `%%PHT1-EPHEMERAL-REFERENCE` | 5-bit GC write-barrier summary mask: bit $g \in \{0..4\}$ is `1` if this page contains a pointer into Ephemeral Level Group $g$. |
| `<27>` | `%%PHT1-MODIFIED` | Dirty bit (`1` if page has been written since last disk save/flush). |
| `<28>` | `%%PHT1-WRITE-PROTECT` | `1` if page is read-only (writes trigger `%TRAP-VECTOR-PAGE-WRITE-FAULT`, `#o0063`). |
| `<29>` | `%%PHT1-TRANSPORT-TRAP` | `1` if GC read-barrier transport traps are enabled for words read from this page. |
| `<31:30>` | *(Unused)* | Reserved (`0`). |

### 3.2 Hardware `BAR-Hash-Box` XOR Equations (`%REGISTER-PHT-HASH-0..3`, `#o007`)

Reading `%REGISTER-PHT-HASH-k` (`#o007`, `#o207`, `#o407`, `#o607`) returns the output of the on-chip combinational XOR hash network applied to `BAR-k`'s 32-bit VMA (`I-Machine_Architecture_Specification.pdf` pp. 86–87). The output is pre-shifted left by 3 bits (`HASH<2:0> = 000_2`) so it can be bitwise-ANDed directly with `%REGISTER-PHT-MASK`:

$$\begin{aligned}
\text{HASH}\langle 2:0\rangle &= 000_2 \\
\text{HASH}\langle 3\rangle &= \text{VMA}\langle 12\rangle \oplus \text{VMA}\langle 27\rangle & \text{HASH}\langle 15\rangle &= \text{VMA}\langle 12\rangle \oplus \text{VMA}\langle 16\rangle \\
\text{HASH}\langle 4\rangle &= \text{VMA}\langle 11\rangle \oplus \text{VMA}\langle 28\rangle & \text{HASH}\langle 16\rangle &= \text{VMA}\langle 11\rangle \oplus \text{VMA}\langle 17\rangle \\
\text{HASH}\langle 5\rangle &= \text{VMA}\langle 10\rangle \oplus \text{VMA}\langle 29\rangle & \text{HASH}\langle 17\rangle &= \text{VMA}\langle 10\rangle \oplus \text{VMA}\langle 18\rangle \\
\text{HASH}\langle 6\rangle &= \text{VMA}\langle 9\rangle  \oplus \text{VMA}\langle 30\rangle & \text{HASH}\langle 18\rangle &= \text{VMA}\langle 9\rangle  \oplus \text{VMA}\langle 19\rangle \\
\text{HASH}\langle 7\rangle &= \text{VMA}\langle 8\rangle  \oplus \text{VMA}\langle 31\rangle & \text{HASH}\langle 19\rangle &= \text{VMA}\langle 8\rangle  \oplus \text{VMA}\langle 20\rangle \\
\text{HASH}\langle 8\rangle &= \text{VMA}\langle 13\rangle \oplus \text{VMA}\langle 20\rangle & \text{HASH}\langle 20\rangle &= \text{VMA}\langle 13\rangle \oplus \text{VMA}\langle 25\rangle \\
\text{HASH}\langle 9\rangle &= \text{VMA}\langle 14\rangle \oplus \text{VMA}\langle 22\rangle & \text{HASH}\langle 21\rangle &= \text{VMA}\langle 14\rangle \oplus \text{VMA}\langle 26\rangle \\
\text{HASH}\langle 10\rangle &= \text{VMA}\langle 15\rangle \oplus \text{VMA}\langle 21\rangle & \text{HASH}\langle 22\rangle &= \text{VMA}\langle 15\rangle \oplus \text{VMA}\langle 27\rangle \\
\text{HASH}\langle 11\rangle &= \text{VMA}\langle 16\rangle \oplus \text{VMA}\langle 26\rangle & \text{HASH}\langle 23\rangle &= \text{VMA}\langle 21\rangle \oplus \text{VMA}\langle 31\rangle \\
\text{HASH}\langle 12\rangle &= \text{VMA}\langle 17\rangle \oplus \text{VMA}\langle 25\rangle & \text{HASH}\langle 24\rangle &= \text{VMA}\langle 22\rangle \oplus \text{VMA}\langle 30\rangle \\
\text{HASH}\langle 13\rangle &= \text{VMA}\langle 18\rangle \oplus \text{VMA}\langle 24\rangle & \text{HASH}\langle 25\rangle &= \text{VMA}\langle 23\rangle \oplus \text{VMA}\langle 29\rangle \\
\text{HASH}\langle 14\rangle &= \text{VMA}\langle 19\rangle \oplus \text{VMA}\langle 23\rangle & \text{HASH}\langle 31:26\rangle &= 0
\end{aligned}$$

### 3.3 PHT Probe & Linear-Congruential Rehash Sequence

1. **Initial Bucket Probe**:
   $$\text{pht\_offset}_0 = \text{ivory\_pht\_hash}(\text{VMA}) \ \& \ \text{PHT\_MASK}$$
   Scan the 4 two-word entries at `PHT_BASE + pht_offset_0` (`i = 0..3`):
   - If `entry[i].pht0.vpn == VMA<31:8>`:
     - If `entry[i].pht0.fault_request == 0`: **Hit!** Return `(entry[i].pht0, entry[i].pht1)`.
     - If `entry[i].pht0.fault_request == 1`: Take `%TRAP-VECTOR-PAGE-FAULT-REQUEST` (`#o0062`).
   - After checking all 4 entries in the bucket, if `entry[3].pht0.end_collision_chain == 1`, the page is not in the PHT: take `%TRAP-VECTOR-PAGE-NOT-RESIDENT` (`#o0061`).
2. **Rehash Sequence (`pht-next`)**:
   If `entry[3].pht0.end_collision_chain == 0`, initialize the 32-bit state variable to `VPN = VMA<31:8>` and iterate:
   $$\text{state}_{k} = (17 \times \text{state}_{k-1} + 1) \bmod 2^{32} \quad (\text{with } \text{state}_0 = \text{VPN})$$
   $$\text{pht\_offset}_k = (\text{state}_k \ll 3) \ \& \ \text{PHT\_MASK}$$
   Probe the 4 entries at `PHT_BASE + pht_offset_k` using the same rules until the entry is found or a bucket with `end_collision_chain == 1` is reached.

---

## 4. On-Chip Map Cache & Exact Translation State Machine

The Ivory chip contains a direct-mapped **1,024-entry Map Cache** (TLB) indexed by virtual page bits `VMA<17:8>`. Each entry caches `VPN`, `PPN`, and the 8 access bits (`ephemeral_reference<4:0>`, `modified`, `write_protect`, `transport_trap`).

### 4.1 Complete Hardware Read Cycle Translation (`I-Machine Spec` p. 89)

```text
if VMA.data_type == DTP_PHYSICAL_ADDRESS (#o40):
    access_bits := (write_protect=0, transport_trap=0, modified=1, ephemeral_ref=0x1F)
    MD := PhysicalMemory[VMA<31:0>]
else if VMA<31:27> == 31 (Zone 31 VMA=PMA space):
    access_bits := (write_protect=0, transport_trap=0, modified=1, ephemeral_ref=0x1F)
    if StackCacheLowerBound <= VMA < StackCacheOverflowLimit:
        MD := StackCache[VMA<7:0>]
    else:
        MD := PhysicalMemory[VMA<26:0>]
else if MapCache[VMA<17:8>] matches VMA<31:8>:
    (PPN, access_bits) := MapCache[VMA<17:8>]
    if StackCacheLowerBound <= VMA < StackCacheOverflowLimit:
        MD := StackCache[VMA<7:0>]
    else:
        MD := PhysicalMemory[(PPN << 8) | VMA<7:0>]
else if PHT lookup for VMA<31:8> succeeds with fault_request == 0:
    if pht0.age != 0:
        rewrite PHT0 word in memory with age := 0
    load MapCache[VMA<17:8>] with (VPN, PPN, access_bits)
    increment %REGISTER-COUNT-MAP-RELOADS
    retry memory read cycle
else:
    take %TRAP-VECTOR-PAGE-NOT-RESIDENT (#o0061) or %TRAP-VECTOR-PAGE-FAULT-REQUEST (#o0062)
```

### 4.2 Complete Hardware Write Cycle Translation (`I-Machine Spec` p. 90)

```text
if VMA.data_type == DTP_PHYSICAL_ADDRESS (#o40):
    PhysicalMemory[VMA<31:0>] := MD
else if VMA<31:27> == 31 (Zone 31 VMA=PMA space):
    if StackCacheLowerBound <= VMA < StackCacheOverflowLimit:
        StackCache[VMA<7:0>] := MD
    PhysicalMemory[VMA<26:0>] := MD
else if MapCache[VMA<17:8>] matches VMA<31:8>:
    (PPN, access_bits) := MapCache[VMA<17:8>]
    if access_bits.write_protect == 1:
        take %TRAP-VECTOR-PAGE-WRITE-FAULT (#o0063)
    if access_bits.modified == 0 or
       (is_pointer_type(MD) and is_ephemeral_address(MD) and
        ((access_bits.ephemeral_ref >> ephemeral_level_group(MD)) & 1) == 0):
        invoke microcode PHT-update handler to set modified=1 and ephemeral_ref bit in PHT1 & MapCache
    if StackCacheLowerBound <= VMA < StackCacheOverflowLimit:
        StackCache[VMA<7:0>] := MD
    PhysicalMemory[(PPN << 8) | VMA<7:0>] := MD
else if PHT lookup for VMA<31:8> succeeds with fault_request == 0:
    if pht1.write_protect == 1:
        take %TRAP-VECTOR-PAGE-WRITE-FAULT (#o0063)
    update pht0.age := 0, pht1.modified := 1, and pht1.ephemeral_ref bit if MD points to Zone 0
    load MapCache[VMA<17:8>] with updated PHT entry
    retry memory write cycle
else:
    take %TRAP-VECTOR-PAGE-NOT-RESIDENT (#o0061) or %TRAP-VECTOR-PAGE-FAULT-REQUEST (#o0062)
```

---

## 5. On-Chip 128-Word Control Stack Cache

The Ivory chip contains a dedicated **128-word Control Stack Cache** indexed by `VMA<6:0>` (or `VMA<7:0>` modulo cache size, `I-Machine Spec` pp. 90–93):
- **`%REGISTER-STACK-CACHE-LOWER-BOUND` (`#o005`)**: Holds the lowest VMA currently resident in the stack cache (`DTP-LOCATIVE`).
- **`%REGISTER-STACK-CACHE-OVERFLOW-LIMIT` (`#o034`)**: Holds the upper bound VMA of the stack cache.
- **Shadowing Invariant**: Any memory read or write whose VMA satisfies:
  $$\text{STACK\_CACHE\_LOWER\_BOUND} \le \text{VMA} < \text{STACK\_CACHE\_OVERFLOW\_LIMIT}$$
  is satisfied directly from (or written through) the on-chip stack cache.
- **Overflow / Underflow Scrolling**:
  - When `SP` pushes past `%REGISTER-STACK-CACHE-OVERFLOW-LIMIT`, microcode dumps `%REGISTER-STACK-CACHE-DUMP-QUANTUM` (`#o1031`, typically 16 or 32) words from the bottom of the stack cache to main memory using `raw-write` cycles, and advances both `LOWER-BOUND` and `OVERFLOW-LIMIT` upward by `DUMP-QUANTUM`.
  - When a function return pops `FP` below `%REGISTER-STACK-CACHE-LOWER-BOUND`, microcode reloads words from main memory into the stack cache using `raw-read` cycles and lowers `LOWER-BOUND` and `OVERFLOW-LIMIT`.

---

## 6. Hardware-Assisted Garbage Collection Barriers (`gc/igc.lisp`)

Ivory provides three concurrent hardware mechanisms for Ephemeral and Dynamic Garbage Collection:

1. **Oldspace Membership Registers (`#o016` and `#o017`)**:
   - **`%REGISTER-EPHEMERAL-OLDSPACE-REGISTER` (`#o016`)**: 32-bit bitmask. Bit $k \in \{0..31\}$ is `1` if Ephemeral Half-Level $k$ (in Zone 0, `VMA<25:21> == k`) is currently condemned as oldspace.
   - **`%REGISTER-ZONE-OLDSPACE-REGISTER` (`#o017`)**: 32-bit bitmask. Bit $z \in \{0..31\}$ is `1` if Zone $z$ (`VMA<31:27> == z`) is currently condemned as oldspace (Note: when bit 0 is `1`, `%REGISTER-EPHEMERAL-OLDSPACE-REGISTER` refines which half-levels in Zone 0 are actually oldspace).
2. **Hardware Read Barrier (Transport Traps)**:
   - On every memory cycle marked `trnspt` in Table 13 (`data-read`, `bind-read`, `header-read`, `scavenge`), if the read word `MD` has a pointer data type (`pointer-type?`), the hardware checks in parallel whether `MD.pointer` falls in an oldspace zone/half-level.
   - If `MD.pointer` is in oldspace **and** the page from which `MD` was read has `%%PHT1-TRANSPORT-TRAP == 1`, the processor takes a **Transport Pre-Trap** (`#o0070`..`#o0077`) to evacuate the target object to newspace, replace the oldspace copy with `DTP-GC-FORWARD` (`#o45`), update the reference in memory, and resume the instruction.
3. **Hardware Write Barrier (Ephemeral Reference Tracking)**:
   - On every memory write (including `raw-write`), if the word `MD` being written has a pointer data type pointing into Ephemeral Space (`Zone 0`), the hardware computes its Ephemeral Level Group $g \in \{0..4\}$ and ensures bit $g$ of `%%PHT1-EPHEMERAL-REFERENCE <26:22>` is set to `1` in both the Map Cache and the PHT.
   - Consequently, during an ephemeral GC of level group $g$, the scavenger only needs to scan physical pages whose PHT entry has bit $g$ set in `%%PHT1-EPHEMERAL-REFERENCE`.

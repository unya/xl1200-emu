# Milestone 4 Explorer 2 Report: Full System Integration, Bus Routing & Standalone CLI

**Author**: Milestone 4 Explorer 2 (Technical Explorer)  
**Date**: 2026-09-05  
**Target Subsystems**: `crates/xl1200-emu/src/main.rs`, `crates/xl1200-emu/src/bus.rs`, `crates/xl1200-emu/src/hw/`, `crates/ivory-disk/`

---

## 1. Executive Summary

This report delivers the architectural design, hardware interconnect assembly, command-line interface specification, and virtual boot disk generation workflow for the standalone **Symbolics Ivory XL1200 / NXP1000** hardware platform emulator in Milestone 4.

### Core Discoveries & Design Achievements
1. **Unified Motherboard Interconnect (`HardwareManager`)**: All motherboard hardware modules developed in Milestones 2 and 3 (`Wd33c93Controller`, `MerlinEsdiStub`, `MerlinIBusCsr`, `MerlinFramebuffer`, `ConsoleSlbQueue`, `SymbolicsKeyboardMatrix`, `Z8530Uart`, `Domino8032Controller`) are already encapsulated inside `HardwareManager` with interior mutability (`RefCell` / `Cell`). `SystemBus::with_hardware(rom, hw)` decodes physical addresses in Zone 31 (PMA `0x0088_0000`..=`0x008A_7FFF` and `0x0A00_0000`), giving discrete peripheral registers priority over the video framebuffer raster window.
2. **RAM PMA vs. Zone 31 VMA Normalization Hazard**: In `crates/xl1200-emu/src/bus.rs:99`, RAM lookup currently queries `self.ram.get(&addr.as_u32())` rather than normalized PMA. Because the Western Digital WD33C93 DMA transfers virtual disk sectors directly into physical memory addresses (`PMA = dest_addr`), guest CPU reads via Zone 31 VMA (`0xF800_0000 | PMA`) will miss RAM contents unless normalized PMA lookup `self.ram.get(&pma)` is enforced. A seamless fix is specified herein.
3. **Dual-Platform CLI in `crates/xl1200-emu/src/main.rs`**: The current CLI entrypoint only wires life support for coprocessor personalities (`--macivory` / `--ux1200`). We specify a unified `clap` argument schema featuring `--rom`, `--disk`, `--machine <xl1200|nxp1000>`, `--debug-switch <on|off>`, `--serial <stdio|pty|none>`, `--max-cycles <N>`, and `--trace [INTERVAL]`. Standalone mode cleanly initializes `HardwareManager`, attaches disk and serial backends, sets the Domino debug switch, and runs the CPU past reset vector `0o777400100`.
4. **Authentic Boot Disk Pipeline with `ivory-disk`**: A complete, repeatable 4-step workflow formats a 500 MB virtual disk image with 1,280-byte sector geometry, packages authentic `IFEP-Kernel` (49,019 words, 195 blocks) under entry vector `0o777550473`, writes Sector 0 `"LABL"` volume header, and verifies 100% bitwise roundtrip fidelity.

---

## 2. System Hardware Assembly & Interconnect Architecture (`xl1200-emu`)

### 2.1 Hardware Component Map
The standalone XL1200/NXP1000 system is assembled in host memory as shown below:

```
+-------------------------------------------------------------------------------+
|                                SystemBus                                      |
|                                                                               |
|  +---------------------------+  +------------------------------------------+  |
|  |   Boot ROM (RomImage)     |  |       Physical RAM (HashMap<u32, Word>)  |  |
|  |  0o777400000 - 0o777577777|  |  Scratch Stack: 0o000020000              |  |
|  |  26,214 words (128 KiB)   |  |  Binding Stack: 0o000030000              |  |
|  |  Reset: 0o777425542 (Even)|  |  Binding Limit: 0o000040000              |  |
|  +---------------------------+  |  SCSI DMA Target: 0x00010000+            |  |
|                                 +------------------------------------------+  |
|                                                                               |
|  +-------------------------------------------------------------------------+  |
|  |                      HardwareManager (Zone 31 PMA)                      |  |
|  |                                                                         |  |
|  |  [0x0088_4001] WD33C93 SASR <--------+                                  |  |
|  |  [0x0088_0600] WD33C93 SCMD <---+    | (SCSI Status & Command Registers)|  |
|  |  [0x0088_A0E8] Merlin SCSI DMA   |    |                                  |  |
|  |  [0x0088_FF86] Merlin Int Ack    |    +---> Attached Virtual Disk Image  |  |
|  |  [0x0088_0036] Merlin I-Bus CSR  |          (1280-byte sectors, FEP FS)  |  |
|  |  [0x0088_C0E8] Merlin ESDI Stub  |                                       |  |
|  |  [0x0088_0020] Console SLB Port  |                                       |  |
|  |  [0x0088_0200..=0203] Z8530 UART +-------> Serial Backend (stdio/pty)   |  |
|  |  [0x0A00_0000] Domino 8032 Reset/Eco +---> Debug Switch (On/Off)        |  |
|  |  [0x0088_0000..=8A7FFF] Merlin Framebuffer (1280x1024 1-bit video)      |  |
|  +-------------------------------------------------------------------------+  |
+-------------------------------------------------------------------------------+
```

### 2.2 Subsystem Breakdown & Physical Addresses
All peripheral controllers are located in `crates/xl1200-emu/src/hw/`:

| Subsystem | Module | Physical Address (PMA) | Zone 31 VMA | Function & Behavior |
|---|---|---|---|---|
| **SCSI SASR** | `scsi_wd33c93.rs` | `0x0088_4001` | `0xF888_4001` | SCSI Address & Status Register (ASR). Latches register pointer `<4:0>`. Returns `asr::INT \| asr::DBR` on reset. |
| **SCSI SCMD** | `scsi_wd33c93.rs` | `0x0088_0600` | `0xF888_0600` | SCSI Command & Data Register. Reads internal registers; writing reg `0x19` triggers CDB execution. Reading status (`0x18`/`0x17`) clears interrupt. |
| **SCSI DMA** | `scsi_wd33c93.rs` | `0x0088_A0E8` | `0xF888_A0E8` | Merlin SCSI DMA Control Register. Writing byte count triggers FIFO transfer to RAM at destination address. |
| **Merlin Int Ack** | `scsi_wd33c93.rs` | `0x0088_FF86` | `0xF888_FF86` | Write-only interrupt acknowledge strobe. Clears motherboard interrupt line (`interrupt_pending = false`). |
| **Merlin I-Bus CSR**| `ibus.rs` | `0x0088_0036` | `0xF888_0036` | Motherboard I-Bus Control & Status Register. Reports clock frequency (20 MHz) and parity modes (`0x0000_0003`). |
| **Merlin ESDI Stub**| `esdi_stub.rs` | `0x0088_C0E8` | `0xF888_C0E8` | Clean register stub. Always reports ready/idle (`0x0000_0001`), allowing FEP bootloader probing to safely advance to SCSI. |
| **Console SLB** | `console_slb.rs` | `0x0088_0020` | `0xF888_0020` | Synchronous Line Board 16-bit packet queue (`%TYPE-KEY-DOWN`, `%TYPE-KEY-UP`, `%TYPE-MOUSE-MOVE`). Writing 0 clears queue. |
| **Keyboard Matrix**| `symbolics_keyboard.rs`| Internal to SLB | N/A | Authentic 128-bit physical keyboard shift-register matrix with latching switches (Caps Lock, Mode Lock). |
| **Z8530 UART** | `uart_z8530.rs` | `0x0088_0200`..=`0203` | `0xF888_0200`..=`0203`| Zilog Z8530 SCC: Channel A Control (`0200`), Data (`0201`), Channel B Control (`0202`), Data (`0203`). 9600 8N1, TC=14. |
| **Domino 8032** | `domino_8032.rs` | `0x0A00_0000` / `0x0088_0036` | `0xFA00_0000` | Intel 8032 microcontroller, 2-position Debug Switch (`Normal`/`Debug`), calendar clock, NXP1000 headless console. |
| **Merlin Framebuffer**| `framebuffer.rs` | `0x0088_0000`..=`0x008A_7FFF`| `0xF888_0000`.. | 1280×1024 1-bit video memory (160 pages, 40 words/line, 163,840 bytes). Precedence given to discrete registers. |

### 2.3 Guest Physical RAM & Addressing Transparency Hazard Analysis

#### The Problem
In `crates/xl1200-emu/src/bus.rs`:
```rust
pub fn read_word(&self, addr: Address) -> Word {
    let pma = self.normalize_pma(addr);

    // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
    if let Some(hw) = &self.hw {
        if let Some(word) = hw.read_word(pma) {
            return word;
        }
    }

    // 2. Check RAM space first (BUG: uses raw unnormalized addr)
    if let Some(&word) = self.ram.get(&addr.as_u32()) {
        return word;
    }
    ...
}
```
And in `write_word`:
```rust
pub fn write_word(&mut self, addr: Address, word: Word) {
    let pma = self.normalize_pma(addr);

    if let Some(hw) = &self.hw {
        if hw.is_hardware_address(pma) {
            hw.write_word(pma, word, &mut self.ram);
            return;
        }
    }
    ...
    self.ram.insert(addr.as_u32(), word); // BUG: inserts unnormalized addr
}
```

#### Why This Breaks Standalone SCSI Boot
1. When the FEP bootloader executes SCSI read operations, the WD33C93 DMA engine transfers disk sectors into physical memory:
   ```rust
   // crates/xl1200-emu/src/hw/scsi_wd33c93.rs:385
   let target = dest_addr + (i as u32);
   ram.insert(target.as_u32(), Word::new(CdrCode::Next, DataType::Fixnum, val));
   ```
   Here, `dest_addr` is a physical memory address (e.g., `0x0001_0000`). The entries in `self.ram` are keyed by physical PMA (`0x0001_0000`).
2. Later, when the CPU accesses that loaded buffer or executes code transferred there, it executes under Zone 31 addressing where $VMA = PMA$ with the upper 5 bits set: `VMA = 0xF801_0000`.
3. `bus.read_word(Address(0xF801_0000))` checks hardware registers (which miss), then calls `self.ram.get(&0xF801_0000)`. Because the DMA engine inserted the data at key `0x0001_0000`, the lookup returns `Null`!
4. Furthermore, writes to RAM from Zone 31 addresses insert keys at `0xF8xx_xxxx`, decoupling physical writes from virtual reads.

#### The Recommended Fix in `bus.rs`
Normalizing addresses for RAM storage and lookup eliminates the address disparity:
```rust
// Read word: check raw address first, then normalized PMA fallback
if let Some(&word) = self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma)) {
    return word;
}

// Write word: store by normalized PMA for all non-ROM addresses
let storage_key = if addr.is_boot_rom() { addr.as_u32() } else { pma };
self.ram.insert(storage_key, word);
```

### 2.4 Virtual Disk Attachment Pipeline
`SystemBus` exposes a typed disk attachment method:
```rust
pub fn attach_disk<D: crate::hw::ScsiBlockDevice + 'static>(&self, disk: D) {
    if let Some(hw) = &self.hw {
        hw.attach_disk(disk);
    }
}
```
`RawImageBlockDevice` in `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` implements `ScsiBlockDevice`:
```rust
let disk_bytes = std::fs::read(&disk_path)?;
let disk = RawImageBlockDevice::new(disk_bytes);
bus.attach_disk(disk);
```
When SCSI CDBs `READ(6)` or `READ(10)` are executed, `Wd33c93Controller` extracts sector indices (`dpn`), reads 1,280-byte buffers from `attached_disk`, fills `data_fifo`, asserts `ASR.INT`, and transfers the sectors into guest RAM on DMA activation.

---

## 3. Standalone CLI Options & Runtime Architecture (`crates/xl1200-emu/src/main.rs`)

### 3.1 CLI Arguments Design (using `clap`)

The argument struct in `crates/xl1200-emu/src/main.rs` should be expanded to cleanly support both coprocessor mode and standalone XL1200/NXP1000 execution:

```rust
#[derive(Parser, Debug)]
#[command(author, version, about = "Symbolics Ivory XL1200 / NXP1000 Hardware Platform Emulator")]
struct Args {
    /// Target machine platform: "xl1200", "nxp1000", "macivory", or "ux1200"
    #[arg(short = 'm', long, default_value = "xl1200", alias = "model")]
    machine: String,

    /// Shortcut flag to select MacIvory coprocessor mode
    #[arg(long)]
    macivory: bool,

    /// Shortcut flag to select UX1200 (Solstice / Unix) coprocessor mode
    #[arg(long)]
    ux1200: bool,

    /// Path to boot ROM dump file (defaults: fep330/rom.dump for standalone, Device-PROM for coprocessor)
    #[arg(short, long)]
    rom: Option<PathBuf>,

    /// Path to virtual disk image file (e.g. formatted with ivory-disk)
    #[arg(short, long)]
    disk: Option<PathBuf>,

    /// NXP1000 front-panel Debug Switch: "on" (interactive console) or "off" (unattended reboot)
    #[arg(long, default_value = "on", value_parser = ["on", "off", "debug", "normal"])]
    debug_switch: String,

    /// Serial UART Channel A host backend: "stdio", "pty", or "none"
    #[arg(long, default_value = "stdio", value_parser = ["stdio", "pty", "none"])]
    serial: String,

    /// Maximum CPU execution cycles before pausing/halting
    #[arg(long)]
    max_cycles: Option<u64>,

    /// Number of instruction halfwords to step in batch mode
    #[arg(short = 's', long)]
    steps: Option<usize>,

    /// Execution trace logging with optional cycle interval N (default: 1 if flag present)
    #[arg(short = 't', long, num_args = 0..=1, default_missing_value = "1")]
    trace: Option<usize>,

    /// Output trace log to file
    #[arg(long)]
    trace_file: Option<PathBuf>,

    /// Launch interactive debugger REPL
    #[arg(short = 'i', long)]
    interactive: bool,

    /// Drop into interactive debugger REPL if interrupted by Ctrl-C
    #[arg(long)]
    repl_on_interrupt: bool,

    /// Restore emulator state from a JSON snapshot file
    #[arg(long)]
    restore: Option<PathBuf>,

    /// Save state snapshot on exit or after batch execution
    #[arg(long)]
    save_on_exit: Option<PathBuf>,

    /// Initial breakpoint address(es) (e.g. 0o777400100)
    #[arg(short = 'b', long, value_delimiter = ',')]
    breakpoints: Vec<String>,

    /// Enable SDL3 graphical window
    #[arg(long)]
    gui: bool,

    /// Force headless mode (disable SDL3 graphical window)
    #[arg(long)]
    no_gui: bool,

    /// Path to IFEP kernel binary (for MacIvory chunk feeder)
    #[arg(long)]
    kernel: Option<PathBuf>,

    /// Path to host filesystem root directory (for MacIvory HostFileChannel)
    #[arg(long)]
    hostfs: Option<PathBuf>,

    /// Automatically inject a command string followed by Return (for MacIvory)
    #[arg(long)]
    send_command: Option<String>,
}
```

### 3.2 Machine Personality Dispatch

`main.rs` determines the operational mode:
```rust
let is_macivory = args.macivory || args.machine.to_lowercase() == "macivory";
let is_ux1200 = args.ux1200 || args.machine.to_lowercase() == "ux1200";
let is_coprocessor = is_macivory || is_ux1200;
let is_nxp1000 = args.machine.to_lowercase() == "nxp1000";
let is_xl1200 = !is_coprocessor && !is_nxp1000;
```

#### Default Boot ROM Selection
- **Coprocessor Mode (`macivory` / `ux1200`)**: Defaults to `docs/reference/macivory/fep/Device-PROM` (17,120 words). Reset vector `0o777400100` jumps directly to `0o777550473`.
- **Standalone Mode (`xl1200` / `nxp1000`)**: Defaults to `ivory-fep-roms/fep330/rom.dump` (26,214 words). Reset vector `0o777400100` undergoes bus byte-swapping (`0x622b` -> `0x2b62`), jumping to `0o777425542`.

### 3.3 Standalone Hardware Assembly Implementation in `main.rs`

For standalone hardware (`xl1200` and `nxp1000`), the hardware assembly code:

```rust
if !is_coprocessor {
    println!("[*] Assembling standalone hardware motherboard interconnect...");
    let hw = HardwareManager::new();

    // 1. Configure NXP1000 / Domino Debug Switch
    let debug_pos = match args.debug_switch.to_lowercase().as_str() {
        "on" | "debug" => DebugSwitchPosition::Debug,
        _ => DebugSwitchPosition::Normal,
    };
    hw.domino.borrow_mut().console.debug_switch = debug_pos;
    println!("[*] Domino Debug Switch set to: {:?}", debug_pos);

    // 2. Configure Serial UART Channel A Host Backend
    match args.serial.to_lowercase().as_str() {
        "stdio" => {
            println!("[*] Wiring UART Channel A to host standard I/O (stdio)");
            hw.uart.borrow_mut().channel_a.set_backend(Box::new(StdioSerialBackend));
        }
        "pty" => {
            eprintln!("[*] PTY serial backend requested; operating via stdio fallback stream");
            hw.uart.borrow_mut().channel_a.set_backend(Box::new(StdioSerialBackend));
        }
        "none" => {
            println!("[*] UART Channel A connected to Null backend (output discarded)");
            hw.uart.borrow_mut().channel_a.set_backend(Box::new(NullSerialBackend));
        }
        _ => {}
    }

    // 3. Attach Virtual Disk Image if specified
    if let Some(disk_path) = &args.disk {
        println!("[*] Attaching virtual disk image from: {}", disk_path.display());
        let disk_bytes = std::fs::read(disk_path)
            .with_context(|| format!("Failed to read disk image from {}", disk_path.display()))?;
        println!("    Disk size: {} bytes ({} sectors)", disk_bytes.len(), disk_bytes.len() / 1280);
        let disk = RawImageBlockDevice::new(disk_bytes);
        hw.attach_disk(disk);
    } else {
        println!("[*] No virtual disk specified; SCSI bus initialized with empty bus slots");
    }

    let bus = SystemBus::with_hardware(rom, hw);
    dbg = Debugger::new(bus);
    dbg.cpu.reset_with_bus(&dbg.bus);
}
```

### 3.4 Standalone Stepping Loop Architecture

In standalone execution, the loop does not wait on `dbg.life_support`. Instead, it drives the CPU until:
1. `max_cycles` is reached: `dbg.cpu.state.cycle_count >= limit`.
2. `steps` is reached: `step_count >= max_steps`.
3. CPU halts: `dbg.cpu.state.halted == true`.
4. User interrupts via Ctrl-C: `dbg.is_interrupted()`.
5. Breakpoint is hit.

```rust
let max_cycles_limit = args.max_cycles;
let step_limit = args.steps;
let mut step_count: usize = 0;

loop {
    if dbg.is_interrupted() {
        dbg.clear_interrupt();
        println!("\n[*] Execution interrupted by user at cycle {}, PC={}", 
                 dbg.cpu.state.cycle_count, dbg.cpu.state.pc);
        break;
    }

    if let Some(limit) = max_cycles_limit {
        if dbg.cpu.state.cycle_count >= limit {
            println!("[*] Reached max cycle limit ({} cycles). Pausing execution.", limit);
            break;
        }
    }

    if let Some(limit) = step_limit {
        if step_count >= limit {
            println!("[*] Reached step limit ({} steps). Pausing execution.", limit);
            break;
        }
    }

    match dbg.step_instruction() {
        Ok(hit_bp) => {
            if hit_bp {
                println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
                break;
            }
        }
        Err(e) => {
            if dbg.cpu.state.halted {
                println!("[*] CPU halted at cycle {}: {}", dbg.cpu.state.cycle_count, e);
                break;
            }
            return Err(anyhow::anyhow!("CPU execution error at cycle {}: {}", 
                                       dbg.cpu.state.cycle_count, e));
        }
    }

    if dbg.cpu.state.halted {
        println!("[*] CPU halted at cycle {}, PC={}", 
                 dbg.cpu.state.cycle_count, dbg.cpu.state.pc);
        break;
    }

    step_count += 1;
}
```

### 3.5 Execution Trace Interval Implementation

To support `--trace <N>` without overwhelming terminal output:
```rust
if let Some(interval) = args.trace {
    dbg.tracer.enabled = true;
    // In dbg.step_instruction():
    // Only invoke tracer if (cycle_count % interval == 0) or interval == 1
}
```

---

## 4. Boot Disk Generation Workflow with `ivory-disk`

`ivory-disk` (located in `crates/ivory-disk/`) provides a complete suite of tools to create, populate, and verify virtual disks for the Western Digital WD33C93 SCSI controller.

### 4.1 Disk Architecture & Invariants
- **Sector Geometry**: 1 Ivory Page = 1,280 bytes = 320 32-bit words = 256 Ivory 40-bit words.
- **Sector 0 (`DiskLabel`)**: Starts with `"LABL"` (`0x4C41424C`), pack name (e.g. `"FEP0"`), `bytes_per_sector = 1280`, root directory DPN, free pages DPN, and default kernel pathname `">I330-KERNEL.FEP.1"`.
- **Block Structure (`FepBlockHeader`)**: Every file block begins with a 20-byte header containing `"FEPF"` (`0x46455046`), sequence number ($0 \dots N-1$), and two checkwords. Payload space per block is $1,280 - 20 = 1,260$ bytes.
- **Kernel Image**: `docs/reference/macivory/fep/IFEP-Kernel` contains 49,019 5-byte words (245,095 payload bytes). Packaging this file requires $\lceil 245,095 / 1,260 \rceil = 195$ contiguous blocks.

### 4.2 End-to-End CLI Formatting & Installation Workflow

A complete virtual boot disk can be generated using the following reproducible commands:

#### Step 1: Format a New Virtual Disk Image
```bash
nix develop --command cargo run --bin ivory-disk -- format \
  --image /home/pl/projects/ivory/fep_disk.img \
  --size-mb 500 \
  --pack-name FEP0 \
  --sector-size 1280
```
*Output*:
- Formats `fep_disk.img` (524,288,000 bytes = 409,600 sectors).
- Initializes Sector 0 `DiskLabel`.
- Pre-allocates `>ROOT-DIRECTORY.DIR.1`, `>FREE-PAGES.FEP.1`, `>BAD-BLOCKS.FEP.1`, and `>SEQUENCE-NUMBER.FEP.1`.

#### Step 2: Package and Install `IFEP-Kernel`
```bash
nix develop --command cargo run --bin ivory-disk -- add-kernel \
  --image /home/pl/projects/ivory/fep_disk.img \
  --kernel /home/pl/projects/ivory/docs/reference/macivory/fep/IFEP-Kernel \
  --target-name I330-KERNEL.FEP.1 \
  --set-default
```
*Output*:
- Validates `"IFEP promH"` header and cold-boot entry vector `0o777550473` at word offset 36,443.
- Allocates 195 blocks from `>FREE-PAGES.FEP.1`.
- Writes 195 `"FEPF"` blocks with checkwords.
- Creates directory entry `>I330-KERNEL.FEP.1` with extent map `(195 blocks, start_dpn)`.
- Updates `DiskLabel` default boot kernel pointer to `">I330-KERNEL.FEP.1"`.

#### Step 3: (Optional) Add Boot Script (`HELLO.BOOT.1`)
```bash
nix develop --command cargo run --bin ivory-disk -- add-file \
  --image /home/pl/projects/ivory/fep_disk.img \
  --local-file /home/pl/projects/ivory/docs/reference/macivory/substrate/hello.boot \
  --target-name HELLO.BOOT.1 \
  --type BOOT
```

#### Step 4: Verify Filesystem Integrity & Kernel Bootability
```bash
nix develop --command cargo run --bin ivory-disk -- verify \
  --image /home/pl/projects/ivory/fep_disk.img \
  --verbose
```
*Verifies*:
1. Volume header magic `"LABL"` and sector geometry.
2. Root directory entry structure and extent maps.
3. Checkword integrity across all 195 kernel blocks.
4. Extent overlap and free page map consistency.
5. Bitwise round-trip parity of `IFEP-Kernel` and cold-boot entry vector `0o777550473`.

#### Step 5: List Directory Contents
```bash
nix develop --command cargo run --bin ivory-disk -- ls \
  --image /home/pl/projects/ivory/fep_disk.img \
  --verbose
```

---

## 5. Proposed Code Modifications & Implementation Blueprint

### 5.1 `crates/xl1200-emu/src/bus.rs` Modifications

#### Edit 1: Address Normalization for Physical RAM Reads and Writes
In `crates/xl1200-emu/src/bus.rs`, lines 88–135:

```rust
<<<<
    /// Read a 40-bit word from the bus at specified physical address.
    pub fn read_word(&self, addr: Address) -> Word {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if let Some(word) = hw.read_word(pma) {
                return word;
            }
        }

        // 2. Check RAM space first (allows RAM overrides and MacIvory writable BootROM)
        if let Some(&word) = self.ram.get(&addr.as_u32()) {
            return word;
        }

        // 3. Check Boot ROM space
        if addr.is_boot_rom() {
            if let Some(word) = self.rom.read_word(addr) {
                return word;
            }
        }

        // Default: uninitialized memory returns Null
        Word::new(CdrCode::Next, DataType::Null, 0)
    }

    /// Write a 40-bit word to the bus at specified physical address.
    pub fn write_word(&mut self, addr: Address, word: Word) {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if hw.is_hardware_address(pma) {
                hw.write_word(pma, word, &mut self.ram);
                return;
            }
        }

        if addr.is_boot_rom() && !self.allow_rom_writes {
            // Writes to ROM ignored or trigger bus exception on real hardware
            tracing::warn!("Write to read-only boot ROM at {}", addr);
            return;
        }
        self.ram.insert(addr.as_u32(), word);
    }
====
    /// Read a 40-bit word from the bus at specified physical address.
    pub fn read_word(&self, addr: Address) -> Word {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if let Some(word) = hw.read_word(pma) {
                return word;
            }
        }

        // 2. Check RAM space (transparently matching raw address or normalized PMA)
        if let Some(&word) = self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma)) {
            return word;
        }

        // 3. Check Boot ROM space
        if addr.is_boot_rom() {
            if let Some(word) = self.rom.read_word(addr) {
                return word;
            }
        }

        // Default: uninitialized memory returns Null
        Word::new(CdrCode::Next, DataType::Null, 0)
    }

    /// Write a 40-bit word to the bus at specified physical address.
    pub fn write_word(&mut self, addr: Address, word: Word) {
        let pma = self.normalize_pma(addr);

        // 1. Check Motherboard Hardware Registers (Zone 31 PMA)
        if let Some(hw) = &self.hw {
            if hw.is_hardware_address(pma) {
                hw.write_word(pma, word, &mut self.ram);
                return;
            }
        }

        if addr.is_boot_rom() && !self.allow_rom_writes {
            // Writes to ROM ignored or trigger bus exception on real hardware
            tracing::warn!("Write to read-only boot ROM at {}", addr);
            return;
        }

        // Store by normalized PMA for physical RAM so DMA and Zone 31 VMA share storage
        let key = if addr.is_boot_rom() { addr.as_u32() } else { pma };
        self.ram.insert(key, word);
    }
>>>>
```

### 5.2 `crates/xl1200-emu/src/main.rs` Modifications

#### Edit 1: CLI Argument Parsing
Replace lines 10–96 with the updated `Args` struct supporting `--machine`, `--debug-switch`, `--serial`, `--max-cycles`, and `--trace <INTERVAL>`.

#### Edit 2: Standalone Hardware Assembly
In `main.rs`, replace lines 161–195:

```rust
<<<<
    let bus = SystemBus::new(rom);
    let mut dbg = Debugger::new(bus);

    if is_macivory || is_ux1200 {
        let personality = if is_ux1200 {
            HostPersonality::UX1200
        } else {
            HostPersonality::MacIvory
        };
        ...
    }
====
    let mut dbg = if is_coprocessor {
        let personality = if is_ux1200 {
            HostPersonality::UX1200
        } else {
            HostPersonality::MacIvory
        };
        let bus = SystemBus::new(rom);
        let mut d = Debugger::new(bus);
        let default_kernel = PathBuf::from("docs/reference/macivory/fep/IFEP-Kernel");
        let kernel_path = args.kernel.as_ref().or_else(|| {
            if default_kernel.exists() {
                Some(&default_kernel)
            } else {
                None
            }
        });
        let ls = LifeSupportManager::init(
            &mut d.bus,
            personality,
            kernel_path.map(|p| p.as_path()),
            args.disk.as_deref(),
            args.hostfs.as_deref(),
            x11_display_num,
        );
        d.life_support = Some(ls);
        d.cpu.reset_with_bus(&d.bus);
        d
    } else {
        println!("[*] Initializing Standalone Motherboard Peripherals (HardwareManager)...");
        let hw = xl1200_emu::hw::HardwareManager::new();

        // 1. Configure Domino Debug Switch
        let debug_pos = match args.debug_switch.to_lowercase().as_str() {
            "on" | "debug" => xl1200_emu::hw::DebugSwitchPosition::Debug,
            _ => xl1200_emu::hw::DebugSwitchPosition::Normal,
        };
        hw.domino.borrow_mut().console.debug_switch = debug_pos;
        println!("[*] NXP1000/Domino Debug Switch set to: {:?}", debug_pos);

        // 2. Configure Serial UART Channel A
        match args.serial.to_lowercase().as_str() {
            "stdio" => {
                println!("[*] Serial UART Channel A routed to host stdout/stdin");
                hw.uart.borrow_mut().channel_a.set_backend(Box::new(xl1200_emu::hw::StdioSerialBackend));
            }
            "none" => {
                println!("[*] Serial UART Channel A routed to Null backend");
                hw.uart.borrow_mut().channel_a.set_backend(Box::new(xl1200_emu::hw::NullSerialBackend));
            }
            _ => {
                println!("[*] Serial UART Channel A routed to host stdout (fallback)");
                hw.uart.borrow_mut().channel_a.set_backend(Box::new(xl1200_emu::hw::StdioSerialBackend));
            }
        }

        // 3. Attach Virtual Disk
        if let Some(disk_path) = &args.disk {
            println!("[*] Loading virtual disk image from: {}", disk_path.display());
            let disk_bytes = std::fs::read(disk_path)
                .with_context(|| format!("Failed to read virtual disk: {}", disk_path.display()))?;
            println!("    Disk geometry: {} sectors ({} bytes)", disk_bytes.len() / 1280, disk_bytes.len());
            let disk = xl1200_emu::hw::RawImageBlockDevice::new(disk_bytes);
            hw.attach_disk(disk);
        } else {
            println!("[*] No virtual disk attached (--disk omitted); SCSI bus idle");
        }

        let bus = SystemBus::with_hardware(rom, hw);
        let mut d = Debugger::new(bus);
        d.cpu.reset_with_bus(&d.bus);
        d
    };
>>>>
```

#### Edit 3: Stepping Loop Exit Conditions
In `main.rs`, lines 301–304: Add check for `args.max_cycles`:
```rust
if let Some(limit) = args.max_cycles {
    if dbg.cpu.state.cycle_count >= limit {
        println!("[*] Reached cycle limit ({} cycles). Stopping.", limit);
        break;
    }
}
```

---

## 6. Verification & Validation Plan

### 6.1 Automated Verification Commands
Execute the complete workspace build and verification suites:
```bash
# 1. Verify workspace compilation
nix develop --command cargo build --workspace

# 2. Run all existing tests across the workspace
nix develop --command cargo test --workspace

# 3. Format and package a test boot disk image
nix develop --command cargo run --bin ivory-disk -- format --image /tmp/test_boot.img --size-mb 10
nix develop --command cargo run --bin ivory-disk -- add-kernel \
  --image /tmp/test_boot.img \
  --kernel docs/reference/macivory/fep/IFEP-Kernel \
  --set-default
nix develop --command cargo run --bin ivory-disk -- verify --image /tmp/test_boot.img

# 4. Run standalone emulator past reset vector with authentic FEP 3.30 ROM and disk image
nix develop --command cargo run --bin xl1200-emu -- \
  --machine xl1200 \
  --rom ivory-fep-roms/fep330/rom.dump \
  --disk /tmp/test_boot.img \
  --debug-switch on \
  --serial stdio \
  --max-cycles 50000 \
  --no-gui
```

### 6.2 Success Criteria
- CLI parses all requested flags (`--machine`, `--rom`, `--disk`, `--debug-switch`, `--serial`, `--max-cycles`, `--trace`).
- Boot ROM loads from `ivory-fep-roms/fep330/rom.dump` and resets PC to `0o777425542`.
- `HardwareManager` captures Zone 31 PMA accesses to SCSI, ESDI, I-Bus, Framebuffer, and UART.
- SCSI reads from `/tmp/test_boot.img` transfer sector bytes into guest physical RAM via DMA.
- Emulator runs cleanly without illegal memory access exceptions or crashes.

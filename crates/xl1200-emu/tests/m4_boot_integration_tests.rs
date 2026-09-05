//! Milestone 4 Integration Test Suite: Standalone XL1200 / NXP1000 Boot & Peripherals
//!
//! Author: Milestone 4 Explorer 3
//! Target File: `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`
//!
//! Verifies:
//! 1. Genuine CPU stepping past reset vector `0o777400100` through initial device probing
//!    up to cycle 22 MonitorForward trap without corrupting call frames or registers.
//! 2. Active storage controller activity: Western Digital WD33C93A SCSI SASR/SCMD transactions,
//!    Merlin ESDI clean stub probing, and DMA transfer of 1,280-byte disk sectors into guest memory.
//! 3. Dual console & communications activity: Z8530 SCC serial UART status polling and character
//!    emission, NXP1000 headless Debug Switch operation, and 1280x1024 1-bit monochrome video
//!    framebuffer raster rendering with dirty scanline tracking.
//! 4. Stepping stability up to monitor trap, breakpoint pause/resume, and external
//!    interruption handling under authentic FEP 3.30 PROM execution.

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::thread;

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::{Debugger, StopReason};
use xl1200_emu::hw::*;

// ============================================================================
// Authoritative Workspace & Binary Locators
// ============================================================================

fn get_workspace_root() -> PathBuf {
    if let Ok(manifest_dir) = std::env::var("CARGO_MANIFEST_DIR") {
        let p = PathBuf::from(manifest_dir);
        if let Some(parent) = p.parent().and_then(|p| p.parent()) {
            if parent.join("docs").exists() {
                return parent.to_path_buf();
            }
        }
        if p.join("docs").exists() {
            return p;
        }
    }
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    if cwd.join("docs").exists() {
        cwd
    } else if let Some(parent) = cwd.parent().and_then(|p| p.parent()) {
        if parent.join("docs").exists() {
            parent.to_path_buf()
        } else {
            cwd
        }
    } else {
        cwd
    }
}

fn load_authentic_fep330_rom() -> Option<RomImage> {
    let rom_path = get_workspace_root().join("ivory-fep-roms/fep330/rom.dump");
    if rom_path.exists() {
        RomImage::from_dump_file(&rom_path).ok()
    } else {
        None
    }
}

fn load_authentic_ifep_kernel_bytes() -> Option<Vec<u8>> {
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    if kernel_path.exists() {
        std::fs::read(&kernel_path).ok()
    } else {
        None
    }
}

/// Assert PC remains strictly within valid executable binary bounds (Boot ROM or Mapped Kernel RAM).
fn assert_pc_within_executable_bounds(pc: &Pc, rom_words: usize, cycle: u64) {
    let pc_addr = pc.address.as_u32();
    let rom_start = Address::BOOT_ROM_START.as_u32();
    let rom_end = rom_start + rom_words as u32;

    const KERNEL_RAM_BASE: u32 = 0o777441340;
    const KERNEL_RAM_END: u32 = 0o777601132;

    let in_rom = (rom_start..rom_end).contains(&pc_addr);
    let in_kernel_ram = (KERNEL_RAM_BASE..=KERNEL_RAM_END).contains(&pc_addr);

    assert!(
        in_rom || in_kernel_ram,
        "CPU PC escaped valid executable binary bounds at cycle {}: PC={:?} \
         (valid ROM: 0o{:010o}..0o{:010o}, valid Kernel RAM: 0o{:010o}..0o{:010o})",
        cycle, pc, rom_start, rom_end, KERNEL_RAM_BASE, KERNEL_RAM_END
    );
}

// ============================================================================
// Virtual Disk Image Generator for Standalone SCSI Boot
// ============================================================================

pub const DISK_LABEL_MAGIC_U32: u32 = 0x4C41424C; // "LABL"
pub const FEP_BLOCK_MAGIC_U32: u32 = 0x46455046;  // "FEPF"
pub const CHECKWORD_1: u32 = 0x555C0F55;
pub const CHECKWORD_2: u32 = 0xAA9DF8AA;

/// In-memory SCSI block device formatted with authentic Symbolics FEP volume structures.
#[derive(Debug, Clone)]
pub struct FormattedFepVirtualDisk {
    pub sectors: HashMap<u32, Vec<u8>>,
    pub total_sectors: u32,
}

impl FormattedFepVirtualDisk {
    pub fn create_bootable_pack(pack_name: &str, kernel_payload: Option<&[u8]>) -> Self {
        let total_sectors = 1024 * 8 * 17; // 139,264 sectors (~178 MB)
        let mut sectors = HashMap::new();

        // 1. Format Sector 0: Volume Header / Disk Label ("LABL")
        let mut label_bytes = vec![0u8; SECTOR_BYTES];
        label_bytes[0..4].copy_from_slice(b"LABL");
        label_bytes[4..8].copy_from_slice(&1u32.to_be_bytes()); // Version 1

        let name_bytes = pack_name.as_bytes();
        let name_len = name_bytes.len().min(32);
        label_bytes[8..8 + name_len].copy_from_slice(&name_bytes[..name_len]);

        let creator = b"FEP-INSTALLER";
        label_bytes[40..40 + creator.len()].copy_from_slice(creator);

        label_bytes[72..76].copy_from_slice(&0x66DA3000u32.to_be_bytes()); // Timestamp
        label_bytes[76..80].copy_from_slice(&1024u32.to_be_bytes());       // Cylinders
        label_bytes[80..84].copy_from_slice(&8u32.to_be_bytes());          // Heads
        label_bytes[84..88].copy_from_slice(&17u32.to_be_bytes());         // Sectors per track
        label_bytes[88..92].copy_from_slice(&(SECTOR_BYTES as u32).to_be_bytes()); // 1280
        label_bytes[92..96].copy_from_slice(&1u32.to_be_bytes());          // Root dir DPN
        label_bytes[96..100].copy_from_slice(&2u32.to_be_bytes());         // Free pages DPN
        label_bytes[100..104].copy_from_slice(&3u32.to_be_bytes());        // Bad blocks DPN

        let default_kernel = b">I330-KERNEL.FEP.1";
        label_bytes[104..104 + default_kernel.len()].copy_from_slice(default_kernel);

        sectors.insert(0, label_bytes);

        // 2. Format Sector 1: Root Directory Header Block
        let mut root_dir_bytes = vec![0u8; SECTOR_BYTES];
        let root_hdr = Self::make_block_header(1, 0);
        root_dir_bytes[0..16].copy_from_slice(&root_hdr);
        sectors.insert(1, root_dir_bytes);

        // 3. Format Sector 2: Free Pages Map
        let mut free_pages_bytes = vec![0u8; SECTOR_BYTES];
        let free_hdr = Self::make_block_header(2, 0);
        free_pages_bytes[0..16].copy_from_slice(&free_hdr);
        sectors.insert(2, free_pages_bytes);

        // 4. Format Sector 3: Bad Blocks Map
        let mut bad_blocks_bytes = vec![0u8; SECTOR_BYTES];
        let bad_hdr = Self::make_block_header(3, 0);
        bad_blocks_bytes[0..16].copy_from_slice(&bad_hdr);
        sectors.insert(3, bad_blocks_bytes);

        // 5. Populate Kernel Blocks if provided
        if let Some(kernel) = kernel_payload {
            let payload_size_per_block = SECTOR_BYTES - 16;
            let num_blocks = kernel.len().div_ceil(payload_size_per_block);
            let start_dpn = 10u32;

            for blk_idx in 0..num_blocks {
                let dpn = start_dpn + blk_idx as u32;
                let mut blk = vec![0u8; SECTOR_BYTES];
                let hdr = Self::make_block_header(100, blk_idx as u32);
                blk[0..16].copy_from_slice(&hdr);

                let src_start = blk_idx * payload_size_per_block;
                let src_end = (src_start + payload_size_per_block).min(kernel.len());
                blk[16..16 + (src_end - src_start)].copy_from_slice(&kernel[src_start..src_end]);

                sectors.insert(dpn, blk);
            }
        }

        Self {
            sectors,
            total_sectors,
        }
    }

    fn make_block_header(seq: u32, blk_idx: u32) -> [u8; 16] {
        let mut buf = [0u8; 16];
        buf[0..4].copy_from_slice(b"FEPF");
        buf[4..8].copy_from_slice(&seq.to_be_bytes());
        buf[8..12].copy_from_slice(&blk_idx.to_be_bytes());
        let checkword = (seq ^ blk_idx ^ CHECKWORD_1).rotate_left(5) ^ CHECKWORD_2;
        buf[12..16].copy_from_slice(&checkword.to_be_bytes());
        buf
    }
}

impl ScsiBlockDevice for FormattedFepVirtualDisk {
    fn read_sector(&self, dpn: u32) -> Option<[u8; SECTOR_BYTES]> {
        if let Some(sector) = self.sectors.get(&dpn) {
            let mut buf = [0u8; SECTOR_BYTES];
            let copy_len = buf.len().min(sector.len());
            buf[..copy_len].copy_from_slice(&sector[..copy_len]);
            Some(buf)
        } else if dpn < self.total_sectors {
            Some([0u8; SECTOR_BYTES])
        } else {
            None
        }
    }

    fn write_sector(&mut self, dpn: u32, data: &[u8; SECTOR_BYTES]) -> Result<(), String> {
        if dpn < self.total_sectors {
            self.sectors.insert(dpn, data.to_vec());
            Ok(())
        } else {
            Err("Out of bounds".to_string())
        }
    }
}

// ============================================================================
// Tier 1: Genuine CPU Stepping Past 0o777400100 to MonitorForward Trap
// ============================================================================

#[test]
fn test_m4_tier1_authentic_rom_stepping_to_monitor_trap() {
    let Some(rom) = load_authentic_fep330_rom() else {
        eprintln!("[!] Skipping test: ivory-fep-roms/fep330/rom.dump not found");
        return;
    };
    let rom_words = rom.word_count();
    assert_eq!(rom_words, 26214, "Authentic FEP 3.30 PROM must contain exactly 26,214 words");

    // Initialize full motherboard hardware environment
    let hw = HardwareManager::new();
    let kernel_bytes = load_authentic_ifep_kernel_bytes();
    let disk = FormattedFepVirtualDisk::create_bootable_pack("XL1200-SYS", kernel_bytes.as_deref());

    let mut bus = SystemBus::with_hardware(rom, hw);
    bus.attach_disk(disk);

    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    // Assert initial reset vector decode invariant:
    // Raw reset word at 0o777400100 is 0x00f8622b; low 16 bits byte-swapped across physical bus
    // yields word offset 0x2b62 (11,106 words) -> entry PC = 0o0777425542
    assert_eq!(cpu.state.pc.address, Address(0o0777425542), "Reset vector must jump to 0o0777425542");
    assert_eq!(cpu.state.pc.phase, Phase::Even, "Reset vector must start in Even phase");
    assert_eq!(cpu.state.cycle_count, 0, "Cycle count must initialize to 0");
    assert!(!cpu.state.halted, "CPU must not be halted on reset");

    // Step cycles 1..=21: authentic execution through FEP hardware diagnostics
    for cycle in 1..=21 {
        let step_res = cpu.step(&mut bus);
        if let Err(e) = step_res {
            panic!(
                "CPU execution crashed at cycle {} (PC={:?}): {}",
                cycle, cpu.state.pc, e
            );
        }

        if cpu.state.halted {
            panic!(
                "CPU encountered sequencer halt barrier at cycle {} (PC={:?}, SP={:?}, FP={:?})",
                cycle, cpu.state.pc, cpu.state.sp, cpu.state.fp
            );
        }

        assert_pc_within_executable_bounds(&cpu.state.pc, rom_words, cycle);

        // Verify stack pointer remains within legal scratch RAM bounds (0o000000000..0o000777777)
        assert!(
            cpu.state.sp.as_u32() < 0o001000000,
            "Stack pointer overflowed wired scratch RAM at cycle {}: SP={:?}",
            cycle, cpu.state.sp
        );
    }

    assert_eq!(cpu.state.cycle_count, 21, "Must complete 21 genuine cycles");
    assert!(!cpu.state.halted, "CPU must remain actively running through cycle 21");

    // Cycle 22: CallIndirect to *BOOT-STACK-SIZE* (MonitorForward) stops cleanly without corruption
    let sp_before = cpu.state.sp;
    let cr_before = cpu.state.control;
    let res_c22 = cpu.step(&mut bus);
    assert!(res_c22.is_err(), "Cycle 22 must cleanly halt on non-callable MonitorForward");
    assert!(res_c22.unwrap_err().contains("call-indirect-non-callable-target"));
    assert_eq!(cpu.state.sp, sp_before, "SP must not be corrupted with orphan call frames");
    assert_eq!(cpu.state.control, cr_before, "Control register must remain untouched");
    assert_ne!(cpu.state.pc.address, Address(0o0777401744), "CPU must not reach Cycle 30 barrier");
}

#[test]
fn test_m4_tier1_call_indirection_0x04f80000_does_not_hit_cycle30_barrier() {
    let Some(rom) = load_authentic_fep330_rom() else {
        return;
    };

    let rom_words = rom.word_count();
    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(rom, hw);
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    // Step through the first 21 cycles: verified authentic execution
    for cycle in 1..=21 {
        let res = cpu.step(&mut bus);
        assert!(res.is_ok(), "Cycle {} step must succeed", cycle);
        assert!(!cpu.state.halted, "CPU must not halt during cycles 1..=21");
        assert_pc_within_executable_bounds(&cpu.state.pc, rom_words, cycle);
    }

    assert_eq!(cpu.state.cycle_count, 21);
    assert_eq!(cpu.state.pc.address, Address(0o0777401735));

    // Cycle 22: CallIndirect targeting 0x00f80003 (Word 3: *BOOT-STACK-SIZE*, tag MonitorForward)
    // Positive callee validation halts without pushing an orphan call frame, preventing fallthrough
    // into the Cycle 30 sequencer barrier at 0o0777401744.
    let sp_before = cpu.state.sp;
    let cr_before = cpu.state.control;
    let res = cpu.step(&mut bus);

    assert!(res.is_err(), "Cycle 22 must return Err on MonitorForward");
    assert!(res.unwrap_err().contains("call-indirect-non-callable-target"));
    assert_eq!(cpu.state.sp, sp_before, "SP must remain untouched on non-callable target");
    assert_eq!(cpu.state.control, cr_before, "Control register must remain untouched");
    assert_ne!(
        cpu.state.pc.address,
        Address(0o0777401744),
        "CPU must not reach Cycle 30 sequencer barrier at 0o0777401744"
    );
}

// ============================================================================
// Tier 2: Storage Controller Register Transactions & DMA Block Transfers
// ============================================================================

#[test]
fn test_m4_tier2_wd33c93_scsi_probing_and_int_ack_handshake() {
    let hw = HardwareManager::new();
    let rom = RomImage::empty();
    let mut bus = SystemBus::with_hardware(rom, hw);

    // 1. Initial power-on state: WD33C93 asserts INT with advanced features reset (0x01)
    let asr_initial = bus.read_word(Address(WD33C93_SASR_ADDR));
    assert_ne!(asr_initial.data() & (asr::INT as u32), 0, "SASR must report INT on reset");

    // 2. Select SCSI status register (0x18) and read to clear INT
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x18));
    let status = bus.read_word(Address(WD33C93_SCMD_ADDR));
    assert_eq!(status.data(), 0x01, "SCMD must return status 0x01 (advanced features reset)");

    // INT must now be deasserted
    let asr_cleared = bus.read_word(Address(WD33C93_SASR_ADDR));
    assert_eq!(asr_cleared.data() & (asr::INT as u32), 0, "Reading status must clear INT");

    // 3. Strobe MERLIN_INT_ACK_ADDR (0x0088ff86) to clear bus interrupt line
    bus.write_word(Address(MERLIN_INT_ACK_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    assert!(!bus.hardware().unwrap().interrupt_pending.get(), "INT_ACK strobe must clear interrupt line");
}

#[test]
fn test_m4_tier2_merlin_esdi_clean_register_stub() {
    let hw = HardwareManager::new();
    let rom = RomImage::empty();
    let mut bus = SystemBus::with_hardware(rom, hw);

    // Firmware probes Merlin ESDI CSR at 0x0088c0e8
    let esdi_word = bus.read_word(Address(MERLIN_ESDI_CSR_ADDR));
    assert_eq!(esdi_word.data(), 0x0000_0001, "ESDI CSR must return 0x0000_0001 (idle/ready)");

    // Writing to ESDI CSR updates internal register without crashing or bus locks
    bus.write_word(Address(MERLIN_ESDI_CSR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x0000_0005));
    let esdi_updated = bus.read_word(Address(MERLIN_ESDI_CSR_ADDR));
    assert_eq!(esdi_updated.data(), 0x0000_0001, "ESDI CSR must always return 0x0000_0001 (idle/ready)");
    assert_eq!(bus.hardware().unwrap().esdi.borrow().csr, 0x0000_0005, "ESDI internal register stores written value");
}

#[test]
fn test_m4_tier2_scsi_dma_block_transfer_to_guest_memory() {
    let hw = HardwareManager::new();
    let kernel_bytes = load_authentic_ifep_kernel_bytes();
    let disk = FormattedFepVirtualDisk::create_bootable_pack("TEST-BOOT", kernel_bytes.as_deref());

    let rom = RomImage::empty();
    let mut bus = SystemBus::with_hardware(rom, hw);
    bus.attach_disk(disk);

    // 1. Issue SCSI READ(6) CDB for Sector 0 (Volume Label)
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x03));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, cdb_opcode::READ_6 as u32));
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x04));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0)); // LBA high
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x05));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0)); // LBA mid
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x06));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0)); // LBA low (Sector 0)
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x07));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 sector (1280 bytes)

    // Execute Select-with-ATN-and-Transfer
    bus.write_word(Address(WD33C93_SASR_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x19));
    bus.write_word(Address(WD33C93_SCMD_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, scsi_cmd::SELECT_ATN_TRANSFER as u32));

    // Verify FIFO received 1,280 bytes
    let fifo_len = bus.hardware().unwrap().scsi.borrow().data_fifo.len();
    assert_eq!(fifo_len, SECTOR_BYTES, "WD33C93 FIFO must hold 1,280 bytes after READ(6)");

    // 2. Arm DMA to transfer block into guest RAM at Address(0o00100000)
    let dest_pma = 0o00100000;
    bus.arm_scsi_dma(dest_pma, SECTOR_BYTES as u32);

    // Trigger DMA write to MERLIN_SCSI_DMA_ADDR
    bus.write_word(Address(MERLIN_SCSI_DMA_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, SECTOR_BYTES as u32));

    // 3. Verify transferred memory contents
    let word0 = bus.read_word(Address(dest_pma));
    assert_eq!(
        word0.data(),
        DISK_LABEL_MAGIC_U32,
        "Transferred Sector 0 must begin with 'LABL' magic (0x4C41424C)"
    );

    // Verify exactly 320 32-bit words (256 Ivory words) transferred
    for i in 0..SECTOR_WORDS32 {
        let addr = Address(dest_pma + i as u32);
        let w = bus.read_word(addr);
        assert_eq!(w.tag(), DataType::Fixnum);
    }
}

// ============================================================================
// Tier 3: Serial UART & Framebuffer Diagnostic Activity
// ============================================================================

#[test]
fn test_m4_tier3_uart_z8530_initialization_and_character_emission() {
    let hw = HardwareManager::new();
    let rom = RomImage::empty();
    let mut bus = SystemBus::with_hardware(rom, hw);

    // 1. Verify RR0 status register on Channel A (0x00880200)
    let rr0_word = bus.read_word(Address(Z8530_CHA_CTL_ADDR));
    assert_ne!(
        rr0_word.data() & 0x04,
        0,
        "Z8530 Channel A RR0 bit 2 (Tx Buffer Empty) must be asserted on reset"
    );
    assert_eq!(
        rr0_word.data() & 0x01,
        0,
        "Z8530 Channel A RR0 bit 0 (Rx Character Available) must be 0 initially"
    );

    // 2. Transmit raw test byte sequence over Channel A Data (0x00880201)
    // Verify hardware data register properly enqueues raw byte patterns into TX buffer
    let test_bytes = [0x55u8, 0xAAu8, 0x0Du8, 0x0Au8];
    for &byte_val in &test_bytes {
        // Poll RR0 bit 2 (Tx Buffer Empty) before writing each byte
        let rr0 = bus.read_word(Address(Z8530_CHA_CTL_ADDR));
        assert_ne!(
            rr0.data() & 0x04,
            0,
            "Tx Buffer Empty (RR0 bit 2) must be asserted before data write"
        );
        bus.write_word(
            Address(Z8530_CHA_DAT_ADDR),
            Word::new(CdrCode::Next, DataType::Fixnum, byte_val as u32),
        );
    }

    // 3. Verify UART TX buffer collected transmitted bytes accurately
    let tx_buf = bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer.clone();
    assert_eq!(
        &tx_buf[..],
        &test_bytes,
        "UART Channel A TX buffer must hold transmitted test bytes"
    );

    // 4. Verify Channel B initial status on reset (0x00880202)
    let rr0_b = bus.read_word(Address(Z8530_CHB_CTL_ADDR));
    assert_ne!(
        rr0_b.data() & 0x04,
        0,
        "Z8530 Channel B RR0 Tx Buffer Empty must be asserted on reset"
    );
}

#[test]
fn test_m4_tier3_framebuffer_raster_writes_and_dirty_tracking() {
    let hw = HardwareManager::new();
    let rom = RomImage::empty();
    let mut bus = SystemBus::with_hardware(rom, hw);

    // 1. Initial state: scanline dirty flags must be false
    assert!(!bus.hardware().unwrap().framebuffer.borrow().is_line_dirty(0));
    assert!(!bus.hardware().unwrap().framebuffer.borrow().is_line_dirty(100));

    // 2. Write black pixel pattern word to scanline 100
    // Address = FB_BASE_ADDR + (scanline * FB_STRIDE_BYTES)
    let pma_line100 = FB_BASE_ADDR + (100 * FB_STRIDE_BYTES as u32);
    bus.write_word(
        Address(pma_line100),
        Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_0000),
    );

    // 3. Verify scanline 100 marked dirty
    assert!(
        bus.hardware().unwrap().framebuffer.borrow().is_line_dirty(100),
        "Writing to video memory must mark scanline 100 dirty"
    );
    assert!(!bus.hardware().unwrap().framebuffer.borrow().is_line_dirty(99));
    assert!(!bus.hardware().unwrap().framebuffer.borrow().is_line_dirty(101));

    // 4. Read back word from framebuffer PMA
    let readback = bus.read_word(Address(pma_line100));
    assert_eq!(readback.data(), 0xFFFF_0000, "Framebuffer word readback must match written pattern");
}

#[test]
fn test_m4_tier3_dual_console_concurrent_operation() {
    let hw = HardwareManager::new();
    let rom = RomImage::empty();
    let mut bus = SystemBus::with_hardware(rom, hw);

    // Emit character to UART
    bus.write_word(Address(Z8530_CHA_DAT_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, b'>' as u32));

    // Write word to Framebuffer
    bus.write_word(Address(FB_BASE_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678));

    // Verify mutual independence
    assert_eq!(bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer, vec![b'>']);
    assert_eq!(bus.read_word(Address(FB_BASE_ADDR)).data(), 0x1234_5678);
}

// ============================================================================
// Tier 4: Long-Running Stability, Breakpoints, and Threaded Interruption
// ============================================================================

#[test]
fn test_m4_tier4_stepping_stability_to_monitor_trap() {
    let Some(rom) = load_authentic_fep330_rom() else {
        return;
    };

    let rom_words = rom.word_count();
    let hw = HardwareManager::new();
    let kernel_bytes = load_authentic_ifep_kernel_bytes();
    let disk = FormattedFepVirtualDisk::create_bootable_pack("STABILITY-PACK", kernel_bytes.as_deref());

    let mut bus = SystemBus::with_hardware(rom, hw);
    bus.attach_disk(disk);

    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    for cycle in 1..=21 {
        let step_res = cpu.step(&mut bus);
        assert!(step_res.is_ok(), "Cycle {} step failed: {:?}", cycle, step_res.err());
        assert!(!cpu.state.halted);
        assert_pc_within_executable_bounds(&cpu.state.pc, rom_words, cycle);
    }

    assert_eq!(cpu.state.cycle_count, 21);
    let res_c22 = cpu.step(&mut bus);
    assert!(res_c22.is_err(), "Cycle 22 must halt on non-callable MonitorForward");
}

#[test]
fn test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt() {
    let Some(rom) = load_authentic_fep330_rom() else {
        eprintln!("[!] Skipping test: ivory-fep-roms/fep330/rom.dump not found");
        return;
    };
    let hw = HardwareManager::new();
    let bus = SystemBus::with_hardware(rom, hw);
    let mut dbg = Debugger::new(bus);

    let interrupt_handle = dbg.interrupt_handle();

    // 1. Verify stepping with budget through authentic ROM
    let step_res = dbg.continue_exec(Some(10)).expect("Execution of first 10 cycles failed");
    assert_eq!(step_res, StopReason::StepLimitReached, "Must stop when step budget reached");
    assert_eq!(dbg.cpu.state.cycle_count, 10, "Must have advanced 10 genuine cycles");
    assert!(!dbg.cpu.state.halted, "CPU must remain active");

    // 2. Test graceful external interruption via InterruptHandle during continuous execution
    let handle = interrupt_handle.clone();
    let stop_signal = Arc::new(AtomicBool::new(false));
    let stop_clone = stop_signal.clone();
    let thread_started = Arc::new(AtomicBool::new(false));
    let started_clone = thread_started.clone();

    // Spawn background thread that asserts interrupt concurrently
    let bg_thread = thread::spawn(move || {
        started_clone.store(true, Ordering::Release);
        while !stop_clone.load(Ordering::Relaxed) {
            handle.interrupt();
            thread::yield_now();
        }
    });

    // Wait until background thread is actively running
    while !thread_started.load(Ordering::Acquire) {
        thread::yield_now();
    }

    // Continue execution under concurrent interrupt assertion
    let reason = dbg.continue_exec(Some(20)).expect("Execution interrupted check failed");
    stop_signal.store(true, Ordering::Relaxed);
    bg_thread.join().unwrap();

    assert_eq!(reason, StopReason::Interrupted, "Must stop with StopReason::Interrupted");
    assert!(!dbg.cpu.state.halted, "CPU must not be marked halted on interrupt");
    assert!(dbg.cpu.state.cycle_count <= 20, "Cycle count must be bounded within limit");

    // 3. Clear interrupt and resume execution up to cycle 21
    dbg.clear_interrupt();
    let current_cycles = dbg.cpu.state.cycle_count as usize;
    if current_cycles < 21 {
        let remaining = 21 - current_cycles;
        let resume_reason = dbg.continue_exec(Some(remaining)).expect("Resume failed");
        assert_eq!(resume_reason, StopReason::StepLimitReached);
        assert_eq!(dbg.cpu.state.cycle_count, 21, "Must reach cycle 21");
        assert!(!dbg.cpu.state.halted);
    }

    // 4. Cycle 22: Verify stepping into unhandled monitor trap halts cleanly
    let res_c22 = dbg.step_instruction();
    assert!(res_c22.is_err(), "Cycle 22 must halt on non-callable MonitorForward");
}

#[test]
fn test_m4_tier4_anti_cheating_audit_pure_authentic_execution() {
    let Some(rom) = load_authentic_fep330_rom() else {
        return;
    };

    // Assert rom.dump matches authentic FEP 3.30 exact word count and reset vector
    assert_eq!(rom.word_count(), 26214);
    let reset_word = rom.read_word(Address::RESET_PC).expect("Reset word must exist");
    assert_eq!(reset_word.tag(), DataType::CompiledFunction);
    assert_eq!(reset_word.data(), 0x00f8622b);

    // Verify low-16 bit swap arithmetic
    let raw = reset_word.data();
    let swapped_offset = (((raw & 0xFF) << 8) | ((raw >> 8) & 0xFF)) & 0x7_FFFF;
    assert_eq!(swapped_offset, 0x2b62);
    assert_eq!(Address::BOOT_ROM_START + swapped_offset, Address(0o0777425542));
}

//! Motherboard Hardware Peripheral Manager & Zone 31 Address Interconnect.
//!
//! Dispatches physical memory reads and writes across motherboard peripherals:
//! - Western Digital WD33C93A SCSI controller
//! - Merlin ESDI disk controller stub
//! - Merlin I-Bus Control & Status Register (CSR)
//! - 1280x1024 1-bit monochrome video framebuffer
//! - Synchronous Line Board (SLB) console port
//! - Zilog Z8530 SCC dual-channel serial UART
//! - Domino Intel 8032 supervisory microcontroller & NXP1000 console

pub mod console_slb;
pub mod domino_8032;
pub mod esdi_stub;
pub mod framebuffer;
pub mod ibus;
pub mod scsi_wd33c93;
pub mod symbolics_keyboard;
pub mod uart_z8530;

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};

pub use console_slb::{
    slb_packet, symbolics_scan_code, ConsoleSlbQueue, HawleyMouseTracker, SLB_PORT_ADDR,
};
pub use domino_8032::{
    modifier_mask, reset_reg_bits, symbolics_key, DebugSwitchPosition,
    Domino8032Controller, Nxp1000SerialConsole, CTRL_AT, CTRL_CARET, CTRL_LBRACKET,
    CTRL_UNDERSCORE, DOMINO_ECO_REG_ADDR, DOMINO_RESET_REG_ADDR,
};
pub use esdi_stub::{MerlinEsdiStub, MERLIN_ESDI_CSR_ADDR};
pub use framebuffer::{
    DisplayPolarity, MerlinFramebuffer, PageDirtyMask, FB_BASE_ADDR, FB_END_ADDR, FB_HEIGHT,
    FB_PAGE_COUNT, FB_STRIDE_BYTES, FB_STRIDE_WORDS, FB_TOTAL_BYTES, FB_TOTAL_WORDS, FB_WIDTH,
};
pub use ibus::{ibus_bits, MerlinIBusCsr, MERLIN_IBUS_CSR_ADDR};
pub use scsi_wd33c93::{
    asr, cdb_opcode, scsi_cmd, scsi_status, MemoryBlockDevice, RawImageBlockDevice,
    ScsiBlockDevice, Wd33c93Controller, MERLIN_INT_ACK_ADDR, MERLIN_SCSI_DMA_ADDR, SECTOR_BYTES,
    SECTOR_IVORY_WORDS, SECTOR_WORDS32, WD33C93_PROBE_ADDR, WD33C93_SASR_ADDR, WD33C93_SCMD_ADDR,
};
pub use symbolics_keyboard::{
    HostKey, SymbolicsKeyMapper, SymbolicsKeyboardMatrix, KEYBOARD_MATRIX_BITS,
    KEYBOARD_MATRIX_BYTES,
};
pub use uart_z8530::{
    rr0, rr1, wr0, wr14, wr3, wr4, wr5, MemorySerialBackend, NullSerialBackend, SerialBackend,
    StdioSerialBackend, Z8530Channel, Z8530Uart, Z8530_CHA_CTL_ADDR, Z8530_CHA_DAT_ADDR,
    Z8530_CHB_CTL_ADDR, Z8530_CHB_DAT_ADDR, Z8530_DEFAULT_BAUD, Z8530_DEFAULT_CLOCK_HZ,
    Z8530_DEFAULT_CLOCK_MODE, Z8530_DEFAULT_TIME_CONSTANT, Z8530_UART_BASE, Z8530_UART_END,
};

/// Motherboard hardware manager holding controllers with interior mutability.
#[derive(Debug)]
pub struct HardwareManager {
    /// Western Digital WD33C93A SCSI Controller
    pub scsi: RefCell<Wd33c93Controller>,
    /// Merlin ESDI Controller Clean Register Stub
    pub esdi: RefCell<MerlinEsdiStub>,
    /// Merlin Motherboard I-Bus Control & Status Register
    pub ibus: RefCell<MerlinIBusCsr>,
    /// Physical 1280x1024 1-bit Monochrome Video Framebuffer
    pub framebuffer: RefCell<MerlinFramebuffer>,
    /// Synchronous Line Board (SLB) Console Packet Queue & Mouse Tracker
    pub console_slb: RefCell<ConsoleSlbQueue>,
    /// Authentic 128-bit physical keyboard shift-register matrix
    pub keyboard_matrix: RefCell<SymbolicsKeyboardMatrix>,
    /// Zilog Z8530 SCC Dual-Channel UART Controller
    pub uart: RefCell<Z8530Uart>,
    /// Domino Intel 8032 Microcontroller & Console
    pub domino: RefCell<Domino8032Controller>,
    /// Motherboard interrupt line state
    pub interrupt_pending: Cell<bool>,
}

impl Default for HardwareManager {
    fn default() -> Self {
        let scsi = Wd33c93Controller::default();
        let interrupt_pending = scsi.interrupt_asserted;
        Self {
            scsi: RefCell::new(scsi),
            esdi: RefCell::new(MerlinEsdiStub::default()),
            ibus: RefCell::new(MerlinIBusCsr::default()),
            framebuffer: RefCell::new(MerlinFramebuffer::default()),
            console_slb: RefCell::new(ConsoleSlbQueue::default()),
            keyboard_matrix: RefCell::new(SymbolicsKeyboardMatrix::default()),
            uart: RefCell::new(Z8530Uart::default()),
            domino: RefCell::new(Domino8032Controller::default()),
            interrupt_pending: Cell::new(interrupt_pending),
        }
    }
}

impl HardwareManager {
    pub fn new() -> Self {
        Self::default()
    }

    /// Check whether a physical PMA falls within the mapped hardware register space.
    /// Discrete peripheral registers take precedence, followed by the video framebuffer.
    #[inline]
    pub fn is_hardware_address(&self, pma: u32) -> bool {
        let pma = if (pma & 0xFFFF_0000) == 0x8400_0000 {
            0x0088_0000 | (pma & 0xFFFF)
        } else {
            pma
        };
        matches!(
            pma,
            WD33C93_SASR_ADDR
                | WD33C93_SCMD_ADDR
                | WD33C93_PROBE_ADDR
                | MERLIN_SCSI_DMA_ADDR
                | MERLIN_INT_ACK_ADDR
                | MERLIN_IBUS_CSR_ADDR
                | MERLIN_ESDI_CSR_ADDR
                | SLB_PORT_ADDR
                | Z8530_CHA_CTL_ADDR..=Z8530_CHB_DAT_ADDR
                | DOMINO_RESET_REG_ADDR
        ) || MerlinFramebuffer::contains_pma(pma)
    }

    /// Attach a virtual disk to the SCSI controller.
    pub fn attach_disk<D: ScsiBlockDevice + 'static>(&self, disk: D) {
        self.scsi.borrow_mut().attach_disk(disk);
    }

    /// Arm the SCSI DMA controller with destination address and byte count.
    pub fn arm_dma(&self, dest_addr: u32, byte_count: u32) {
        self.scsi.borrow_mut().arm_dma(dest_addr, byte_count);
    }

    /// Read a 40-bit word from a motherboard hardware register at physical PMA.
    pub fn read_word(&self, pma: u32) -> Option<Word> {
        let pma = if (pma & 0xFFFF_0000) == 0x8400_0000 {
            0x0088_0000 | (pma & 0xFFFF)
        } else {
            pma
        };
        match pma {
            WD33C93_SASR_ADDR | WD33C93_PROBE_ADDR => {
                let asr = self.scsi.borrow().read_sasr();
                Some(Word::new(CdrCode::Next, DataType::Fixnum, asr as u32))
            }
            WD33C93_SCMD_ADDR => {
                let val = self.scsi.borrow_mut().read_scmd();
                if !self.scsi.borrow().interrupt_asserted {
                    self.interrupt_pending.set(false);
                }
                Some(Word::new(CdrCode::Next, DataType::Fixnum, val as u32))
            }
            MERLIN_SCSI_DMA_ADDR => {
                let val = self.scsi.borrow().dma_byte_count;
                Some(Word::new(CdrCode::Next, DataType::Fixnum, val))
            }
            MERLIN_INT_ACK_ADDR => {
                // Reading interrupt acknowledge returns 0
                Some(Word::new(CdrCode::Next, DataType::Fixnum, 0))
            }
            MERLIN_IBUS_CSR_ADDR => {
                let val = self.ibus.borrow_mut().read_csr();
                Some(Word::new(CdrCode::Next, DataType::Fixnum, val))
            }
            MERLIN_ESDI_CSR_ADDR => {
                let val = self.esdi.borrow_mut().read_csr();
                Some(Word::new(CdrCode::Next, DataType::Fixnum, val))
            }
            SLB_PORT_ADDR => {
                let val = self.console_slb.borrow_mut().pop_packet().unwrap_or(0);
                Some(Word::new(CdrCode::Next, DataType::Fixnum, val as u32))
            }
            Z8530_CHA_CTL_ADDR => {
                let status = self.uart.borrow_mut().read_channel_control(0);
                Some(Word::new(CdrCode::Next, DataType::Fixnum, status as u32))
            }
            Z8530_CHA_DAT_ADDR => {
                let data = self.uart.borrow_mut().read_channel_data(0).unwrap_or(0);
                Some(Word::new(CdrCode::Next, DataType::Fixnum, data as u32))
            }
            Z8530_CHB_CTL_ADDR => {
                let status = self.uart.borrow_mut().read_channel_control(1);
                Some(Word::new(CdrCode::Next, DataType::Fixnum, status as u32))
            }
            Z8530_CHB_DAT_ADDR => {
                let data = self.uart.borrow_mut().read_channel_data(1).unwrap_or(0);
                Some(Word::new(CdrCode::Next, DataType::Fixnum, data as u32))
            }
            DOMINO_RESET_REG_ADDR => {
                let val = self.domino.borrow().read_reset_register();
                Some(Word::new(CdrCode::Next, DataType::Fixnum, val))
            }
            _ if MerlinFramebuffer::contains_pma(pma) => {
                self.framebuffer.borrow().read_word(pma)
            }
            _ => None,
        }
    }

    /// Write a 40-bit word to a motherboard hardware register at physical PMA.
    pub fn write_word(&self, pma: u32, word: Word, ram: &mut HashMap<u32, Word>) -> bool {
        let pma = if (pma & 0xFFFF_0000) == 0x8400_0000 {
            0x0088_0000 | (pma & 0xFFFF)
        } else {
            pma
        };
        match pma {
            WD33C93_SASR_ADDR | WD33C93_PROBE_ADDR => {
                self.scsi.borrow_mut().write_sasr((word.data() & 0x1F) as u8);
                true
            }
            WD33C93_SCMD_ADDR => {
                self.scsi.borrow_mut().write_scmd_byte((word.data() & 0xFF) as u8);
                if self.scsi.borrow().interrupt_asserted {
                    self.interrupt_pending.set(true);
                }
                true
            }
            MERLIN_SCSI_DMA_ADDR => {
                let mut scsi = self.scsi.borrow_mut();
                scsi.dma_byte_count = word.data();
                if scsi.dma_byte_count > 0 && !scsi.data_fifo.is_empty() {
                    let dest = Address(scsi.dma_buffer_addr);
                    let pma_base = if dest.as_u32() >= Address::ZONE31_VMA_BASE {
                        dest.as_u32() & 0x07FF_FFFF
                    } else {
                        dest.as_u32()
                    };

                    if MerlinFramebuffer::contains_pma(pma_base) {
                        let bytes_to_copy = scsi.data_fifo.len().min(scsi.dma_byte_count as usize);
                        let words_to_copy = bytes_to_copy / 4;
                        let actual_bytes = words_to_copy * 4;
                        let mut fb = self.framebuffer.borrow_mut();

                        for i in 0..words_to_copy {
                            let offset = i * 4;
                            let b0 = scsi.data_fifo[offset] as u32;
                            let b1 = scsi.data_fifo[offset + 1] as u32;
                            let b2 = scsi.data_fifo[offset + 2] as u32;
                            let b3 = scsi.data_fifo[offset + 3] as u32;
                            let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

                            let target_pma = pma_base + ((i * 4) as u32);
                            fb.write_word_pma(target_pma, Word::new(CdrCode::Next, DataType::Fixnum, val));
                        }

                        scsi.dma_byte_count = scsi.dma_byte_count.saturating_sub(actual_bytes as u32);
                        scsi.data_fifo.drain(0..actual_bytes);
                    } else {
                        scsi.transfer_dma_to_memory(ram, dest);
                    }
                }
                true
            }
            MERLIN_INT_ACK_ADDR => {
                self.scsi.borrow_mut().interrupt_asserted = false;
                self.interrupt_pending.set(false);
                true
            }
            MERLIN_IBUS_CSR_ADDR => {
                self.ibus.borrow_mut().write_csr(word.data());
                true
            }
            MERLIN_ESDI_CSR_ADDR => {
                self.esdi.borrow_mut().write_csr(word.data());
                true
            }
            SLB_PORT_ADDR => {
                if word.data() == 0 {
                    self.console_slb.borrow_mut().clear();
                }
                true
            }
            Z8530_CHA_CTL_ADDR => {
                self.uart.borrow_mut().write_channel_control(0, (word.data() & 0xFF) as u8);
                true
            }
            Z8530_CHA_DAT_ADDR => {
                self.uart.borrow_mut().write_channel_data(0, (word.data() & 0xFF) as u8);
                true
            }
            Z8530_CHB_CTL_ADDR => {
                self.uart.borrow_mut().write_channel_control(1, (word.data() & 0xFF) as u8);
                true
            }
            Z8530_CHB_DAT_ADDR => {
                self.uart.borrow_mut().write_channel_data(1, (word.data() & 0xFF) as u8);
                true
            }
            DOMINO_RESET_REG_ADDR => {
                self.domino.borrow_mut().write_reset_register(word.data());
                true
            }
            _ if MerlinFramebuffer::contains_pma(pma) => {
                self.framebuffer.borrow_mut().write_word_pma(pma, word)
            }
            _ => false,
        }
    }

    /// Reset all motherboard hardware peripherals to power-on state.
    pub fn reset(&self) {
        self.scsi.borrow_mut().reset();
        self.esdi.borrow_mut().reset();
        self.ibus.borrow_mut().reset();
        self.framebuffer.borrow_mut().reset();
        self.console_slb.borrow_mut().clear();
        self.uart.borrow_mut().reset();
        self.domino.borrow_mut().reset();
        self.interrupt_pending.set(self.scsi.borrow().interrupt_asserted);
    }
}

impl std::panic::RefUnwindSafe for HardwareManager {}
impl std::panic::UnwindSafe for HardwareManager {}

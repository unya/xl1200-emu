//! Motherboard Hardware Peripheral Manager & Zone 31 Address Interconnect.
//!
//! Dispatches physical memory reads and writes at base `0x00880000` (`0o0042000000`)
//! across the WD33C93A SCSI controller, Merlin ESDI stub, and I-Bus CSR.

pub mod esdi_stub;
pub mod ibus;
pub mod scsi_wd33c93;

use std::cell::{Cell, RefCell};
use std::collections::HashMap;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};

pub use esdi_stub::{MerlinEsdiStub, MERLIN_ESDI_CSR_ADDR};
pub use ibus::{ibus_bits, MerlinIBusCsr, MERLIN_IBUS_CSR_ADDR};
pub use scsi_wd33c93::{
    asr, cdb_opcode, scsi_cmd, scsi_status, MemoryBlockDevice, ScsiBlockDevice,
    Wd33c93Controller, MERLIN_INT_ACK_ADDR, MERLIN_SCSI_DMA_ADDR, SECTOR_BYTES,
    SECTOR_IVORY_WORDS, SECTOR_WORDS32, WD33C93_SASR_ADDR, WD33C93_SCMD_ADDR,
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
            interrupt_pending: Cell::new(interrupt_pending),
        }
    }
}

impl HardwareManager {
    pub fn new() -> Self {
        Self::default()
    }

    /// Check whether a physical PMA falls within the mapped hardware register space.
    #[inline]
    pub fn is_hardware_address(&self, pma: u32) -> bool {
        matches!(
            pma,
            WD33C93_SASR_ADDR
                | WD33C93_SCMD_ADDR
                | MERLIN_SCSI_DMA_ADDR
                | MERLIN_INT_ACK_ADDR
                | MERLIN_IBUS_CSR_ADDR
                | MERLIN_ESDI_CSR_ADDR
        )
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
        match pma {
            WD33C93_SASR_ADDR => {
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
            _ => None,
        }
    }

    /// Write a 40-bit word to a motherboard hardware register at physical PMA.
    pub fn write_word(&self, pma: u32, word: Word, ram: &mut HashMap<u32, Word>) -> bool {
        match pma {
            WD33C93_SASR_ADDR => {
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
                    scsi.transfer_dma_to_memory(ram, dest);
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
            _ => false,
        }
    }

    /// Reset all motherboard hardware peripherals to power-on state.
    pub fn reset(&self) {
        self.scsi.borrow_mut().reset();
        self.esdi.borrow_mut().reset();
        self.ibus.borrow_mut().reset();
        self.interrupt_pending.set(self.scsi.borrow().interrupt_asserted);
    }
}

impl std::panic::RefUnwindSafe for HardwareManager {}
impl std::panic::UnwindSafe for HardwareManager {}

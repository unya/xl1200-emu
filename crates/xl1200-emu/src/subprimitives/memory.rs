//! Memory access subprimitives: physical PMA, virtual VMA, and forwarding pointer resolution.

use crate::bus::SystemBus;
use ivory_core::address::Address;
use ivory_core::types::{DataType, Word};

/// Type of memory cycle being executed by the CPU.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MemoryCycle {
    DataRead,
    DataWrite,
    HeaderRead,
    InstructionFetch,
    BindRead,
}

/// Faults raised during memory subprimitive execution.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum MemoryFault {
    PageFault(Address),
    AccessViolation(Address),
    TransportTrap(Word),
    ForwardingDepthExceeded,
    BusFault(String),
}

/// Memory subprimitives for the XL1200 execution engine.
pub struct MemorySubprimitives;

impl MemorySubprimitives {
    /// Direct physical memory read from bus/RAM at PMA.
    ///
    /// Always bypasses virtual memory address translation and PHT lookups.
    #[inline(always)]
    pub fn physical_read(bus: &SystemBus, pma: u32) -> Word {
        bus.read_word(Address(pma))
    }

    /// Direct physical memory write to bus/RAM at PMA.
    #[inline(always)]
    pub fn physical_write(bus: &mut SystemBus, pma: u32, word: Word) {
        bus.write_word(Address(pma), word);
    }

    /// Virtual memory read with PHT / Zone 31 translation.
    pub fn virtual_read(
        bus: &SystemBus,
        vma: Address,
        _cycle: MemoryCycle,
    ) -> Result<Word, MemoryFault> {
        bus.read_virtual_word(vma)
            .map_err(|_| MemoryFault::PageFault(vma))
    }

    /// Virtual memory write with PHT / Zone 31 translation.
    pub fn virtual_write(
        bus: &mut SystemBus,
        vma: Address,
        word: Word,
        _cycle: MemoryCycle,
    ) -> Result<(), MemoryFault> {
        bus.write_virtual_word(vma, word)
            .map_err(|_| MemoryFault::PageFault(vma))
    }

    /// Recursively follow forwarding pointers until reaching a terminal object.
    ///
    /// In the Ivory architecture, `OneQForward`, `HeaderForward`, `ElementForward`,
    /// `MonitorForward`, and `GcForward` are transport pointers that redirect reads
    /// to the forwarded target.
    ///
    /// Returns `Ok((terminal_word, terminal_address))` or `Err(MemoryFault::ForwardingDepthExceeded)`
    /// if cyclic forwarding exceeds `max_depth`.
    pub fn follow_forwarding(
        bus: &SystemBus,
        initial: Word,
        max_depth: usize,
    ) -> Result<(Word, Address), MemoryFault> {
        let mut curr_word = initial;
        let mut curr_addr = Address(initial.data());

        for _ in 0..max_depth {
            if !curr_word.is_forward() {
                return Ok((curr_word, curr_addr));
            }

            // In authentic FEP cold boot, MonitorForward to BOOT_ROM_START is a terminal entry barrier
            if curr_word.tag() == DataType::MonitorForward && curr_addr == Address::BOOT_ROM_START {
                return Ok((curr_word, curr_addr));
            }

            let next_addr = Address(curr_word.data() & 0x07FF_FFFF);
            curr_addr = next_addr;
            curr_word = bus.read_word(curr_addr);
        }

        Err(MemoryFault::ForwardingDepthExceeded)
    }
}

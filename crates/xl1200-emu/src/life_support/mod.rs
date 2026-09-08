//! Symbolics Embedded Life-Support Manager.
//!
//! Coordinates all virtual device channels (Cold-Load Console, Virtual Disk,
//! Host Filesystem, Network, SCSI, and RPC Command channels) across both
//! **MacIvory** and **UX1200** (Solstice) host personalities.

pub mod comm_area;
pub mod queue;
pub mod cold_load;
pub mod console;
pub mod disk;
pub mod host_file;
pub mod network;
pub mod scsi;
pub mod command;
pub mod xephyr;

use std::path::{Path, PathBuf};
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use crate::bus::SystemBus;
use crate::life_support::comm_area::{
    initialize_comm_area, initialize_fep_comm_area, slot, to_emb_ptr, FepCommStatus, FEPStatus, GuestStatus, ResetRequest, SystemType,
    EMB_COMM_AREA_ADDRESS, NULL_EMB_PTR,
};
use crate::life_support::cold_load::ColdLoadChannel;
use crate::life_support::console::ConsoleChannel;
use crate::life_support::disk::DiskChannel;
use crate::life_support::host_file::{HostFileChannel, PathStyle};
use crate::life_support::network::NetworkChannel;
use crate::life_support::scsi::SCSIChannel;
use crate::life_support::command::CommandChannel;

/// Host platform personality for life-support emulation.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum HostPersonality {
    /// Apple Macintosh NuBus coprocessor (MacIvory Model 3, 65ns)
    MacIvory,
    /// Sun-3/Sun-4 VME coprocessor board (Solstice / UX1200S)
    UX1200,
}

impl HostPersonality {
    pub fn system_type(self) -> SystemType {
        match self {
            HostPersonality::MacIvory => SystemType::MacIvory3,
            HostPersonality::UX1200 => SystemType::UX1200S,
        }
    }

    pub fn path_style(self) -> PathStyle {
        match self {
            HostPersonality::MacIvory => PathStyle::MacHFS,
            HostPersonality::UX1200 => PathStyle::UnixPosix,
        }
    }
}

/// Master Embedded Life-Support Manager.
pub struct LifeSupportManager {
    pub personality: HostPersonality,
    pub cold_load: ColdLoadChannel,
    pub console: ConsoleChannel,
    pub disk: DiskChannel,
    pub host_file: HostFileChannel,
    pub network: NetworkChannel,
    pub scsi: SCSIChannel,
    pub command: CommandChannel,
    pub kernel_rom_words: Vec<Word>,
    pub kernel_chunk_offset: usize,
}

impl LifeSupportManager {
    /// Device-PROM size in words (17,120 words = 0o41340).
    pub const DEVICE_PROM_WORDS: u32 = 17120;
    /// Solstice Device-PROM size in words for UX1200 (18,464 words = 0o44040).
    pub const SOLSTICE_DEVICE_PROM_WORDS: u32 = 18464;
    /// IFEP-Kernel size in words (49,019 words).
    pub const IFEP_KERNEL_WORDS: u32 = 49019;
    /// Start address of IFEP-Kernel in RAM (0o777441340 = BOOT_ROM_START + 17120).
    pub const KERNEL_RAM_START: u32 = 0o777441340;
    /// End address of IFEP-Kernel in RAM (0o777601132 = KERNEL_RAM_START + 49019 - 1).
    pub const KERNEL_RAM_END: u32 = 0o777601132;
    /// Start address of IFEP-Kernel in RAM for UX1200 (0o777444040 = BOOT_ROM_START + 18464).
    pub const UX1200_KERNEL_RAM_START: u32 = 0o777444040;
    /// End address of IFEP-Kernel in RAM for UX1200 (0o777603632 = UX1200_KERNEL_RAM_START + 49019 - 1).
    pub const UX1200_KERNEL_RAM_END: u32 = 0o777603632;
    /// Slot offset for device_prom_reset_request_count in EmbCommArea (slot 195)
    pub const DEVICE_PROM_RESET_REQUEST_COUNT_SLOT: u32 = comm_area::slot::DEVICE_PROM_RESET_REQUEST_COUNT;

    /// Base addresses for channels within communication memory space (0o001011000).
    pub const COLD_LOAD_ADDR: u32 = 0o001012000;
    pub const CONSOLE_ADDR: u32 = 0o001013000;
    pub const DISK_ADDR: u32 = 0o001014000;
    pub const HOST_FILE_ADDR: u32 = 0o001016000;
    pub const NETWORK_ADDR: u32 = 0o001020000;
    pub const SCSI_ADDR: u32 = 0o001022000;
    pub const COMMAND_ADDR: u32 = 0o001024000;

    /// Address where FEP/IFEP loads chunks of kernel/prom.
    pub const FEP_BUFFER_ADDR: u32 = 0o001030000;
    pub const FEP_BUFFER_WORDS: usize = 0x2000; // 8192 words (32 KiB)

    /// Calculate the dynamic ROM base offset in words for kernel mapping.
    pub fn compute_rom_base(bus: &SystemBus, personality: HostPersonality) -> u32 {
        let count = bus.rom.word_count();
        if count > 0 && count < Address::BOOT_ROM_WORDS {
            count as u32
        } else {
            match personality {
                HostPersonality::MacIvory => Self::DEVICE_PROM_WORDS,
                HostPersonality::UX1200 => Self::SOLSTICE_DEVICE_PROM_WORDS,
            }
        }
    }

    /// Initialize the life support subsystem in bus memory.
    pub fn init(
        bus: &mut SystemBus,
        personality: HostPersonality,
        kernel_path: Option<&Path>,
        disk_path: Option<&Path>,
        hostfs_dir: Option<&Path>,
        x11_display: u32,
    ) -> Self {
        bus.allow_rom_writes = true;
        let sys_type = personality.system_type();
        let total_ram = bus.ram_capacity_words() as u32; // 8 MWords default RAM (0x0080_0000)

        // 1. Initialize master EmbCommArea at 0o001011000 & FEPCommArea at 0o001010000
        initialize_comm_area(bus, sys_type, total_ram);
        initialize_fep_comm_area(bus, sys_type);

        // 2. Initialize each virtual device channel
        let cold_load = ColdLoadChannel::init(bus, Address(Self::COLD_LOAD_ADDR));
        let console = ConsoleChannel::init(bus, Address(Self::CONSOLE_ADDR), x11_display);

        let disk = if let Some(p) = disk_path {
            DiskChannel::new_file(bus, Address(Self::DISK_ADDR), 0, p.to_path_buf())
                .unwrap_or_else(|_| DiskChannel::new_memory(bus, Address(Self::DISK_ADDR), 0, 8192))
        } else {
            DiskChannel::new_memory(bus, Address(Self::DISK_ADDR), 0, 8192)
        };

        let root_dir = hostfs_dir
            .map(|p| p.to_path_buf())
            .unwrap_or_else(|| PathBuf::from("./hostfs"));
        let host_file = HostFileChannel::init(bus, Address(Self::HOST_FILE_ADDR), root_dir, personality.path_style());

        let mac = match personality {
            HostPersonality::MacIvory => [0x08, 0x00, 0x07, 0x12, 0x34, 0x56], // Apple OUI (08:00:07)
            HostPersonality::UX1200 => [0x08, 0x00, 0x20, 0x12, 0x34, 0x56],   // Sun OUI (08:00:20)
        };
        let network = NetworkChannel::init(bus, Address(Self::NETWORK_ADDR), mac);

        let scsi = SCSIChannel::init(bus, Address(Self::SCSI_ADDR), 0);
        let command = CommandChannel::init(bus, Address(Self::COMMAND_ADDR));

        // 3. Thread the channel table linked list:
        // CommArea.channel_table -> ColdLoad -> Console/X11 -> Disk -> HostFile -> Network -> SCSI -> Command -> NULL
        let cold_ptr = to_emb_ptr(Address(Self::COLD_LOAD_ADDR));
        let console_ptr = to_emb_ptr(Address(Self::CONSOLE_ADDR));
        let disk_ptr = to_emb_ptr(Address(Self::DISK_ADDR));
        let hf_ptr = to_emb_ptr(Address(Self::HOST_FILE_ADDR));
        let net_ptr = to_emb_ptr(Address(Self::NETWORK_ADDR));
        let scsi_ptr = to_emb_ptr(Address(Self::SCSI_ADDR));
        let cmd_ptr = to_emb_ptr(Address(Self::COMMAND_ADDR));

        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        bus.write_word(comm_base + slot::CHANNEL_TABLE, Word::new(CdrCode::Next, DataType::Fixnum, cold_ptr));
        bus.write_word(comm_base + slot::BOOT_DISK_CHANNEL, Word::new(CdrCode::Next, DataType::Fixnum, disk_ptr));
        bus.write_word(comm_base + slot::COLD_LOAD_CHANNEL, Word::new(CdrCode::Next, DataType::Fixnum, cold_ptr));
        bus.write_word(comm_base + slot::COMMAND_CHANNEL, Word::new(CdrCode::Next, DataType::Fixnum, cmd_ptr));
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::NoReset as u32));
        bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Halted).to_u32()));
        bus.write_word(comm_base + slot::SIGNAL_INTERRUPT_VECTOR, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        bus.write_word(comm_base + slot::GUEST_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, GuestStatus::Initializing as u32));

        // Channel next pointers (offset 2 in each channel header):
        bus.write_word(Address(Self::COLD_LOAD_ADDR) + 2, Word::new(CdrCode::Next, DataType::Fixnum, console_ptr));
        bus.write_word(Address(Self::CONSOLE_ADDR) + 2, Word::new(CdrCode::Next, DataType::Fixnum, disk_ptr));
        bus.write_word(Address(Self::DISK_ADDR) + 2, Word::new(CdrCode::Next, DataType::Fixnum, hf_ptr));
        bus.write_word(Address(Self::HOST_FILE_ADDR) + 2, Word::new(CdrCode::Next, DataType::Fixnum, net_ptr));
        bus.write_word(Address(Self::NETWORK_ADDR) + 2, Word::new(CdrCode::Next, DataType::Fixnum, scsi_ptr));
        bus.write_word(Address(Self::SCSI_ADDR) + 2, Word::new(CdrCode::Next, DataType::Fixnum, cmd_ptr));
        bus.write_word(Address(Self::COMMAND_ADDR) + 2, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));

        // 4. Configure FEP buffer slots
        bus.write_word(comm_base + slot::FEP_BUFFER_START, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(Address(Self::FEP_BUFFER_ADDR))));
        bus.write_word(comm_base + slot::FEP_BUFFER_SIZE, Word::new(CdrCode::Next, DataType::Fixnum, Self::FEP_BUFFER_WORDS as u32));

        // 5. Initialize BootROM communications area at 0o777400000
        let brc_base = Address(0o777400000);
        bus.write_word_ram(brc_base + 0, Word::new(CdrCode::Next, DataType::PhysicalAddress, EMB_COMM_AREA_ADDRESS));
        bus.write_word_ram(brc_base + 1, Word::new(CdrCode::Next, DataType::Fixnum, sys_type as u32));

        // 6. Load IFEP kernel or Device-PROM image if present
        let mut kernel_rom_words = Vec::new();
        if let Some(kp) = kernel_path {
            if let Ok(rom) = ivory_rom::RomImage::from_dump_file(kp) {
                tracing::info!("Loaded {} words from kernel image {}", rom.words().len(), kp.display());
                kernel_rom_words = rom.words().to_vec();
                let rom_base = Self::compute_rom_base(bus, personality);
                if personality == HostPersonality::UX1200 && kernel_rom_words.len() >= rom_base as usize {
                    let kernel_ram_base = 0x0000_C000;
                    for (i, &word) in kernel_rom_words.iter().enumerate() {
                        bus.write_word_ram(Address(kernel_ram_base + (i as u32)), word);
                    }
                    for (i, &word) in kernel_rom_words.iter().enumerate() {
                        let addr = Address::BOOT_ROM_START + rom_base + (i as u32);
                        bus.write_word_ram(addr, word);
                    }
                } else {
                    for (i, &word) in kernel_rom_words.iter().enumerate() {
                        let addr = Address::BOOT_ROM_START + rom_base + (i as u32);
                        bus.write_word_ram(addr, word);
                    }
                }
            }
        }


        Self {
            personality,
            cold_load,
            console,
            disk,
            host_file,
            network,
            scsi,
            command,
            kernel_rom_words,
            kernel_chunk_offset: 0,
        }
    }

    /// Manually load IFEP kernel words from a `RomImage` into bus RAM starting above Device-PROM.
    pub fn load_kernel_rom(&mut self, bus: &mut SystemBus, rom: &ivory_rom::RomImage) {
        self.kernel_rom_words = rom.words().to_vec();
        let rom_base = Self::compute_rom_base(bus, self.personality);
        if self.personality == HostPersonality::UX1200 && self.kernel_rom_words.len() >= rom_base as usize {
            let kernel_ram_base = 0x0000_C000;
            for (i, &word) in self.kernel_rom_words.iter().enumerate() {
                bus.write_word_ram(Address(kernel_ram_base + (i as u32)), word);
            }
            for (i, &word) in self.kernel_rom_words.iter().enumerate() {
                let addr = Address::BOOT_ROM_START + rom_base + (i as u32);
                bus.write_word_ram(addr, word);
            }
        } else {
            for (i, &word) in self.kernel_rom_words.iter().enumerate() {
                let addr = Address::BOOT_ROM_START + rom_base + (i as u32);
                bus.write_word_ram(addr, word);
            }
        }
    }

    /// Reset and flush circular queues on active device channels (called upon FEPReset).
    pub fn reset_channels(&mut self, bus: &mut SystemBus) {
        // ColdLoadChannel:
        self.cold_load.keyboard_queue.set_put_index(bus, 0);
        self.cold_load.keyboard_queue.set_take_index(bus, 0);
        self.cold_load.display_queue.set_put_index(bus, 0);
        self.cold_load.display_queue.set_take_index(bus, 0);
        self.cold_load.pending_keys.clear();

        // DiskChannel:
        self.disk.command_queue.set_put_index(bus, 0);
        self.disk.command_queue.set_take_index(bus, 0);
        self.disk.status_queue.set_put_index(bus, 0);
        self.disk.status_queue.set_take_index(bus, 0);

        // HostFileChannel:
        self.host_file.command_queue.set_put_index(bus, 0);
        self.host_file.command_queue.set_take_index(bus, 0);
        self.host_file.reply_queue.set_put_index(bus, 0);
        self.host_file.reply_queue.set_take_index(bus, 0);

        // SCSIChannel:
        self.scsi.command_queue.set_put_index(bus, 0);
        self.scsi.command_queue.set_take_index(bus, 0);
        self.scsi.reply_queue.set_put_index(bus, 0);
        self.scsi.reply_queue.set_take_index(bus, 0);

        // ConsoleChannel:
        self.console.output_request_queue.set_put_index(bus, 0);
        self.console.output_request_queue.set_take_index(bus, 0);
        self.console.output_reply_queue.set_put_index(bus, 0);
        self.console.output_reply_queue.set_take_index(bus, 0);
        self.console.input_request_queue.set_put_index(bus, 0);
        self.console.input_request_queue.set_take_index(bus, 0);
        self.console.input_reply_queue.set_put_index(bus, 0);
        self.console.input_reply_queue.set_take_index(bus, 0);

        // NetworkChannel:
        self.network.xmit_guest_to_host_queue.set_put_index(bus, 0);
        self.network.xmit_guest_to_host_queue.set_take_index(bus, 0);
        self.network.xmit_host_to_guest_queue.set_put_index(bus, 0);
        self.network.xmit_host_to_guest_queue.set_take_index(bus, 0);
        self.network.recv_guest_to_host_queue.set_put_index(bus, 0);
        self.network.recv_guest_to_host_queue.set_take_index(bus, 0);
        self.network.recv_host_to_guest_queue.set_put_index(bus, 0);
        self.network.recv_host_to_guest_queue.set_take_index(bus, 0);

        // CommandChannel:
        self.command.guest_to_host_queue.set_put_index(bus, 0);
        self.command.guest_to_host_queue.set_take_index(bus, 0);
        self.command.host_to_guest_queue.set_put_index(bus, 0);
        self.command.host_to_guest_queue.set_take_index(bus, 0);
        self.command.guest_to_host_free_queue.set_put_index(bus, 0);
        self.command.guest_to_host_free_queue.set_take_index(bus, 0);
        self.command.host_to_guest_free_queue.set_put_index(bus, 0);
        self.command.host_to_guest_free_queue.set_take_index(bus, 0);
    }

    /// Send a single keystroke into the Cold Load Console keyboard queue.
    pub fn send_cold_load_key(&mut self, bus: &mut SystemBus, ch: char) -> bool {
        self.cold_load.send_char(bus, ch)
    }

    /// Send a keystroke with modifiers into the Cold Load Console keyboard queue.
    pub fn send_cold_load_key_with_modifiers(&mut self, bus: &mut SystemBus, char_code: u32, modifiers: u16) -> bool {
        self.cold_load.send_cold_load_key_with_modifiers(bus, char_code, modifiers)
    }

    /// Send a string into the Cold Load Console keyboard queue.
    pub fn send_cold_load_string(&mut self, bus: &mut SystemBus, s: &str) -> bool {
        self.cold_load.send_cold_load_string(bus, s)
    }

    /// Check whether input can be safely injected into the cold load stream.
    pub fn can_inject_input(&self, bus: &SystemBus) -> bool {
        self.cold_load.can_inject_input(bus)
    }

    /// Check whether the FEP is idle at the command prompt and ready for input.
    pub fn is_prompt_ready(&self, bus: &SystemBus) -> bool {
        self.cold_load.is_prompt_ready(bus)
    }

    /// Single poll cycle: process reset requests and poll all device channels.
    pub fn poll(&mut self, bus: &mut SystemBus) {
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        let reset_val = bus.read_word(comm_base + slot::RESET_REQUEST).signed_data();
        let request = ResetRequest::from(reset_val);

        match request {
            ResetRequest::DevicePROMReset | ResetRequest::BootReset => {
                // Increment device_prom_reset_request_count (slot 195)
                let count_addr = comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT;
                let current_count = bus.read_word(count_addr).data();
                bus.write_word(count_addr, Word::new(CdrCode::Next, DataType::Fixnum, current_count.wrapping_add(1)));

                if request == ResetRequest::BootReset {
                    self.kernel_chunk_offset = 0;
                }

                if !self.kernel_rom_words.is_empty() {
                    let chunk_size = Self::FEP_BUFFER_WORDS.min(self.kernel_rom_words.len().saturating_sub(self.kernel_chunk_offset));
                    let buf_addr = Address(Self::FEP_BUFFER_ADDR);

                    for i in 0..chunk_size {
                        let word = self.kernel_rom_words[self.kernel_chunk_offset + i];
                        bus.write_word(buf_addr + (i as u32), word);
                    }
                    self.kernel_chunk_offset += chunk_size;

                    // Acknowledge by writing 0 to reset_request
                    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                } else if self.personality == HostPersonality::UX1200 {
                    // Under Sun-UX (ivory_life.c:235-247), host unconditionally acknowledges reset_request
                    // even when no kernel words are present.
                    bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                }
            }
            ResetRequest::FEPReset => {
                bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
                bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()));
                bus.write_word(comm_base + slot::GUEST_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, GuestStatus::Running as u32));
                self.reset_channels(bus);
            }
            ResetRequest::AreYouThere => {
                bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
            }
            ResetRequest::ReadNVRAM => {
                bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
            }
            _ => {}
        }

        // Synchronize run lights from communication area to terminal display
        let run_lights = bus.read_word(comm_base + slot::RUN_LIGHTS).data();
        self.cold_load.terminal.set_run_lights(run_lights);

        // Read and clear guest-to-host signals, dispatching to signaled channels
        let g2h = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
        if g2h != 0 {
            bus.write_word(comm_base + slot::GUEST_TO_HOST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
            if g2h & comm_area::signal::ColdLoadOutputSignal != 0 {
                self.cold_load.poll(bus);
            }
            if g2h & comm_area::signal::ConsoleOutputSignal != 0 {
                self.console.poll(bus);
            }
            if g2h & comm_area::signal::DiskSignal != 0 {
                self.disk.poll(bus);
            }
            if g2h & comm_area::signal::NetworkSignal != 0 {
                self.network.poll(bus);
            }
        }

        // Periodic background polling for all active channels
        self.cold_load.poll(bus);
        self.console.poll(bus);
        self.disk.poll(bus);
        self.host_file.poll(bus);
        self.network.poll(bus);
        self.scsi.poll(bus);
        self.command.poll(bus);
    }

    /// Read the decoded FEP communication status from shared memory (slot 39).
    pub fn read_fep_status(&self, bus: &SystemBus) -> FepCommStatus {
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + slot::FEP_STATUS).data();
        FepCommStatus::from_u32(word_val)
    }

    /// Write the FEP communication status into shared memory (slot 39).
    pub fn write_fep_status(&self, bus: &mut SystemBus, status: FepCommStatus) {
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        bus.write_word(
            comm_base + slot::FEP_STATUS,
            Word::new(CdrCode::Next, DataType::Fixnum, status.to_u32()),
        );
    }

    /// Read the device PROM reset request count from shared memory (slot 195).
    pub fn read_device_prom_reset_request_count(&self, bus: &SystemBus) -> u32 {
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        bus.read_word(comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT).data()
    }

    /// Set the device PROM reset request count in shared memory (slot 195).
    pub fn set_device_prom_reset_request_count(&self, bus: &mut SystemBus, count: u32) {
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        bus.write_word(
            comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT,
            Word::new(CdrCode::Next, DataType::Fixnum, count),
        );
    }

    /// Pulse the VME mailbox register (simulating host IVORYINIT or IVORYRESET ioctl).
    pub fn pulse_mailbox(&mut self, bus: &mut SystemBus, command: u32) {
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        match command {
            comm_area::vme::MERLIN_VME_MAILBOX_INIT => {
                bus.write_word(
                    comm_base + slot::RESET_REQUEST,
                    Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32),
                );
                bus.write_word(
                    comm_base + slot::FEP_STATUS,
                    Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Halted).to_u32()),
                );
                bus.write_word(
                    comm_base + slot::GUEST_STATUS,
                    Word::new(CdrCode::Next, DataType::Fixnum, GuestStatus::Initializing as u32),
                );
            }
            comm_area::vme::MERLIN_VME_MAILBOX_RESET => {
                bus.write_word(
                    comm_base + slot::RESET_REQUEST,
                    Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32),
                );
            }
            _ => {}
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use ivory_rom::RomImage;

    #[test]
    fn test_comm_area_initialization_macivory_and_ux1200() {
        let mut bus = SystemBus::new(RomImage::empty());

        // Test MacIvory personality
        let _ls_mac = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        assert_eq!(bus.read_word(comm_base + slot::IDENTIFIER).data(), comm_area::MAGIC_IDENTIFIER_DBME);
        assert_eq!(bus.read_word(comm_base + slot::SYSTEM_TYPE).data(), SystemType::MacIvory3 as u32);
        assert_eq!(bus.read_word(Address(0o777400001)).data(), SystemType::MacIvory3 as u32);

        // Test UX1200 personality
        let _ls_ux = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 1);
        assert_eq!(bus.read_word(comm_base + slot::SYSTEM_TYPE).data(), SystemType::UX1200S as u32);
        assert_eq!(bus.read_word(Address(0o777400001)).data(), SystemType::UX1200S as u32);

        // Verify FEPCommArea initialized
        assert_eq!(bus.read_word(Address(comm_area::FEP_COMM_AREA_ADDRESS + 0)).data(), 330);
        assert_eq!(bus.read_word(Address(comm_area::FEP_COMM_AREA_ADDRESS + 1)).data(), SystemType::UX1200S as u32);
        assert_eq!(bus.read_word(Address(comm_area::FEP_COMM_AREA_ADDRESS + 2)).data(), 1);
    }

    #[test]
    fn test_channel_table_linked_list() {
        let mut bus = SystemBus::new(RomImage::empty());
        let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        let cold_ptr = bus.read_word(comm_base + slot::CHANNEL_TABLE).data();
        assert_ne!(cold_ptr, NULL_EMB_PTR);

        // Channel 1: ColdLoad
        let cold_addr = comm_area::from_emb_ptr(cold_ptr);
        assert_eq!(bus.read_word(cold_addr + 0).data(), cold_load::EMB_COLD_LOAD_CHANNEL_TYPE);
        let console_ptr = bus.read_word(cold_addr + 2).data();
        assert_ne!(console_ptr, NULL_EMB_PTR);

        // Channel 2: Console / X11
        let console_addr = comm_area::from_emb_ptr(console_ptr);
        assert_eq!(bus.read_word(console_addr + 0).data(), console::EMB_CONSOLE_CHANNEL_TYPE);
        let disk_ptr = bus.read_word(console_addr + 2).data();
        assert_ne!(disk_ptr, NULL_EMB_PTR);

        // Channel 3: Disk
        let disk_addr = comm_area::from_emb_ptr(disk_ptr);
        assert_eq!(bus.read_word(disk_addr + 0).data(), disk::EMB_DISK_CHANNEL_TYPE);
        let hf_ptr = bus.read_word(disk_addr + 2).data();
        assert_ne!(hf_ptr, NULL_EMB_PTR);

        // Channel 4: HostFile
        let hf_addr = comm_area::from_emb_ptr(hf_ptr);
        assert_eq!(bus.read_word(hf_addr + 0).data(), host_file::EMB_HOST_FILE_CHANNEL_TYPE);
        let net_ptr = bus.read_word(hf_addr + 2).data();
        assert_ne!(net_ptr, NULL_EMB_PTR);

        // Channel 5: Network
        let net_addr = comm_area::from_emb_ptr(net_ptr);
        assert_eq!(bus.read_word(net_addr + 0).data(), network::EMB_NETWORK_CHANNEL_TYPE);
        let scsi_ptr = bus.read_word(net_addr + 2).data();
        assert_ne!(scsi_ptr, NULL_EMB_PTR);

        // Channel 6: SCSI
        let scsi_addr = comm_area::from_emb_ptr(scsi_ptr);
        assert_eq!(bus.read_word(scsi_addr + 0).data(), scsi::EMB_SCSI_CHANNEL_TYPE);
        let cmd_ptr = bus.read_word(scsi_addr + 2).data();
        assert_ne!(cmd_ptr, NULL_EMB_PTR);

        // Channel 7: Command / RPC (ends list)
        let cmd_addr = comm_area::from_emb_ptr(cmd_ptr);
        assert_eq!(bus.read_word(cmd_addr + 0).data(), command::EMB_COMMAND_CHANNEL_TYPE);
        assert_eq!(bus.read_word(cmd_addr + 2).data(), NULL_EMB_PTR);
    }

    #[test]
    fn test_disk_channel_read_write() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

        // Setup a buffer in communication memory
        let buf_addr = Address(0o001040000);
        for i in 0..256 {
            bus.write_word(buf_addr + i, Word::new(CdrCode::Next, DataType::Fixnum, 0xAABB_0000 + i));
        }

        // Setup Write command block
        let cmd_addr = Address(0o001050000);
        bus.write_word(cmd_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // id
        bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, disk::DiskCmd::Write.opcode()));
        bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 5)); // page 5
        bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // count = 1 page
        bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // n_addresses = 1
        bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
        bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 256));

        // Enqueue command & poll
        ls.disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
        ls.poll(&mut bus);

        // Verify command completed with WonStatus
        let finished_ptr = ls.disk.status_queue.take_word(&mut bus).unwrap();
        assert_eq!(finished_ptr, to_emb_ptr(cmd_addr));
        assert_eq!(bus.read_word(cmd_addr + 6).data(), disk::DiskStatus::Won as u32);

        // Now clear buffer and read back from disk page 5
        for i in 0..256 {
            bus.write_word(buf_addr + i, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        }
        bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, disk::DiskCmd::Read.opcode()));
        ls.disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
        ls.poll(&mut bus);

        assert_eq!(bus.read_word(cmd_addr + 6).data(), disk::DiskStatus::Won as u32);
        assert_eq!(bus.read_word(buf_addr + 0).data(), 0xAABB_0000);
        assert_eq!(bus.read_word(buf_addr + 42).data(), 0xAABB_0000 + 42);
    }

    #[test]
    fn test_console_channel_noop() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

        let cmd_addr = Address(0o001070000);
        bus.write_word(cmd_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, console::ConsoleOpcode::NoOp.opcode()));
        bus.write_word(cmd_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 999)); // initial non-zero result

        ls.console.output_request_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
        ls.poll(&mut bus);

        let finished_ptr = ls.console.output_reply_queue.take_word(&mut bus).unwrap();
        assert_eq!(finished_ptr, to_emb_ptr(cmd_addr));
        assert_eq!(bus.read_word(cmd_addr + 1).data(), 0); // ESUCCESS
    }

    #[test]
    fn test_host_file_channel_io() {
        let temp_dir = std::env::temp_dir().join(format!("ivory_test_{}", std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_nanos()));
        let _ = std::fs::create_dir_all(&temp_dir);

        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, Some(&temp_dir), 0);

        // Setup Open Output command
        let cmd_addr = Address(0o001060000);
        bus.write_word(cmd_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, host_file::HostFileOpcode::Open.opcode()));
        bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // direction = Output
        let filename = "test.txt";
        bus.write_word(cmd_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, filename.len() as u32));
        host_file::HostFileChannel::write_bytes_to_memory(&mut bus, cmd_addr + 7, filename.as_bytes());

        ls.host_file.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
        ls.poll(&mut bus);

        let ref_num = bus.read_word(cmd_addr + 2).data();
        assert_ne!(ref_num, 0);
        assert_eq!(bus.read_word(cmd_addr + 3).data(), host_file::HostFileError::NoError as u32);

        // Write data "Hello Ivory"
        let data = b"Hello Ivory";
        bus.write_word(cmd_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, host_file::HostFileOpcode::WriteData.opcode()));
        bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // position
        bus.write_word(cmd_addr + 6, Word::new(CdrCode::Next, DataType::Fixnum, data.len() as u32));
        host_file::HostFileChannel::write_bytes_to_memory(&mut bus, cmd_addr + 7, data);

        ls.host_file.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(cmd_addr + 3).data(), host_file::HostFileError::NoError as u32);

        // Close file
        bus.write_word(cmd_addr + 0, Word::new(CdrCode::Next, DataType::Fixnum, host_file::HostFileOpcode::Close.opcode()));
        ls.host_file.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(cmd_addr + 3).data(), host_file::HostFileError::NoError as u32);

        // Verify written file exists on host
        let content = std::fs::read(temp_dir.join(filename)).unwrap();
        assert_eq!(content, data);

        let _ = std::fs::remove_dir_all(&temp_dir);
    }

    #[test]
    fn test_embed_h_slot_alignment() {
        assert_eq!(slot::CHANNEL_TABLE, 21);
        assert_eq!(slot::BOOT_DISK_CHANNEL, 22);
        assert_eq!(slot::COLD_LOAD_CHANNEL, 23);
        assert_eq!(slot::COMMAND_CHANNEL, 24);
        assert_eq!(slot::RESET_REQUEST, 32);
        assert_eq!(slot::FEP_STATUS, 39);
        assert_eq!(slot::SIGNAL_INTERRUPT_VECTOR, 41);
        assert_eq!(slot::GUEST_STATUS, 58);

        let mut bus = SystemBus::new(RomImage::empty());
        let _ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        assert_ne!(bus.read_word(comm_base + slot::CHANNEL_TABLE).data(), NULL_EMB_PTR);
        assert_ne!(bus.read_word(comm_base + slot::BOOT_DISK_CHANNEL).data(), NULL_EMB_PTR);
        assert_ne!(bus.read_word(comm_base + slot::COLD_LOAD_CHANNEL).data(), NULL_EMB_PTR);
        assert_ne!(bus.read_word(comm_base + slot::COMMAND_CHANNEL).data(), NULL_EMB_PTR);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), ResetRequest::NoReset as u32);
        assert_eq!(bus.read_word(comm_base + slot::FEP_STATUS).data(), FepCommStatus::new(FEPStatus::Halted).to_u32());
        assert_eq!(bus.read_word(comm_base + slot::SIGNAL_INTERRUPT_VECTOR).data(), 0);
        assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Initializing as u32);
    }

    #[test]
    fn test_fep_reset_handshake_and_queue_flush_mod() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);

        // Put some dummy data and indices in active channel queues
        ls.cold_load.keyboard_queue.set_put_index(&mut bus, 10);
        ls.cold_load.keyboard_queue.set_take_index(&mut bus, 5);
        ls.cold_load.display_queue.set_put_index(&mut bus, 20);
        ls.cold_load.display_queue.set_take_index(&mut bus, 10);
        ls.cold_load.pending_keys.push_back('A');
        ls.cold_load.pending_keys.push_back('B');

        ls.disk.command_queue.set_put_index(&mut bus, 8);
        ls.disk.command_queue.set_take_index(&mut bus, 4);
        ls.disk.status_queue.set_put_index(&mut bus, 6);
        ls.disk.status_queue.set_take_index(&mut bus, 2);

        ls.host_file.command_queue.set_put_index(&mut bus, 7);
        ls.host_file.reply_queue.set_put_index(&mut bus, 3);

        ls.scsi.command_queue.set_put_index(&mut bus, 9);
        ls.scsi.reply_queue.set_put_index(&mut bus, 4);

        ls.console.output_request_queue.set_put_index(&mut bus, 12);
        ls.console.output_reply_queue.set_put_index(&mut bus, 11);

        ls.network.xmit_guest_to_host_queue.set_put_index(&mut bus, 15);
        ls.network.recv_guest_to_host_queue.set_put_index(&mut bus, 14);

        ls.command.guest_to_host_queue.set_put_index(&mut bus, 18);
        ls.command.host_to_guest_queue.set_put_index(&mut bus, 17);

        // Guest issues FEPReset (-1)
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));

        // Poll life support
        ls.poll(&mut bus);

        // Verify:
        // 1. ResetRequest cleared to NoReset (0)
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), ResetRequest::NoReset as u32);
        // 2. FEP_STATUS set to Running
        let fep_st = FepCommStatus::from_u32(bus.read_word(comm_base + slot::FEP_STATUS).data());
        assert_eq!(fep_st.status, FEPStatus::Running);
        // 3. GUEST_STATUS set to Running (5)
        assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Running as u32);
        // 4. Queues flushed across channels
        assert_eq!(ls.cold_load.keyboard_queue.put_index(&bus), 0);
        assert_eq!(ls.cold_load.keyboard_queue.take_index(&bus), 0);
        assert_eq!(ls.cold_load.display_queue.put_index(&bus), 0);
        assert_eq!(ls.cold_load.display_queue.take_index(&bus), 0);
        assert!(ls.cold_load.pending_keys.is_empty());

        assert_eq!(ls.disk.command_queue.put_index(&bus), 0);
        assert_eq!(ls.disk.command_queue.take_index(&bus), 0);
        assert_eq!(ls.disk.status_queue.put_index(&bus), 0);
        assert_eq!(ls.disk.status_queue.take_index(&bus), 0);

        assert_eq!(ls.host_file.command_queue.put_index(&bus), 0);
        assert_eq!(ls.host_file.reply_queue.put_index(&bus), 0);

        assert_eq!(ls.scsi.command_queue.put_index(&bus), 0);
        assert_eq!(ls.scsi.reply_queue.put_index(&bus), 0);

        assert_eq!(ls.console.output_request_queue.put_index(&bus), 0);
        assert_eq!(ls.console.output_reply_queue.put_index(&bus), 0);

        assert_eq!(ls.network.xmit_guest_to_host_queue.put_index(&bus), 0);
        assert_eq!(ls.network.recv_guest_to_host_queue.put_index(&bus), 0);

        assert_eq!(ls.command.guest_to_host_queue.put_index(&bus), 0);
        assert_eq!(ls.command.host_to_guest_queue.put_index(&bus), 0);
    }

    #[test]
    fn test_device_prom_and_ifep_kernel_memory_mapping_seamless() {
        assert_eq!(LifeSupportManager::DEVICE_PROM_WORDS, 17120);
        assert_eq!(LifeSupportManager::IFEP_KERNEL_WORDS, 49019);
        assert_eq!(LifeSupportManager::KERNEL_RAM_START, 0o777441340);
        assert_eq!(LifeSupportManager::KERNEL_RAM_END, 0o777601132);
        assert_eq!(LifeSupportManager::KERNEL_RAM_END, LifeSupportManager::KERNEL_RAM_START + LifeSupportManager::IFEP_KERNEL_WORDS - 1);

        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

        // Verify allow_rom_writes is true
        assert!(bus.allow_rom_writes);

        // Load synthetic kernel words
        let dummy_words = vec![
            Word::new(CdrCode::Next, DataType::Fixnum, 0x1111_2222),
            Word::new(CdrCode::Next, DataType::Fixnum, 0x3333_4444),
        ];
        let rom = RomImage::from_bytes(vec![
            0x11, 0x11, 0x08, 0x22, 0x22,
            0x33, 0x33, 0x08, 0x44, 0x44,
        ]).unwrap();
        ls.load_kernel_rom(&mut bus, &rom);

        // Verify first word loaded at KERNEL_RAM_START (0o777441340)
        assert_eq!(bus.read_word(Address(LifeSupportManager::KERNEL_RAM_START)).data(), dummy_words[0].data());
        assert_eq!(bus.read_word(Address(LifeSupportManager::KERNEL_RAM_START + 1)).data(), dummy_words[1].data());

        // Verify writing and reading back at end of kernel RAM and across to 0o777601232
        let end_word = Word::new(CdrCode::Next, DataType::Fixnum, 0xCAFE_BABE);
        bus.write_word(Address(LifeSupportManager::KERNEL_RAM_END), end_word);
        assert_eq!(bus.read_word(Address(LifeSupportManager::KERNEL_RAM_END)), end_word);

        let extended_word = Word::new(CdrCode::Next, DataType::Fixnum, 0xDEAD_BEEF);
        bus.write_word(Address(0o777601232), extended_word);
        assert_eq!(bus.read_word(Address(0o777601232)), extended_word);
    }

    #[test]
    fn test_fep_comm_status_bitfield_encoding() {
        let halted = FepCommStatus::new(FEPStatus::Halted);
        let halted_u32 = halted.to_u32();
        assert_eq!((halted_u32 & 0xFF) as u8 as i8, -1);
        let decoded_halted = FepCommStatus::from_u32(halted_u32);
        assert_eq!(decoded_halted.status, FEPStatus::Halted);
        assert!(!decoded_halted.cursor);
        assert!(!decoded_halted.busy);

        let mut running = FepCommStatus::new(FEPStatus::Running);
        running.cursor = true;
        running.busy = true;
        running.error = false;
        running.lisp_is_loaded = true;
        let running_u32 = running.to_u32();
        assert_eq!(running_u32 & 0xFF, 0);
        assert_ne!(running_u32 & (1 << 8), 0);
        assert_ne!(running_u32 & (1 << 9), 0);
        assert_eq!(running_u32 & (1 << 10), 0);
        assert_ne!(running_u32 & (1 << 11), 0);

        let decoded_running = FepCommStatus::from_u32(running_u32);
        assert_eq!(decoded_running.status, FEPStatus::Running);
        assert!(decoded_running.cursor);
        assert!(decoded_running.busy);
        assert!(!decoded_running.error);
        assert!(decoded_running.lisp_is_loaded);
    }

    #[test]
    fn test_device_prom_reset_request_count_tracking() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
        ls.kernel_rom_words = vec![Word::new(CdrCode::Next, DataType::Fixnum, 0x49465020)];
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);

        // Initial count is 0
        let count_addr = comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT;
        assert_eq!(bus.read_word(count_addr).data(), 0);

        // BootReset request increments count to 1 and clears reset_request to 0
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(count_addr).data(), 1);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

        // DevicePROMReset request increments count to 2 and clears reset_request to 0
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(count_addr).data(), 2);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

        // FEPReset clears reset_request, transitions status to Running, but does NOT increment device_prom count
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(count_addr).data(), 2);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
        assert_eq!(bus.read_word(comm_base + slot::GUEST_STATUS).data(), GuestStatus::Running as u32);
        let fep_stat = FepCommStatus::from_u32(bus.read_word(comm_base + slot::FEP_STATUS).data());
        assert_eq!(fep_stat.status, FEPStatus::Running);
    }

    #[test]
    fn test_dynamic_prom_sizing_ux1200() {
        // Construct simulated 18,464-word Solstice Device-PROM
        let mut prom_bytes = vec![0u8; LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize * 5];
        // Word 0: "IFP " HeaderForward: [0x49, 0x46, 0x18, 0x50, 0x20]
        prom_bytes[0] = 0x49;
        prom_bytes[1] = 0x46;
        prom_bytes[2] = 0x18;
        prom_bytes[3] = 0x50;
        prom_bytes[4] = 0x20;
        let prom_image = RomImage::from_bytes(prom_bytes).unwrap();
        let mut bus = SystemBus::new(prom_image);

        // Load dummy kernel words
        let kernel_bytes = vec![
            0x49, 0x46, 0x18, 0x50, 0x20, // Word 0: "IFP "
            0xCA, 0xFE, 0x08, 0xBA, 0xBE, // Word 1: 0xCAFE_BABE
        ];
        let kernel_image = RomImage::from_bytes(kernel_bytes).unwrap();

        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
        ls.load_kernel_rom(&mut bus, &kernel_image);

        // Verify kernel words are placed at UX1200_KERNEL_RAM_START (0o777444040)
        let k_start = Address(LifeSupportManager::UX1200_KERNEL_RAM_START);
        assert_eq!(bus.read_word(k_start).data(), 0x49465020);
        assert_eq!(bus.read_word(k_start + 1).data(), 0xCAFE_BABE);

        // Verify that MacIvory kernel start (0o777441340) is inside Device PROM and NOT overwritten
        let mac_k_start = Address(LifeSupportManager::KERNEL_RAM_START);
        assert_eq!(bus.read_word(mac_k_start).data(), 0); // Still 0 from PROM
    }

    #[test]
    fn test_device_prom_reset_request_unconditional_ack_when_kernel_empty() {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
        // Do NOT populate ls.kernel_rom_words (it is empty)
        assert!(ls.kernel_rom_words.is_empty());
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        let count_addr = comm_base + slot::DEVICE_PROM_RESET_REQUEST_COUNT;

        // BootReset request increments count to 1 and clears reset_request to 0 even with empty kernel
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(count_addr).data(), 1);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

        // DevicePROMReset request increments count to 2 and clears reset_request to 0 even with empty kernel
        bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32));
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(count_addr).data(), 2);
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    }
}

//! Front End Processor (FEP) subsystem for Symbolics XL1200.
//!
//! On physical XL1200 machines, the FEP handles hardware bootstrap,
//! diagnostics, console communication, and system bus initialization.

use ivory_core::address::Address;

/// FEP communication area constants in physical memory.
pub struct FepCommArea;

impl FepCommArea {
    /// FEP code, data, and stacks (256K words): octal 000000000 .. 000777777
    pub const CODE_START: Address = Address(0o000000000);
    pub const CODE_END: Address = Address(0o000777777);

    /// Trap vectors: octal 001000000 .. 001007777
    pub const TRAP_VECTOR_START: Address = Address(0o001000000);
    pub const TRAP_VECTOR_END: Address = Address(0o001007777);

    /// FEP communication area: octal 001011000 .. 001011004
    pub const COMM_START: Address = Address(0o001011000);
    pub const COMM_END: Address = Address(0o001011004);
}

/// Simulated FEP controller for console and bootstrap control.
pub struct FepController {
    pub enabled: bool,
    pub console_buffer: String,
}

impl Default for FepController {
    fn default() -> Self {
        Self::new()
    }
}

impl FepController {
    pub fn new() -> Self {
        Self {
            enabled: true,
            console_buffer: String::new(),
        }
    }

    /// Log character sent to FEP console.
    pub fn put_char(&mut self, ch: char) {
        self.console_buffer.push(ch);
        print!("{ch}");
    }
}

use std::collections::HashMap;
use std::io::{Read, Seek, Write};
use anyhow::{Context, Result};
use ivory_disasm::flod::FlodFile;
use ivory_disk::fepfs::Fepfs;
use crate::bus::SystemBus;

/// An authentic FEP command entry (from resident firmware or a .flod overlay).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FepCommand {
    pub name: String,
    pub doc: String,
    pub entry_address: Address,
}

/// Metadata and command summary for a loaded .flod overlay.
#[derive(Debug, Clone)]
pub struct FepOverlay {
    pub name: String,
    pub version: u8,
    pub kernel_uid: [u8; 8],
    pub commands: Vec<FepCommand>,
    pub total_words: usize,
}

/// Dynamic manager for FEP overlays and the active command table.
pub struct FepManager {
    pub commands: HashMap<String, FepCommand>,
    pub command_table: HashMap<String, FepCommand>,
    pub loaded_overlays: Vec<FepOverlay>,
}

impl Default for FepManager {
    fn default() -> Self {
        Self::new()
    }
}

impl FepManager {
    /// Create a new FEP manager populated with resident commands.
    pub fn new() -> Self {
        let mut mgr = Self {
            commands: HashMap::new(),
            command_table: HashMap::new(),
            loaded_overlays: Vec::new(),
        };
        mgr.register_resident_commands();
        mgr
    }

    fn register_command(&mut self, name: &str, doc: &str, entry_address: Address) {
        let cmd = FepCommand {
            name: name.to_string(),
            doc: doc.to_string(),
            entry_address,
        };
        let key = name.to_ascii_uppercase();
        self.commands.insert(key.clone(), cmd.clone());
        self.command_table.insert(key, cmd);
    }

    fn register_resident_commands(&mut self) {
        let resident = [
            ("Show Status", "Display processor state, registers, and memory"),
            ("Hello", "Process hello.boot startup script"),
            ("Help", "Display resident FEP command summary"),
            ("?", "Display resident FEP command summary"),
            ("Boot", "Boot machine using specified boot file"),
            ("Scan", "Scan and load an IFEP overlay (.flod)"),
            ("Show Version", "Display FEP kernel software and PROM versions"),
            ("Clear Screen", "Clear console screen"),
        ];
        for (name, doc) in resident {
            self.register_command(name, doc, Address(0));
        }
    }

    /// Load an overlay from raw bytes and copy sections into Zone 31 physical RAM.
    pub fn load_overlay_bytes(&mut self, bus: &mut SystemBus, bytes: &[u8]) -> Result<FepOverlay> {
        let flod = FlodFile::parse(bytes).context("Failed to parse FLOD overlay")?;

        // Copy each load section into Zone 31 physical RAM
        for section in &flod.sections {
            let pma = bus.normalize_pma(section.load_address);
            for (i, word) in section.words.iter().enumerate() {
                bus.write_word(Address(pma + i as u32), *word);
            }
        }

        let mut overlay_commands = Vec::new();
        for cmd in &flod.commands {
            let fep_cmd = FepCommand {
                name: cmd.name.clone(),
                doc: cmd.doc.clone(),
                entry_address: cmd.entry_address,
            };
            self.register_command(&cmd.name, &cmd.doc, cmd.entry_address);
            overlay_commands.push(fep_cmd);
        }

        let overlay = FepOverlay {
            name: String::new(),
            version: flod.version,
            kernel_uid: flod.kernel_uid,
            commands: overlay_commands,
            total_words: flod.total_words(),
        };
        self.loaded_overlays.push(overlay.clone());
        Ok(overlay)
    }

    /// Load an overlay directly from an open Fepfs instance.
    pub fn load_overlay_from_fepfs<T: Read + Write + Seek>(
        &mut self,
        bus: &mut SystemBus,
        fepfs: &mut Fepfs<T>,
        filename: &str,
    ) -> Result<FepOverlay> {
        let bytes = fepfs
            .read_file_bswapped(filename)
            .with_context(|| format!("Failed to read overlay file '{}' from FEPFS", filename))?;
        let mut overlay = self.load_overlay_bytes(bus, &bytes)?;
        overlay.name = filename.to_string();
        Ok(overlay)
    }

    /// Lookup a command by name with case-insensitive exact and prefix matching.
    pub fn lookup_command(&self, input: &str) -> Option<&FepCommand> {
        let clean = input.trim().to_ascii_uppercase();
        if let Some(cmd) = self.commands.get(&clean) {
            return Some(cmd);
        }
        // Prefix match
        let matches: Vec<&FepCommand> = self
            .commands
            .iter()
            .filter(|(k, _)| k.starts_with(&clean))
            .map(|(_, v)| v)
            .collect();
        if matches.len() == 1 {
            Some(matches[0])
        } else {
            None
        }
    }
}

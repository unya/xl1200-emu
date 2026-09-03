//! CLI tool to disassemble Symbolics Ivory ROM images and code streams.

use anyhow::{Context, Result};
use clap::Parser;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use std::path::PathBuf;

#[derive(Parser, Debug)]
#[command(author, version, about = "Disassemble Symbolics Ivory instruction streams and ROMs")]
struct Args {
    /// Path to combined ROM dump binary (or .bin)
    #[arg(short, long, default_value = "ivory-fep-roms/fep330/rom.dump")]
    rom: PathBuf,

    /// Start address (supports octal prefix 0o... or plain octal like 777400100)
    #[arg(short, long, default_value = "0o777400100")]
    address: String,

    /// Number of words to disassemble
    #[arg(short = 'n', long, default_value = "32")]
    count: usize,
}

fn parse_octal_address(s: &str) -> Result<Address> {
    let cleaned = s.trim().trim_start_matches("0o").trim_start_matches("0O");
    let val = u32::from_str_radix(cleaned, 8)
        .or_else(|_| u32::from_str_radix(s.trim().trim_start_matches("0x").trim_start_matches("0X"), 16))
        .context(format!("Failed to parse address '{s}' as octal or hex"))?;
    Ok(Address(val))
}

fn main() -> Result<()> {
    tracing_subscriber::fmt::init();
    let args = Args::parse();

    let start_addr = parse_octal_address(&args.address)?;
    println!("Loading ROM from: {}", args.rom.display());
    let rom = RomImage::from_dump_file(&args.rom)
        .context("Failed to load ROM image")?;

    println!("Disassembling {} words starting at {} (reset vector = 0o777400100):", args.count, start_addr);
    println!("{:-<70}", "");

    for i in 0..args.count {
        let current_addr = start_addr + (i as u32);
        if let Some(word) = rom.read_word(current_addr) {
            let disasm_line = ivory_disasm::disassemble_word(current_addr, word);
            let raw_half = rom.read_halfword(current_addr.boot_rom_offset().unwrap_or(0)).unwrap_or(0);
            println!("{disasm_line}  [raw_half={raw_half:#06x}]");
        } else {
            println!("{current_addr}: <Address out of ROM range>");
        }
    }

    Ok(())
}

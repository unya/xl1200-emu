//! CLI tool to disassemble Symbolics Ivory ROM images and code streams.

use anyhow::{Context, Result};
use clap::Parser;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use std::fs;
use std::path::PathBuf;

#[derive(Parser, Debug)]
#[command(author, version, about = "Disassemble Symbolics Ivory instruction streams and ROMs")]
struct Args {
    /// Path to combined ROM dump binary (or .bin)
    #[arg(short, long)]
    rom: Option<PathBuf>,

    /// Path to lower 64K PROM (Part 115988)
    #[arg(long)]
    rom1: Option<PathBuf>,

    /// Path to upper 64K PROM (Part 115989)
    #[arg(long)]
    rom2: Option<PathBuf>,

    /// Start address (supports octal prefix 0o... or plain octal like 777400100)
    #[arg(short, long, default_value = "0o777400100")]
    address: String,

    /// Number of words to disassemble
    #[arg(short = 'n', long, default_value = "32")]
    count: usize,

    /// Disassemble the reset entry routine directly
    #[arg(long)]
    reset_routine: bool,

    /// List all recovered driver names and symbols
    #[arg(long)]
    list_symbols: bool,

    /// List all discovered compiled functions
    #[arg(long)]
    list_functions: bool,

    /// Dump all continuous ASCII strings from ROM payloads
    #[arg(long)]
    strings: bool,

    /// Search across ROM strings, symbols, and instructions for a pattern
    #[arg(long)]
    search: Option<String>,

    /// Compare driver Flavor classes between primary ROM and specified secondary ROM
    #[arg(long)]
    diff_drivers: Option<PathBuf>,

    /// Generate complete Markdown documentation report to specified file
    #[arg(long)]
    generate_markdown: Option<PathBuf>,

    /// Title for generated documentation report
    #[arg(long, default_value = "Symbolics Ivory Boot ROM")]
    title: String,

    /// Revision string for generated documentation report
    #[arg(long, default_value = "IFEP prom")]
    revision: String,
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

    let rom = if let (Some(r1), Some(r2)) = (&args.rom1, &args.rom2) {
        println!("Loading paired PROMs: {} and {}", r1.display(), r2.display());
        RomImage::from_pair_files(r1, r2).context("Failed to load paired ROM files")?
    } else if let Some(r) = &args.rom {
        println!("Loading ROM from: {}", r.display());
        RomImage::from_dump_file(r).context("Failed to load ROM image")?
    } else {
        let default_path = PathBuf::from("ivory-fep-roms/fep330/rom.dump");
        println!("No ROM path specified; loading default: {}", default_path.display());
        RomImage::from_dump_file(&default_path).context("Failed to load default ROM image")?
    };

    println!("[*] ROM loaded: {} 40-bit words ({} bytes)", rom.word_count(), rom.bytes().len());

    if let Some(md_path) = &args.generate_markdown {
        println!("[*] Generating Markdown report to: {}", md_path.display());
        let report = ivory_disasm::generate_markdown_report(&rom, &args.title, &args.revision);
        fs::write(md_path, report).context("Failed to write Markdown report")?;
        println!("[*] Report successfully written to {}", md_path.display());
        return Ok(());
    }

    if args.list_symbols {
        let symbols = ivory_disasm::extract_symbols(&rom);
        println!("\n=== Found {} Driver Symbols & Strings ===", symbols.len());
        for s in &symbols {
            println!("  [{:#06x} / {}] {}", s.word_index, s.address, s.name);
        }
        return Ok(());
    }

    if args.strings {
        let strings = ivory_disasm::extract_all_strings(&rom, 4);
        println!("\n=== Found {} ASCII Strings (length >= 4) ===", strings.len());
        for s in &strings {
            println!("  [{:#06x} / {}] ({:?}) \"{}\"", s.word_index, s.address, s.tag, s.text);
        }
        return Ok(());
    }

    if let Some(pattern) = &args.search {
        let matches = ivory_disasm::search_rom(&rom, pattern);
        println!("\n=== Search Results for '{pattern}': {} matches ===", matches.len());
        for m in &matches {
            println!("  [{:#06x} / {}] [{}] {}", m.word_index, m.address, m.match_type, m.description);
        }
        return Ok(());
    }

    if let Some(other_path) = &args.diff_drivers {
        let other_rom = RomImage::from_dump_file(other_path)
            .context(format!("Failed to load secondary ROM from {}", other_path.display()))?;

        let syms1 = ivory_disasm::extract_symbols(&rom);
        let syms2 = ivory_disasm::extract_symbols(&other_rom);

        // Collect driver class names (starting with 'P', min length 4)
        use std::collections::BTreeSet;
        let mut all_names = BTreeSet::new();

        let mut map1 = std::collections::BTreeMap::new();
        for s in syms1 {
            let clean = s.name.trim_start_matches('P');
            if clean.len() >= 3 && clean.chars().all(|c| c.is_ascii_uppercase() || c == '-' || c == '&') {
                all_names.insert(clean.to_string());
                map1.insert(clean.to_string(), s.address);
            }
        }

        let mut map2 = std::collections::BTreeMap::new();
        for s in syms2 {
            let clean = s.name.trim_start_matches('P');
            if clean.len() >= 3 && clean.chars().all(|c| c.is_ascii_uppercase() || c == '-' || c == '&') {
                all_names.insert(clean.to_string());
                map2.insert(clean.to_string(), s.address);
            }
        }

        println!("\n=== Comparing Driver Flavor Classes ===");
        println!("Primary: {} ({} words) | Secondary: {} ({} words)",
            args.rom.as_ref().map(|p| p.display().to_string()).unwrap_or_else(|| "default".to_string()),
            rom.word_count(),
            other_path.display(),
            other_rom.word_count()
        );
        println!("{:-<95}", "");
        println!("{:<36} | {:<22} | {:<22} | Status", "Driver Flavor Class", "Primary ROM", "Secondary ROM");
        println!("{:-<95}", "");

        for name in all_names {
            let p1 = map1.get(&name);
            let p2 = map2.get(&name);

            let s1 = match p1 {
                Some(a) => format!("{}", a),
                None => "-".to_string(),
            };
            let s2 = match p2 {
                Some(a) => format!("{}", a),
                None => "-".to_string(),
            };

            let status = match (p1.is_some(), p2.is_some()) {
                (true, true) => "Common",
                (true, false) => "Primary Only",
                (false, true) => "Secondary Only",
                _ => unreachable!(),
            };

            println!("{:<36} | {:<22} | {:<22} | {}", name, s1, s2, status);
        }
        println!("{:-<95}", "");
        return Ok(());
    }

    if args.list_functions {
        let funcs = ivory_disasm::extract_functions(&rom);
        println!("\n=== Found {} Compiled Functions ===", funcs.len());
        for f in &funcs {
            println!("  Header: {} | Entry: {} | Total: {} words | Suffix: {} words",
                f.header_address, f.entry_address, f.total_size, f.suffix_size);
        }
        return Ok(());
    }

    if args.reset_routine {
        let reset_word = rom.read_reset_vector().unwrap_or_default();
        let raw_data = reset_word.data();
        let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) as usize;
        let target_addr = Address::BOOT_ROM_START + (target_idx as u32);
        println!("\nDisassembling Reset Routine at {} (word index {:#06x}):", target_addr, target_idx);
        println!("{:-<70}", "");
        for i in 0..args.count {
            let addr = target_addr + (i as u32);
            if let Some(w) = rom.read_word_at_index(target_idx + i) {
                println!("{}", ivory_disasm::disassemble_word(addr, w));
            }
        }
        return Ok(());
    }

    let start_addr = parse_octal_address(&args.address)?;
    println!("\nDisassembling {} words starting at {}:", args.count, start_addr);
    println!("{:-<70}", "");

    for i in 0..args.count {
        let current_addr = start_addr + (i as u32);
        if let Some(word) = rom.read_word(current_addr) {
            println!("{}", ivory_disasm::disassemble_word(current_addr, word));
        } else {
            println!("{current_addr}: <Address out of ROM range>");
        }
    }

    Ok(())
}

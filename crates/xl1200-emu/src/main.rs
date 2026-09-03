//! CLI entrypoint for Symbolics XL1200 hardware emulator.

use anyhow::{Context, Result};
use clap::Parser;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use std::path::PathBuf;
use xl1200_emu::{IvoryCpu, SystemBus};

#[derive(Parser, Debug)]
#[command(author, version, about = "Symbolics XL1200 Hardware Emulator")]
struct Args {
    /// Path to boot ROM dump file
    #[arg(short, long, default_value = "ivory-fep-roms/fep330/rom.dump")]
    rom: PathBuf,

    /// Number of instruction halfwords to step after reset
    #[arg(short = 's', long, default_value = "16")]
    steps: usize,
}

fn main() -> Result<()> {
    tracing_subscriber::fmt::init();
    let args = Args::parse();

    println!("============================================================");
    println!(" Symbolics XL1200 Hardware Emulator (Ivory Architecture)");
    println!("============================================================");

    println!("[*] Loading Boot ROM from: {}", args.rom.display());
    let rom = RomImage::from_dump_file(&args.rom)
        .context("Failed to load boot ROM image")?;

    let reset_word = rom.read_reset_vector().unwrap_or_default();
    println!("[*] Boot ROM mapped at: {} - {}", Address::BOOT_ROM_START, Address::BOOT_ROM_END);
    println!("[*] CPU Reset Vector (0o777400100): {reset_word}");

    let mut bus = SystemBus::new(rom);
    let mut cpu = IvoryCpu::new();

    println!("[*] Triggering hardware CPU reset...");
    cpu.reset();
    println!("[*] Initial CPU State: PC={}, SP={}, FP={}", cpu.state.pc, cpu.state.sp, cpu.state.fp);

    println!("\n[*] Stepping {} halfword instructions:", args.steps);
    for step_num in 1..=args.steps {
        let pc_before = cpu.state.pc;
        let word_before = bus.read_word(pc_before.address);
        cpu.step(&mut bus).map_err(|e| anyhow::anyhow!(e)).context("Error during CPU execution step")?;
        println!("  Step {step_num:03}: Executed at {pc_before} [{word_before}] -> Next PC: {}", cpu.state.pc);
    }

    println!("\n[*] Stepping complete. Final cycle count: {}", cpu.state.cycle_count);
    Ok(())
}

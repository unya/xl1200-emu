//! CLI entrypoint for Symbolics XL1200 hardware emulator & interactive debugger.

use anyhow::{Context, Result};
use clap::Parser;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use std::path::PathBuf;
use xl1200_emu::{Debugger, EmulatorSnapshot, SystemBus};

#[derive(Parser, Debug)]
#[command(author, version, about = "Symbolics XL1200 Hardware Emulator & Interactive Debugger")]
struct Args {
    /// Target platform model: "xl1200" or "macivory"
    #[arg(short, long, default_value = "xl1200")]
    model: String,

    /// Shortcut flag to select MacIvory coprocessor mode
    #[arg(long)]
    macivory: bool,

    /// Path to boot ROM dump file (defaults to fep330/rom.dump or MacIvory Device-PROM)
    #[arg(short, long)]
    rom: Option<PathBuf>,

    /// Path to IFEP kernel binary (for MacIvory chunk feeder)
    #[arg(long)]
    kernel: Option<PathBuf>,

    /// Number of instruction halfwords to step in batch mode
    #[arg(short = 's', long, default_value = "16")]
    steps: usize,

    /// Launch interactive debugger REPL
    #[arg(short = 'i', long)]
    interactive: bool,

    /// Restore emulator state from a JSON snapshot file
    #[arg(long)]
    restore: Option<PathBuf>,

    /// Save state snapshot on exit or after batch execution
    #[arg(long)]
    save_on_exit: Option<PathBuf>,

    /// Enable cycle-by-cycle instruction execution tracing
    #[arg(short = 't', long)]
    trace: bool,

    /// Output trace log to file
    #[arg(long)]
    trace_file: Option<PathBuf>,

    /// Path to persistent command history file
    #[arg(long)]
    history_file: Option<PathBuf>,

    /// Initial breakpoint address(es) (e.g. 0o777400100)
    #[arg(short = 'b', long, value_delimiter = ',')]
    breakpoints: Vec<String>,
}

fn main() -> Result<()> {
    tracing_subscriber::fmt::init();
    let args = Args::parse();

    let is_macivory = args.macivory || args.model.to_lowercase() == "macivory";

    let default_rom_str = if is_macivory {
        "docs/reference/macivory/fep/Device-PROM"
    } else {
        "ivory-fep-roms/fep330/rom.dump"
    };
    let rom_path = args.rom.clone().unwrap_or_else(|| PathBuf::from(default_rom_str));

    let banner = if is_macivory {
        " Symbolics MacIvory Model 3 Coprocessor Emulator"
    } else {
        " Symbolics XL1200 Hardware Emulator (Ivory Architecture)"
    };

    println!("============================================================");
    println!("{banner}");
    println!("============================================================");
    println!("[*] Platform Model: {}", if is_macivory { "MacIvory (Coprocessor Mode)" } else { "XL1200 (Standalone Hardware)" });

    println!("[*] Loading Boot ROM from: {}", rom_path.display());
    let rom = RomImage::from_dump_file(&rom_path)
        .context(format!("Failed to load boot ROM image from {}", rom_path.display()))?;

    let reset_word = rom.read_reset_vector().unwrap_or_default();
    println!("[*] Boot ROM mapped at: {} - {}", Address::BOOT_ROM_START, Address::BOOT_ROM_END);
    println!("[*] CPU Reset Vector (0o777400100): {reset_word}");

    let bus = SystemBus::new(rom);
    let mut dbg = Debugger::new(bus);

    if is_macivory {
        let default_kernel = PathBuf::from("docs/reference/macivory/fep/IFEP-Kernel");
        let kernel_path = args.kernel.as_ref().unwrap_or(&default_kernel);
        let kernel_bytes = if kernel_path.exists() {
            println!("[*] Loaded MacIvory IFEP kernel for chunk feeder: {}", kernel_path.display());
            Some(std::fs::read(kernel_path)?)
        } else {
            None
        };
        let ls = xl1200_emu::MacIvoryLifeSupport::new(kernel_bytes);
        ls.initialize_memory(&mut dbg.bus);
        println!("[*] MacIvory Life-Support initialized at embCommunicationArea: 0o001011000");
        println!("[*] BootROM communications area initialized at: 0o777400000");
        dbg.macivory = Some(ls);
    }

    if let Some(hist_path) = args.history_file {
        dbg.set_history_path(hist_path);
    }

    if args.trace {
        dbg.tracer.enabled = true;
    }

    if let Some(trace_path) = args.trace_file {
        dbg.tracer.set_file(&trace_path)?;
        dbg.tracer.enabled = true;
        println!("[*] Logging CPU execution trace to: {}", trace_path.display());
    }

    for bp_str in &args.breakpoints {
        let addr = Debugger::parse_address(bp_str)?;
        dbg.breakpoints.push(addr);
        println!("[*] Initial breakpoint set at: {addr}");
    }

    // If restore snapshot requested, restore it now
    if let Some(snapshot_path) = &args.restore {
        println!("[*] Restoring state from snapshot: {}", snapshot_path.display());
        let snapshot = EmulatorSnapshot::load_from_file(snapshot_path)?;
        snapshot.restore(&mut dbg.cpu, &mut dbg.bus, &mut dbg.breakpoints);
        println!("[*] State restored: cycle={}, PC={}", dbg.cpu.state.cycle_count, dbg.cpu.state.pc);
    }

    if args.interactive {
        // Run interactive debugger REPL
        dbg.run_interactive()?;
    } else {
        // Run batch mode execution
        println!("\n[*] Running batch mode: stepping {} halfword instructions:", args.steps);
        dbg.step_n(args.steps).map_err(|e| anyhow::anyhow!(e))?;
        println!("\n[*] Batch stepping complete. Final cycle count: {}", dbg.cpu.state.cycle_count);
    }

    if let Some(save_path) = args.save_on_exit {
        let snapshot = EmulatorSnapshot::capture(&dbg.cpu, &dbg.bus, &dbg.breakpoints);
        snapshot.save_to_file(&save_path)?;
        println!("[*] Final state saved to: {}", save_path.display());
    }

    Ok(())
}

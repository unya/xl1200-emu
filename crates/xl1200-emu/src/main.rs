//! CLI entrypoint for Symbolics XL1200 hardware emulator & interactive debugger.

use anyhow::{Context, Result};
use clap::Parser;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use std::path::PathBuf;
use xl1200_emu::{Debugger, EmulatorSnapshot, HostPersonality, LifeSupportManager, SystemBus};

#[derive(Parser, Debug)]
#[command(author, version, about = "Symbolics XL1200 Hardware Emulator & Interactive Debugger")]
struct Args {
    /// Target platform model: "xl1200", "macivory", or "ux1200"
    #[arg(short, long, default_value = "xl1200")]
    model: String,

    /// Shortcut flag to select MacIvory coprocessor mode
    #[arg(long)]
    macivory: bool,

    /// Shortcut flag to select UX1200 (Solstice / Unix) coprocessor mode
    #[arg(long)]
    ux1200: bool,

    /// Path to boot ROM dump file (defaults to fep330/rom.dump or MacIvory Device-PROM)
    #[arg(short, long)]
    rom: Option<PathBuf>,

    /// Path to IFEP kernel binary (for MacIvory chunk feeder)
    #[arg(long)]
    kernel: Option<PathBuf>,

    /// Path to virtual disk image file (for EmbDiskChannel)
    #[arg(long)]
    disk: Option<PathBuf>,

    /// Path to host filesystem root directory (for EmbHostFileChannel)
    #[arg(long)]
    hostfs: Option<PathBuf>,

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
    let is_ux1200 = args.ux1200 || args.model.to_lowercase() == "ux1200";

    let default_rom_str = if is_macivory || is_ux1200 {
        "docs/reference/macivory/fep/Device-PROM"
    } else {
        "ivory-fep-roms/fep330/rom.dump"
    };
    let rom_path = args.rom.clone().unwrap_or_else(|| PathBuf::from(default_rom_str));

    let banner = if is_macivory {
        " Symbolics MacIvory Model 3 Coprocessor Emulator"
    } else if is_ux1200 {
        " Symbolics UX1200 Coprocessor Emulator (Solstice / SunOS Personality)"
    } else {
        " Symbolics XL1200 Hardware Emulator (Ivory Architecture)"
    };

    println!("============================================================");
    println!("{banner}");
    println!("============================================================");
    let model_str = if is_macivory {
        "MacIvory (Coprocessor Mode)"
    } else if is_ux1200 {
        "UX1200 (Solstice / Unix Coprocessor Mode)"
    } else {
        "XL1200 (Standalone Hardware)"
    };
    println!("[*] Platform Model: {model_str}");

    println!("[*] Loading Boot ROM from: {}", rom_path.display());
    let rom = RomImage::from_dump_file(&rom_path)
        .context(format!("Failed to load boot ROM image from {}", rom_path.display()))?;

    let reset_word = rom.read_reset_vector().unwrap_or_default();
    println!("[*] Boot ROM mapped at: {} - {}", Address::BOOT_ROM_START, Address::BOOT_ROM_END);
    println!("[*] CPU Reset Vector (0o777400100): {reset_word}");

    let bus = SystemBus::new(rom);
    let mut dbg = Debugger::new(bus);

    if is_macivory || is_ux1200 {
        let personality = if is_ux1200 {
            HostPersonality::UX1200
        } else {
            HostPersonality::MacIvory
        };

        let default_kernel = PathBuf::from("docs/reference/macivory/fep/IFEP-Kernel");
        let kernel_path = args.kernel.as_ref().or_else(|| {
            if default_kernel.exists() {
                Some(&default_kernel)
            } else {
                None
            }
        });

        let ls = LifeSupportManager::init(
            &mut dbg.bus,
            personality,
            kernel_path.map(|p| p.as_path()),
            args.disk.as_deref(),
            args.hostfs.as_deref(),
        );
        println!("[*] Embedded Life-Support ({:?}) initialized at embCommunicationArea: 0o001011000", personality);
        println!("[*] Virtual device channels: ColdLoad, Disk, HostFile, Network, SCSI, RPC linked in channel_table");
        println!("[*] BootROM communications area initialized at: 0o777400000");
        dbg.life_support = Some(ls);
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
        println!("\n[*] Entering interactive debugger REPL. Type 'help' for commands.");
        dbg.run_interactive()?;
    } else {
        println!("\n[*] Running batch mode: stepping {} halfword instructions:", args.steps);
        dbg.step_n(args.steps).map_err(|e| anyhow::anyhow!(e))?;
        println!("\n[*] Batch stepping complete. Final cycle count: {}", dbg.cpu.state.cycle_count);
    }

    // Save snapshot on exit if requested
    if let Some(save_path) = &args.save_on_exit {
        println!("[*] Saving exit snapshot to: {}", save_path.display());
        let snapshot = EmulatorSnapshot::capture(&dbg.cpu, &dbg.bus, &dbg.breakpoints);
        snapshot.save_to_file(save_path)?;
    }

    Ok(())
}

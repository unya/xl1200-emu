//! CLI entrypoint for Symbolics XL1200 hardware emulator & interactive debugger.

use anyhow::{Context, Result};
use clap::Parser;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use std::path::PathBuf;
use xl1200_emu::{Debugger, EmulatorSnapshot, HostPersonality, LifeSupportManager, SystemBus, XephyrServer};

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

    /// Enable SDL3 graphical Cold Load Console window
    #[arg(long)]
    gui: bool,

    /// Force headless mode (disable SDL3 graphical window)
    #[arg(long)]
    no_gui: bool,

    /// Automatically spawn an isolated nested Xephyr X11 server on :DISPLAY (default :1)
    #[arg(long)]
    xephyr: Option<Option<String>>,

    /// X11 display number for the Console Channel (default 0, or matches Xephyr)
    #[arg(long)]
    x11_display: Option<u32>,

    /// Number of instruction halfwords to step in batch mode (runs continuously if omitted)
    #[arg(short = 's', long)]
    steps: Option<usize>,

    /// Drop into interactive debugger REPL if interrupted by Ctrl-C
    #[arg(long)]
    repl_on_interrupt: bool,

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

    /// Automatically inject a command string followed by Return into the Cold Load Console
    #[arg(long)]
    send_command: Option<String>,
}

fn main() -> Result<()> {
    tracing_subscriber::fmt::init();
    let _ = xl1200_emu::interrupt::install_signal_handler();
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

    // Handle nested Xephyr server if requested
    let mut _xephyr_guard: Option<XephyrServer> = None;
    let mut x11_display_num = args.x11_display.unwrap_or(0);

    if let Some(disp_opt) = &args.xephyr {
        let disp_str = disp_opt.as_deref().unwrap_or(":1");
        let parsed_num: u32 = disp_str.trim_start_matches(':').parse().unwrap_or(1);
        x11_display_num = parsed_num;
        println!("[*] Launching automated nested Xephyr X11 server on :{}...", x11_display_num);
        match XephyrServer::start(x11_display_num, "1280x1024x24") {
            Ok(server) => {
                println!("[*] Nested Xephyr server active and listening on :{}", x11_display_num);
                _xephyr_guard = Some(server);
            }
            Err(e) => {
                eprintln!("[!] Warning: Could not start Xephyr: {}", e);
            }
        }
    }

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
            x11_display_num,
        );
        println!("[*] Embedded Life-Support ({:?}) initialized at embCommunicationArea: 0o001011000", personality);
        println!("[*] Virtual device channels: ColdLoad, Console/X11, Disk, HostFile, Network, SCSI, RPC linked in channel_table");
        println!("[*] BootROM communications area initialized at: 0o777400000");
        println!("[*] FEP communications area initialized at: 0o001010000");
        dbg.life_support = Some(ls);
        dbg.cpu.reset_with_bus(&dbg.bus);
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

    // Graphical SDL3 Cold Load Console setup
    let enable_gui = args.gui && !args.no_gui;
    #[cfg(feature = "gui")]
    let mut gui_window = if enable_gui {
        let win_title = if is_ux1200 {
            "Symbolics UX1200 (Solstice) - Cold Load Console"
        } else if is_macivory {
            "Symbolics MacIvory - Cold Load Console"
        } else {
            "Symbolics XL1200 - Console"
        };
        match xl1200_emu::gui::SdlConsoleWindow::new(win_title) {
            Ok(win) => {
                println!("[*] SDL3 Cold Load Console window opened: 80x24 terminal + Run Lights");
                Some(win)
            }
            Err(e) => {
                eprintln!("[!] Warning: Failed to open SDL3 window ({}), falling back to headless.", e);
                None
            }
        }
    } else {
        None
    };

    if args.interactive {
        if let Some(cmd) = &args.send_command {
            if let Some(ref mut ls) = dbg.life_support {
                for ch in cmd.chars() {
                    ls.cold_load.inject_keystroke(ch);
                }
                ls.cold_load.inject_keystroke('\r');
                println!("[*] Queued command to FEP console: {:?}", cmd);
            }
        }
        println!("\n[*] Entering interactive debugger REPL. Type 'help' for commands.");
        dbg.run_interactive()?;
    } else {
        let continuous = args.steps.is_none() || args.steps == Some(0);
        let max_steps = args.steps.unwrap_or(usize::MAX);
        let mut step_count: usize = 0;

        if continuous {
            println!("\n[*] Running continuous execution mode (press Ctrl-C to interrupt):");
        } else {
            println!("\n[*] Running batch mode: stepping {} halfword instructions:", max_steps);
        }

        let mut command_injected = false;
        let mut command_consumed = false;
        let mut interrupted = false;

        // Check if prompt is already present initially
        if let Some(cmd) = &args.send_command {
            if let Some(ref mut ls) = dbg.life_support {
                if ls.cold_load.has_prompt("FEP> ") {
                    println!("[*] Prompt FEP> ready: injecting command: {:?}", cmd);
                    for ch in cmd.chars() {
                        ls.cold_load.inject_keystroke(ch);
                    }
                    ls.cold_load.inject_keystroke('\r');
                    command_injected = true;
                }
            }
        }

        const GUI_POLL_CADENCE: usize = 1024;
        let mut last_gui_poll: usize = 0;

        loop {
            if dbg.is_interrupted() {
                dbg.clear_interrupt();
                interrupted = true;
                println!("\n[*] Execution interrupted by user at cycle {}, PC={}", dbg.cpu.state.cycle_count, dbg.cpu.state.pc);
                break;
            }

            if !continuous && step_count >= max_steps {
                break;
            }

            #[cfg(feature = "gui")]
            if let Some(ref mut win) = gui_window {
                if step_count == 0 || step_count.saturating_sub(last_gui_poll) >= GUI_POLL_CADENCE {
                    last_gui_poll = step_count;
                    let (keys, quit) = win.poll_events();
                    if quit {
                        println!("[*] Console window closed, stopping execution.");
                        interrupted = true;
                        break;
                    }
                    if let Some(ref mut ls) = dbg.life_support {
                        for k in keys {
                            ls.cold_load.inject_keystroke(k);
                        }
                        let _ = win.render(&ls.cold_load.terminal);
                    }
                }
            }

            // Synchronize --send-command with prompt readiness
            if let Some(cmd) = &args.send_command {
                if !command_injected {
                    if let Some(ref mut ls) = dbg.life_support {
                        if ls.cold_load.has_prompt("FEP> ") {
                            println!("[*] Prompt FEP> detected: injecting command: {:?}", cmd);
                            for ch in cmd.chars() {
                                ls.cold_load.inject_keystroke(ch);
                            }
                            ls.cold_load.inject_keystroke('\r');
                            command_injected = true;
                        }
                    }
                } else if !command_consumed {
                    if let Some(ref ls) = dbg.life_support {
                        if ls.cold_load.pending_keys.is_empty() && ls.cold_load.keyboard_queue.filled(&dbg.bus) == 0 {
                            command_consumed = true;
                            println!("[*] Injected command was fully consumed by FEP keyboard queue.");
                        }
                    }
                }
            }

            match dbg.step_instruction() {
                Ok(hit_bp) => {
                    if hit_bp {
                        println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
                        break;
                    }
                }
                Err(e) => {
                    if dbg.cpu.state.halted {
                        println!("[*] CPU halted at cycle {}", dbg.cpu.state.cycle_count);
                        break;
                    }
                    return Err(anyhow::anyhow!("CPU execution error at cycle {}: {}", dbg.cpu.state.cycle_count, e));
                }
            }

            if dbg.cpu.state.halted {
                println!("[*] CPU halted at cycle {}", dbg.cpu.state.cycle_count);
                break;
            }

            step_count += 1;
        }

        // If command was specified, ensure it was injected and consumed unless interrupted
        if let Some(cmd) = &args.send_command {
            if !command_injected && !interrupted {
                anyhow::bail!("FEP> prompt was not reached during execution; command {:?} was not injected", cmd);
            }
            if !command_consumed && !interrupted {
                println!("[*] Stepping until command {:?} is consumed by FEP...", cmd);
                for _ in 0..3000 {
                    if let Some(ref ls) = dbg.life_support {
                        if ls.cold_load.pending_keys.is_empty() && ls.cold_load.keyboard_queue.filled(&dbg.bus) == 0 {
                            command_consumed = true;
                            println!("[*] Injected command was fully consumed by FEP keyboard queue.");
                            break;
                        }
                    }
                    match dbg.step_instruction() {
                        Ok(hit_bp) => {
                            if hit_bp {
                                break;
                            }
                        }
                        Err(e) => {
                            return Err(anyhow::anyhow!("CPU execution error while consuming command: {}", e));
                        }
                    }
                }
                if !command_consumed {
                    anyhow::bail!("Injected command {:?} was not consumed by FEP keyboard queue within step budget", cmd);
                }
            }

            // Step until command evaluation and response emission completes
            if command_consumed && !interrupted {
                for _ in 0..50000 {
                    if let Some(ref ls) = dbg.life_support {
                        if ls.cold_load.display_queue.filled(&dbg.bus) == 0
                            && dbg.bus.read_word(Address(0o000010002)).data() == 0
                            && dbg.cpu.state.pc.address == Address(0o0777551152)
                        {
                            break;
                        }
                    }
                    match dbg.step_instruction() {
                        Ok(hit_bp) => {
                            if hit_bp {
                                break;
                            }
                        }
                        Err(e) => {
                            return Err(anyhow::anyhow!("CPU execution error while evaluating command: {}", e));
                        }
                    }
                }

                // Drain any remaining display output so all text and prompt are visible
                if let Some(ref mut ls) = dbg.life_support {
                    ls.cold_load.poll(&mut dbg.bus);
                }
            }
        }

        #[cfg(feature = "gui")]
        if let Some(ref mut win) = gui_window {
            if let Some(ref ls) = dbg.life_support {
                let _ = win.render(&ls.cold_load.terminal);
            }
        }

        if continuous {
            println!("\n[*] Execution finished. Final cycle count: {}", dbg.cpu.state.cycle_count);
        } else {
            println!("\n[*] Batch stepping complete. Final cycle count: {}", dbg.cpu.state.cycle_count);
        }

        if interrupted && args.repl_on_interrupt {
            println!("\n[*] Transitioning to interactive debugger REPL. Type 'help' for commands.");
            dbg.run_interactive()?;
        }
    }

    // Save snapshot on exit if requested
    if let Some(save_path) = &args.save_on_exit {
        println!("[*] Saving exit snapshot to: {}", save_path.display());
        let snapshot = EmulatorSnapshot::capture(&dbg.cpu, &dbg.bus, &dbg.breakpoints);
        snapshot.save_to_file(save_path)?;
    }

    Ok(())
}

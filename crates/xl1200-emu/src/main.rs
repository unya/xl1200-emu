//! CLI entrypoint for Symbolics XL1200 hardware emulator & interactive debugger.

use anyhow::{Context, Result};
use clap::Parser;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use std::io::IsTerminal;
use std::path::PathBuf;
use xl1200_emu::terminal::{NonBlockingStdinReader, RawTerminalGuard, StdinEvent};
use xl1200_emu::{Debugger, EmulatorSnapshot, HostPersonality, LifeSupportManager, SystemBus, XephyrServer};

#[derive(Parser, Debug)]
#[command(author, version, about = "Symbolics Ivory XL1200 / NXP1000 Hardware Platform Emulator")]
struct Args {
    /// Target machine platform: "xl1200", "nxp1000", "macivory", or "ux1200"
    #[arg(short = 'm', long, default_value = "xl1200", alias = "model")]
    machine: String,

    /// Shortcut flag to select MacIvory coprocessor mode
    #[arg(long)]
    macivory: bool,

    /// Shortcut flag to select UX1200 (Solstice / Unix) coprocessor mode
    #[arg(long)]
    ux1200: bool,

    /// Path to boot ROM dump file (defaults to solstice-device.prom, Device-PROM, or fep330/rom.dump)
    #[arg(short, long)]
    rom: Option<PathBuf>,

    /// Path to IFEP kernel binary (for coprocessor chunk feeder)
    #[arg(long)]
    kernel: Option<PathBuf>,

    /// Path to virtual disk image file (for EmbDiskChannel or SCSI)
    #[arg(short, long)]
    disk: Option<PathBuf>,

    /// Path to host filesystem root directory (for EmbHostFileChannel)
    #[arg(long)]
    hostfs: Option<PathBuf>,

    /// NXP1000 front-panel Debug Switch: "on" (interactive console) or "off" (unattended reboot)
    #[arg(long, default_value = "on")]
    debug_switch: String,

    /// Serial UART Channel A host backend: "stdio", "pty", or "none"
    #[arg(long, default_value = "none")]
    serial: String,

    /// Maximum CPU execution cycles before pausing/halting
    #[arg(long)]
    max_cycles: Option<u64>,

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
    #[arg(short = 's', long, alias = "step-count")]
    steps: Option<usize>,

    /// Drop into interactive debugger REPL if interrupted by Ctrl-C
    #[arg(long)]
    repl_on_interrupt: bool,

    /// Launch interactive debugger REPL
    #[arg(short = 'i', long)]
    interactive: bool,

    /// Automatically drop into interactive debugger REPL on CPU halt or sequencer exception
    #[arg(short = 'H', long)]
    debugger_on_halt: bool,

    /// Restore emulator state from a JSON snapshot file
    #[arg(long)]
    restore: Option<PathBuf>,

    /// Save state snapshot on exit or after batch execution
    #[arg(long)]
    save_on_exit: Option<PathBuf>,

    /// Enable cycle-by-cycle instruction execution tracing with optional interval N
    #[arg(short = 't', long, num_args = 0..=1, default_missing_value = "1")]
    trace: Option<usize>,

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

    /// Execute debugger commands (separated by ';' or newlines) and exit (or drop into REPL if -i)
    #[arg(long = "eval")]
    eval: Option<String>,

    /// Path to a file containing debugger commands to execute
    #[arg(long = "script")]
    script: Option<PathBuf>,
}

fn main() -> Result<()> {
    tracing_subscriber::fmt::init();
    let _ = xl1200_emu::interrupt::install_signal_handler();
    let args = Args::parse();

    let is_macivory = args.macivory || args.machine.to_lowercase() == "macivory";
    let is_ux1200 = args.ux1200 || args.machine.to_lowercase() == "ux1200";
    let is_coprocessor = is_macivory || is_ux1200;
    let is_nxp1000 = args.machine.to_lowercase() == "nxp1000";

    let default_rom_str = if is_ux1200 {
        "genera-original/sun/sun-ux-support/ifep/solstice-device.prom"
    } else if is_macivory {
        "docs/reference/macivory/fep/Device-PROM"
    } else {
        "ivory-fep-roms/fep330/rom.dump"
    };
    let rom_path = args.rom.clone().unwrap_or_else(|| {
        let p = PathBuf::from(default_rom_str);
        if p.exists() {
            p
        } else {
            let parent_p = PathBuf::from("../../").join(default_rom_str);
            if parent_p.exists() { parent_p } else { p }
        }
    });

    let banner = if is_macivory {
        " Symbolics MacIvory Model 3 Coprocessor Emulator"
    } else if is_ux1200 {
        " Symbolics UX1200 Coprocessor Emulator (Solstice / SunOS Personality)"
    } else if is_nxp1000 {
        " Symbolics NXP1000 Hardware Emulator (Ivory Architecture)"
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
    } else if is_nxp1000 {
        "NXP1000 (Standalone Hardware, Headless Console)"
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

    let mut dbg = if is_coprocessor {
        let personality = if is_ux1200 {
            HostPersonality::UX1200
        } else {
            HostPersonality::MacIvory
        };

        let bus = SystemBus::new(rom);
        let mut d = Debugger::new(bus);

        let default_kernel = if is_ux1200 {
            let p = PathBuf::from("genera-original/sys.sct/ifep/i328-kernel.fep.~44~");
            if p.exists() {
                p
            } else {
                let parent_p = PathBuf::from("../../genera-original/sys.sct/ifep/i328-kernel.fep.~44~");
                if parent_p.exists() { parent_p } else { p }
            }
        } else {
            let p = PathBuf::from("docs/reference/macivory/fep/IFEP-Kernel");
            if p.exists() {
                p
            } else {
                let parent_p = PathBuf::from("../../docs/reference/macivory/fep/IFEP-Kernel");
                if parent_p.exists() { parent_p } else { p }
            }
        };
        let kernel_path = args.kernel.as_ref().or_else(|| {
            if default_kernel.exists() {
                Some(&default_kernel)
            } else {
                None
            }
        });

        let default_disk = if is_ux1200 {
            let p = PathBuf::from("macivory/macivory_fep0.raw");
            if p.exists() {
                Some(p)
            } else {
                let parent_p = PathBuf::from("../../macivory/macivory_fep0.raw");
                if parent_p.exists() { Some(parent_p) } else { None }
            }
        } else {
            None
        };
        let disk_path = args.disk.as_ref().or(default_disk.as_ref());

        let ls = LifeSupportManager::init(
            &mut d.bus,
            personality,
            kernel_path.map(|p| p.as_path()),
            disk_path.map(|p| p.as_path()),
            args.hostfs.as_deref(),
            x11_display_num,
        );
        println!("[*] Embedded Life-Support ({:?}) initialized at embCommunicationArea: 0o001011000", personality);
        println!("[*] Virtual device channels: ColdLoad, Console/X11, Disk, HostFile, Network, SCSI, RPC linked in channel_table");
        println!("[*] BootROM communications area initialized at: 0o777400000");
        println!("[*] FEP communications area initialized at: 0o001010000");
        d.life_support = Some(ls);
        d.cpu.reset_with_bus(&d.bus);
        d
    } else {
        println!("[*] Initializing Standalone Motherboard Peripherals (HardwareManager)...");
        let hw = xl1200_emu::hw::HardwareManager::new();

        // 1. Configure Domino Debug Switch
        let debug_pos = match args.debug_switch.to_lowercase().as_str() {
            "on" | "debug" => xl1200_emu::hw::DebugSwitchPosition::Debug,
            _ => xl1200_emu::hw::DebugSwitchPosition::Normal,
        };
        hw.domino.borrow_mut().console.debug_switch = debug_pos;
        println!("[*] NXP1000/Domino Debug Switch set to: {:?}", debug_pos);

        // 2. Configure Serial UART Channel A Host Backend
        match args.serial.to_lowercase().as_str() {
            "stdio" => {
                println!("[*] Serial UART Channel A routed to host stdout/stdin");
                hw.uart.borrow_mut().channel_a.set_backend(Box::new(xl1200_emu::hw::StdioSerialBackend));
            }
            "pty" => {
                eprintln!("[*] PTY serial backend requested; operating via stdio fallback stream");
                hw.uart.borrow_mut().channel_a.set_backend(Box::new(xl1200_emu::hw::StdioSerialBackend));
            }
            "none" => {
                println!("[*] Serial UART Channel A routed to Null backend");
                hw.uart.borrow_mut().channel_a.set_backend(Box::new(xl1200_emu::hw::NullSerialBackend));
            }
            _ => {
                println!("[*] Unknown serial backend {:?}, using Null backend", args.serial);
                hw.uart.borrow_mut().channel_a.set_backend(Box::new(xl1200_emu::hw::NullSerialBackend));
            }
        }

        // 3. Attach Virtual Disk Image if specified
        if let Some(disk_path) = &args.disk {
            println!("[*] Loading virtual disk image from: {}", disk_path.display());
            let disk_bytes = std::fs::read(disk_path)
                .with_context(|| format!("Failed to read virtual disk: {}", disk_path.display()))?;
            println!("    Disk geometry: {} sectors ({} bytes)", disk_bytes.len() / 1280, disk_bytes.len());
            let disk = xl1200_emu::hw::RawImageBlockDevice::new(disk_bytes);
            hw.attach_disk(disk);
        } else {
            println!("[*] No virtual disk specified; SCSI bus initialized with empty bus slots");
        }

        let bus = SystemBus::with_hardware(rom, hw);
        let mut d = Debugger::new(bus);
        d.cpu.reset_with_bus(&d.bus);
        d
    };

    if let Some(hist_path) = args.history_file {
        dbg.set_history_path(hist_path);
    }

    if let Some(interval) = args.trace {
        dbg.tracer.enabled = true;
        dbg.tracer.interval = interval.max(1);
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

    if args.script.is_some() || args.eval.is_some() {
        if let Some(ref script_path) = args.script {
            let script_content = std::fs::read_to_string(script_path)?;
            if !dbg.execute_script(&script_content)? {
                return Ok(());
            }
        }
        if let Some(ref eval_cmds) = args.eval {
            if !dbg.execute_script(eval_cmds)? {
                return Ok(());
            }
        }
        if args.interactive {
            dbg.run_interactive()?;
        }
        if let Some(ref save_path) = args.save_on_exit {
            let snapshot = EmulatorSnapshot::capture(&dbg.cpu, &dbg.bus, &dbg.breakpoints);
            snapshot.save_to_file(save_path)?;
        }
        return Ok(());
    }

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
        let max_cycles_limit = args.max_cycles;
        let mut step_count: usize = 0;

        if let Some(limit) = max_cycles_limit {
            println!("\n[*] Running cycle-limited execution mode (up to {} cycles):", limit);
        } else if continuous {
            println!("\n[*] Running continuous execution mode (press Ctrl-C to interrupt):");
        } else {
            println!("\n[*] Running batch mode: stepping {} halfword instructions:", max_steps);
        }

        let mut command_injected = false;
        let mut command_consumed = false;
        let mut interrupted = false;

        // Check if prompt is already present initially or queue in batch mode
        if let Some(cmd) = &args.send_command {
            if let Some(ref mut ls) = dbg.life_support {
                if ls.cold_load.has_prompt("FEP> ") {
                    println!("[*] Prompt FEP> ready: injecting command: {:?}", cmd);
                    for ch in cmd.chars() {
                        ls.cold_load.inject_keystroke(ch);
                    }
                    ls.cold_load.inject_keystroke('\r');
                    command_injected = true;
                } else if !continuous {
                    println!("[*] Queued command to FEP console: {:?}", cmd);
                    for ch in cmd.chars() {
                        ls.cold_load.inject_keystroke(ch);
                    }
                    ls.cold_load.inject_keystroke('\r');
                    command_injected = true;
                }
            }
        }

        let is_streaming_mode = is_coprocessor && (!enable_gui || args.no_gui);
        let is_interactive_terminal = std::io::stdin().is_terminal();
        let default_debugger_on_halt = is_interactive_terminal && continuous && args.send_command.is_none();
        let debugger_on_halt = args.debugger_on_halt || default_debugger_on_halt;

        let mut raw_guard = if is_streaming_mode {
            RawTerminalGuard::enter().ok()
        } else {
            None
        };
        let mut stdin_reader = if is_streaming_mode {
            Some(NonBlockingStdinReader::spawn())
        } else {
            None
        };

        if let Some(ref guard) = raw_guard {
            if guard.is_raw() {
                if let Some(ref mut ls) = dbg.life_support {
                    ls.cold_load.raw_tty_mode = true;
                }
                eprintln!("[*] Interactive Cold Load Console connected (Raw TTY).");
                eprintln!("[*] Press Ctrl-] or Ctrl-C to disconnect.\n");
            } else if is_streaming_mode && continuous && args.send_command.is_none() {
                eprintln!("[*] Non-interactive Cold Load Console streaming active.\n");
            }
        }

        const GUI_POLL_CADENCE: usize = 1024;
        let mut last_gui_poll: usize = 0;
        let mut last_heartbeat_cycle: u64 = 0;

        loop {
            if dbg.is_interrupted() {
                dbg.clear_interrupt();
                interrupted = true;
                if is_streaming_mode {
                    eprintln!("\n[*] Execution interrupted by user at cycle {}, PC={}", dbg.cpu.state.cycle_count, dbg.cpu.state.pc);
                } else {
                    println!("\n[*] Execution interrupted by user at cycle {}, PC={}", dbg.cpu.state.cycle_count, dbg.cpu.state.pc);
                }
                break;
            }

            if let Some(limit) = max_cycles_limit {
                if dbg.cpu.state.cycle_count >= limit {
                    println!("[*] Reached max cycle limit ({} cycles). Stopping execution.", limit);
                    break;
                }
            }

            if !continuous && step_count >= max_steps {
                break;
            }

            if let Some(ref reader) = stdin_reader {
                while let Some(ev) = reader.try_recv() {
                    match ev {
                        StdinEvent::Byte(0x1D) => { // Ctrl-]
                            dbg.interrupt_handle().interrupt();
                            interrupted = true;
                            break;
                        }
                        StdinEvent::Byte(0x03) => { // Ctrl-C
                            dbg.interrupt_handle().interrupt();
                            interrupted = true;
                            break;
                        }
                        StdinEvent::Byte(b) => {
                            let ch = match b {
                                0x0D => '\r',
                                0x0A => '\n',
                                0x7F => '\x7f',
                                0x08 => '\x08',
                                0x1B => '\x1b',
                                other => other as char,
                            };
                            if let Some(ref mut ls) = dbg.life_support {
                                ls.cold_load.inject_keystroke(ch);
                            }
                        }
                        StdinEvent::Eof => {
                            // EOF reached on stdin
                        }
                    }
                }
                if interrupted {
                    break;
                }
                if let Some(ref mut ls) = dbg.life_support {
                    ls.cold_load.pump_pending_input(&mut dbg.bus);
                }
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

            let halt_reason: Option<String> = match dbg.step_instruction() {
                Ok(hit_bp) => {
                    if hit_bp {
                        println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
                        break;
                    }
                    if dbg.cpu.state.halted {
                        Some("CPU executed HALT instruction (%halt)".to_string())
                    } else {
                        None
                    }
                }
                Err(e) => Some(e),
            };

            if let Some(reason) = halt_reason {
                if debugger_on_halt {
                    // Tear down raw terminal guard and background reader before REPL
                    drop(raw_guard.take());
                    drop(stdin_reader.take());

                    dbg.print_diagnostic_summary(&reason);

                    if std::io::stdin().is_terminal() {
                        println!("[*] Dropping into interactive debugger REPL. Type 'help' for commands.");
                        dbg.run_interactive()?;
                    } else {
                        println!("[*] Non-interactive environment detected (stdin is not a TTY). Post-mortem state captured above.");
                    }
                    break;
                } else {
                    if dbg.cpu.state.halted {
                        println!("[*] CPU halted at cycle {}", dbg.cpu.state.cycle_count);
                        break;
                    }
                    return Err(anyhow::anyhow!("CPU execution error at cycle {}: {}", dbg.cpu.state.cycle_count, reason));
                }
            }

            step_count += 1;

            if !is_streaming_mode && dbg.cpu.state.cycle_count >= last_heartbeat_cycle + 10_000 {
                last_heartbeat_cycle = (dbg.cpu.state.cycle_count / 10_000) * 10_000;
                println!(
                    "[*] Cycle progress: {:>6}/{} cycles | PC={:?} | SP={:?}",
                    last_heartbeat_cycle,
                    max_cycles_limit.map(|l| l.to_string()).unwrap_or_else(|| "unlimited".to_string()),
                    dbg.cpu.state.pc,
                    dbg.cpu.state.sp
                );
            }
        }

        drop(raw_guard.take());
        drop(stdin_reader.take());

        // If command was specified, ensure it was injected and consumed unless interrupted
        if let Some(cmd) = &args.send_command {
            if continuous && !command_injected && !interrupted {
                anyhow::bail!("FEP> prompt was not reached during execution; command {:?} was not injected", cmd);
            }
            if !dbg.cpu.state.halted && continuous && !command_consumed && !interrupted {
                println!("[*] Stepping until command {:?} is consumed by FEP...", cmd);
                for _ in 0..3000 {
                    if dbg.cpu.state.halted {
                        break;
                    }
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
            if !dbg.cpu.state.halted && command_consumed && !interrupted {
                for _ in 0..50000 {
                    if dbg.cpu.state.halted {
                        break;
                    }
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

        if continuous && max_cycles_limit.is_none() {
            println!("\n[*] Execution finished. Final cycle count: {}", dbg.cpu.state.cycle_count);
        } else {
            println!("\n[*] Batch stepping complete. Final cycle count: {}", dbg.cpu.state.cycle_count);
        }

        if let Some(hw) = dbg.bus.hardware() {
            let fb = hw.framebuffer.borrow();
            if fb.dirty_pages.any_dirty() {
                println!("\n[*] Video Framebuffer Summary:");
                println!("    Dirty Pages:       {}/160", fb.dirty_pages.count_dirty());
                println!("    Scanlines Dirtied: {}", fb.dirty_lines.iter().filter(|&&d| d).count());
                println!("    Display Polarity:  {:?}", fb.polarity);
            }

            let uart = hw.uart.borrow();
            let tx = &uart.channel_a.tx_buffer;
            if !tx.is_empty() {
                println!("\n[*] Serial UART Console Output ({} bytes emitted):", tx.len());
                println!("------------------------------------------------------------");
                if let Ok(s) = std::str::from_utf8(tx) {
                    print!("{}", s);
                } else {
                    for &b in tx {
                        print!("{}", b as char);
                    }
                }
                if !tx.ends_with(b"\n") {
                    println!();
                }
                println!("------------------------------------------------------------");
            } else {
                println!("\n[*] Serial UART: 0 bytes emitted during run.");
            }

            let scsi = hw.scsi.borrow();
            println!("\n[*] Storage Subsystem (WD33C93 SCSI) Summary:");
            println!("    SCSI Commands Processed: {}", scsi.command_count);
            println!("    Sectors Transferred:     {} ({} bytes)", scsi.sectors_transferred, scsi.bytes_transferred);
            println!("    Attached Virtual Disk:   {}", if scsi.attached_disk.is_some() { "Active" } else { "None" });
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

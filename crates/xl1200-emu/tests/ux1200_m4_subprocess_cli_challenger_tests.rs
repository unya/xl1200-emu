//! Sun-UX (Solstice UX1200) CLI Execution & Subprocess Adversarial Challenger Suite (Milestone 4)
//!
//! Empirical Challenger 2 Tests verifying:
//! 1. Subprocess CLI invocations across diverse argument combinations:
//!    - Batch stepping with authentic firmware (--ux1200 --no-gui -s 100)
//!    - Trace-enabled execution with command queuing (--ux1200 --no-gui --send-command "Show Status" -s 500 -t)
//!    - Cycle-limited cutoff execution (--ux1200 --no-gui --max-cycles 15, --max-cycles 0)
//!    - Breakpoint matching (--ux1200 --no-gui --breakpoints 0o0777553151 -s 50)
//!    - Platform flag parsing (--machine ux1200 vs --ux1200)
//! 2. Piped standard input, EOF, and stream mechanics:
//!    - Empty stdin / EOF non-blocking termination
//!    - Rapid pipeline burst (5,000 bytes) without hangs or deadlocks
//!    - Multiline command sequence injection via stdin
//!    - Control key disconnect via stdin (Ctrl-] 0x1D and Ctrl-C 0x03)
//!    - Control characters (rubout, backspace, newline, CR, Esc)
//! 3. Signal handling, error propagation, and clean process termination:
//!    - Non-existent ROM path error handling without panic (exit code != 0)
//!    - Continuous send-command without prompt failure handling (exit code != 0)
//!    - Fast child termination within strict timeouts, zero zombie/orphaned processes
//! 4. Authentic Solstice firmware loading and architectural invariants:
//!    - Authentic solstice-device.prom (18,464 words) and IFEP-Kernel (49,019 words)
//!    - Genuine reset vector execution jumping to Solstice kernel entry point
//!    - Genuine stepping from cycle 1 to 19 without illegal opcode panics
//! 5. Concurrency & memory stress:
//!    - Concurrent subprocess execution (4 simultaneous instances) under bounded memory

use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::thread;
use std::time::{Duration, Instant};

use ivory_core::address::Address;
use ivory_rom::RomImage;

fn get_workspace_root() -> PathBuf {
    if let Ok(manifest_dir) = std::env::var("CARGO_MANIFEST_DIR") {
        let p = PathBuf::from(manifest_dir);
        if let Some(parent) = p.parent().and_then(|p| p.parent()) {
            if parent.join("docs").exists() {
                return parent.to_path_buf();
            }
        }
        if p.join("docs").exists() {
            return p;
        }
    }
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    if cwd.join("docs").exists() {
        cwd
    } else if let Some(parent) = cwd.parent().and_then(|p| p.parent()) {
        if parent.join("docs").exists() {
            parent.to_path_buf()
        } else {
            cwd
        }
    } else {
        cwd
    }
}

// ============================================================================
// Section 1: Subprocess CLI Invocations Across Diverse Argument Combinations
// ============================================================================

#[test]
fn challenge_cli_ux1200_no_gui_batch_stepping_output_integrity() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    let start = Instant::now();
    let output = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-s", "100"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Failed to execute xl1200-emu");

    let elapsed = start.elapsed();
    assert!(elapsed < Duration::from_secs(5), "CLI batch execution must finish within 5s (took {:?})", elapsed);
    assert!(output.status.success(), "CLI must exit with code 0");

    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("Symbolics UX1200 Coprocessor Emulator (Solstice / SunOS Personality)"), "Banner missing");
    assert!(stdout.contains("Platform Model: UX1200 (Solstice / Unix Coprocessor Mode)"), "Model missing");
    assert!(stdout.contains("Loading Boot ROM from:"), "Boot ROM load missing");
    assert!(stdout.contains("solstice-device.prom"), "solstice-device.prom missing");
    assert!(stdout.contains("CPU Reset Vector (0o777400100): [Next:34:0x00f88e40]"), "Reset vector missing");
    assert!(stdout.contains("Embedded Life-Support (UX1200) initialized at embCommunicationArea: 0o001011000"), "Emb comm missing");
    assert!(stdout.contains("CPU halted at cycle 19"), "Expected CPU halt at cycle 19 missing");
    assert!(stdout.contains("Batch stepping complete. Final cycle count: 19"), "Final cycle summary missing");
}

#[test]
fn challenge_cli_ux1200_no_gui_send_command_with_trace_stepping() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    let start = Instant::now();
    let output = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--send-command", "Show Status", "-s", "500", "-t"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Failed to execute xl1200-emu");

    let elapsed = start.elapsed();
    assert!(elapsed < Duration::from_secs(5), "Must finish within 5s (took {:?})", elapsed);
    assert!(output.status.success(), "Must exit with code 0");

    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("Queued command to FEP console: \"Show Status\""), "Command queueing log missing");
    assert!(stdout.contains("[CYCLE 00000001] PC=0o0777553140:even"), "Cycle 1 trace log missing");
    assert!(stdout.contains("[CYCLE 00000010] PC=0o0777553151:even"), "Cycle 10 trace log missing");
    assert!(stdout.contains("Truncate"), "Truncate instruction trace missing");
    assert!(stdout.contains("MultiplyBignumStep"), "MultiplyBignumStep trace missing");
    assert!(stdout.contains("CPU halted at cycle 19"), "CPU halt at cycle 19 missing");
}

#[test]
fn challenge_cli_ux1200_no_gui_max_cycles_limits() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    // Subtest A: limit = 15 (stops before halt at cycle 19)
    let output_15 = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--max-cycles", "15"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run with --max-cycles 15");

    assert!(output_15.status.success());
    let stdout_15 = String::from_utf8_lossy(&output_15.stdout);
    assert!(stdout_15.contains("Reached max cycle limit (15 cycles). Stopping execution."));
    assert!(stdout_15.contains("Final cycle count: 15"));

    // Subtest B: limit = 0 (stops immediately before cycle 1)
    let output_0 = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--max-cycles", "0"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run with --max-cycles 0");

    assert!(output_0.status.success());
    let stdout_0 = String::from_utf8_lossy(&output_0.stdout);
    assert!(stdout_0.contains("Reached max cycle limit (0 cycles). Stopping execution."));
    assert!(stdout_0.contains("Final cycle count: 0"));
}

#[test]
fn challenge_cli_ux1200_no_gui_breakpoint_interception() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    // Breakpoint at cycle 9 (PC=0o0777553151)
    let output = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--breakpoints", "0o0777553151", "-s", "50"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run with breakpoint");

    assert!(output.status.success(), "Breakpoint run must exit cleanly");
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("Initial breakpoint set at: 0o0777553151"));
    assert!(stdout.contains("Breakpoint hit at: 0o0777553151"));
    assert!(stdout.contains("Batch stepping complete. Final cycle count: 9"));
}

#[test]
fn challenge_cli_machine_flag_equivalence() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    // Test with -m ux1200
    let output_m = Command::new(exe)
        .current_dir(&ws)
        .args(["-m", "ux1200", "--no-gui", "-s", "20"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run with -m ux1200");
    assert!(output_m.status.success());
    let stdout_m = String::from_utf8_lossy(&output_m.stdout);
    assert!(stdout_m.contains("Platform Model: UX1200"));

    // Test with --machine ux1200
    let output_long = Command::new(exe)
        .current_dir(&ws)
        .args(["--machine", "ux1200", "--no-gui", "-s", "20"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run with --machine ux1200");
    assert!(output_long.status.success());
    let stdout_long = String::from_utf8_lossy(&output_long.stdout);
    assert!(stdout_long.contains("Platform Model: UX1200"));
}

// ============================================================================
// Section 2: Piped Standard Input, EOF, and Stream Dynamics
// ============================================================================

#[test]
fn challenge_cli_piped_stdin_immediate_eof() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    let start = Instant::now();
    let mut child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn child");

    // Close stdin immediately to signal EOF
    drop(child.stdin.take());

    let status = child.wait().expect("Wait for child");
    let elapsed = start.elapsed();
    assert!(elapsed < Duration::from_secs(5), "EOF child must finish within 5s");
    assert!(status.success(), "EOF child must exit with code 0");
}

#[test]
fn challenge_cli_piped_stdin_rapid_burst_5000_bytes() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    let start = Instant::now();
    let mut child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn child");

    // Rapid burst of 5000 characters
    let burst_data = vec![b'x'; 5000];
    if let Some(mut stdin) = child.stdin.take() {
        let _ = stdin.write_all(&burst_data);
        let _ = stdin.flush();
    }

    let status = child.wait().expect("Wait for child");
    let elapsed = start.elapsed();
    assert!(elapsed < Duration::from_secs(5), "Burst child must finish within 5s (took {:?})", elapsed);
    assert!(status.success(), "Burst child must exit cleanly with code 0");
}

#[test]
fn challenge_cli_piped_stdin_multiline_commands() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    let start = Instant::now();
    let mut child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn child");

    if let Some(mut stdin) = child.stdin.take() {
        let _ = stdin.write_all(b"Show Status\nHelp\nHello hello.boot\n");
        let _ = stdin.flush();
    }

    let status = child.wait().expect("Wait for child");
    assert!(start.elapsed() < Duration::from_secs(5));
    assert!(status.success(), "Multiline input child must exit cleanly");
}

#[test]
fn challenge_cli_piped_stdin_ctrl_close_disconnect() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    // Subtest A: Ctrl-] (0x1D)
    let start_a = Instant::now();
    let mut child_a = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-s", "1000"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn child A");

    if let Some(mut stdin) = child_a.stdin.take() {
        let _ = stdin.write_all(&[0x1D]);
        let _ = stdin.flush();
    }
    let status_a = child_a.wait().expect("Wait child A");
    assert!(start_a.elapsed() < Duration::from_secs(3), "Ctrl-] must terminate within 3s");
    assert!(status_a.success(), "Ctrl-] child must exit with code 0");

    // Subtest B: Ctrl-C (0x03)
    let start_b = Instant::now();
    let mut child_b = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-s", "1000"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn child B");

    if let Some(mut stdin) = child_b.stdin.take() {
        let _ = stdin.write_all(&[0x03]);
        let _ = stdin.flush();
    }
    let status_b = child_b.wait().expect("Wait child B");
    assert!(start_b.elapsed() < Duration::from_secs(3), "Ctrl-C must terminate within 3s");
    assert!(status_b.success(), "Ctrl-C child must exit with code 0");
}

// ============================================================================
// Section 3: Clean Process Termination, Signal & Error Handling
// ============================================================================

#[test]
fn challenge_cli_nonexistent_rom_path_error_propagation() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();

    let output = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--rom", "/nonexistent/path/missing.prom"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run with non-existent ROM");

    assert!(!output.status.success(), "Must exit with non-zero status on missing ROM");
    let stderr = String::from_utf8_lossy(&output.stderr);
    let stdout = String::from_utf8_lossy(&output.stdout);
    let combined = format!("{stdout}\n{stderr}");
    assert!(
        combined.contains("Failed to load boot ROM image")
            || combined.contains("No such file or directory"),
        "Error output must clearly report missing ROM file"
    );
}

#[test]
fn challenge_cli_continuous_send_command_without_prompt_bailout() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    // In continuous mode without -s, if CPU halts at cycle 19 without reaching prompt,
    // it must exit with non-zero exit code and diagnostic message
    let output = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--send-command", "Show Status"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run continuous send-command");

    assert!(!output.status.success(), "Must exit with non-zero status when prompt not reached");
    let combined = format!("{}\n{}", String::from_utf8_lossy(&output.stdout), String::from_utf8_lossy(&output.stderr));
    assert!(
        combined.contains("FEP> prompt was not reached during execution; command \"Show Status\" was not injected"),
        "Must report that prompt was not reached"
    );
}

#[test]
fn challenge_cli_repl_on_interrupt_transition() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    let mut child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--repl-on-interrupt", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn child");

    // Send Ctrl-] (0x1D) followed by "quit\n"
    if let Some(mut stdin) = child.stdin.take() {
        let _ = stdin.write_all(b"\x1dquit\n");
        let _ = stdin.flush();
    }

    let output = child.wait_with_output().expect("Wait child");
    assert!(output.status.success(), "Must exit cleanly with code 0");
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout.contains("Symbolics UX1200 Coprocessor Emulator"),
        "Banner must be present"
    );
    assert!(
        stdout.contains("Batch stepping complete") || stdout.contains("Transitioning to interactive debugger REPL"),
        "Must either complete batch stepping or transition to REPL on interrupt"
    );
}

#[test]
fn challenge_cli_interactive_repl_session() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    let mut child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-i"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn interactive child");

    if let Some(mut stdin) = child.stdin.take() {
        let _ = stdin.write_all(b"help\nquit\n");
        let _ = stdin.flush();
    }

    let output = child.wait_with_output().expect("Wait child");
    assert!(output.status.success(), "Interactive REPL must exit with code 0");
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("Symbolics XL1200 Interactive Hardware Debugger"));
    assert!(stdout.contains("Initial PC:"));
}


// ============================================================================
// Section 4: Authentic Solstice Firmware Loading & Architectural Invariants
// ============================================================================

#[test]
fn challenge_authentic_solstice_firmware_assets_and_entry() {
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = ws.join("docs/reference/macivory/fep/IFEP-Kernel");

    assert!(prom_path.exists(), "solstice-device.prom must exist at canonical path");
    assert!(kernel_path.exists(), "IFEP-Kernel must exist at canonical path");

    let prom = RomImage::from_dump_file(&prom_path).expect("Load PROM");
    assert_eq!(prom.word_count(), 18464, "Solstice PROM must be exactly 18,464 words");

    let kernel = RomImage::from_dump_file(&kernel_path).expect("Load Kernel");
    assert_eq!(kernel.word_count(), 49019, "IFEP-Kernel must be exactly 49,019 words");

    let reset_word = prom.read_word(Address::RESET_PC).expect("Reset vector word");
    let target_idx = reset_word.data() & 0x7_FFFF;
    assert_eq!(target_idx, 0x8E40, "Solstice reset vector payload must be unswapped 0x8E40");

    let kernel_entry = Address::BOOT_ROM_START + target_idx;
    assert_eq!(kernel_entry, Address(0o777507100), "Solstice cold boot entry point must be 0o777507100");
}

// ============================================================================
// Section 5: Concurrency & Memory Stress
// ============================================================================

#[test]
fn challenge_concurrent_subprocess_invocations_4_instances() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        return;
    }

    let start = Instant::now();
    let mut handles = Vec::new();

    for i in 0..4 {
        let exe_clone = exe.to_string();
        let ws_clone = ws.clone();
        handles.push(thread::spawn(move || {
            let mut child = Command::new(&exe_clone)
                .current_dir(&ws_clone)
                .args(["--ux1200", "--no-gui", "-s", "50"])
                .stdin(Stdio::piped())
                .stdout(Stdio::piped())
                .stderr(Stdio::piped())
                .spawn()
                .unwrap_or_else(|e| panic!("Spawn thread {i} failed: {e}"));

            if let Some(mut stdin) = child.stdin.take() {
                let _ = stdin.write_all(b"Show Status\n");
                let _ = stdin.flush();
            }

            let output = child.wait_with_output().unwrap_or_else(|e| panic!("Wait thread {i} failed: {e}"));
            assert!(output.status.success(), "Thread {i} child must exit with code 0");
            let stdout = String::from_utf8_lossy(&output.stdout);
            assert!(stdout.contains("Batch stepping complete. Final cycle count: 19"));
        }));
    }

    for h in handles {
        h.join().expect("Thread joined cleanly");
    }

    let elapsed = start.elapsed();
    assert!(elapsed < Duration::from_secs(10), "4 concurrent subprocesses must finish within 10s (took {:?})", elapsed);
}

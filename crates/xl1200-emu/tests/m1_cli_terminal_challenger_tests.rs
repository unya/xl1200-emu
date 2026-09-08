//! Adversarial Empirical Challenger Tests for Milestone 1
//!
//! Thoroughly challenges:
//! 1. REPL "u" disassembly alias parity with "d" and "disasm" under edge cases.
//! 2. CLI `--debugger-on-halt` and `-H` across all platforms (UX1200, MacIvory, XL1200, NXP1000).
//! 3. Exact cycle boundaries, `--send-command`, tracing, breakpoints, max-cycles, and snapshots.
//! 4. Terminal mode RAII guards, non-blocking stdin reader teardown, and diagnostic summary robustness.

use std::fs;
use std::io::{IsTerminal, Write};
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::snapshot::EmulatorSnapshot;
use xl1200_emu::terminal::{NonBlockingStdinReader, RawTerminalGuard};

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

fn run_repl_session(extra_args: &[&str], input: &str) -> (bool, String, String) {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();

    let mut cmd = Command::new(exe);
    cmd.current_dir(&ws)
        .arg("--no-gui")
        .arg("-i")
        .args(extra_args)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());

    let mut child = cmd.spawn().expect("Spawn REPL subprocess");
    if let Some(mut stdin) = child.stdin.take() {
        let _ = stdin.write_all(input.as_bytes());
        let _ = stdin.flush();
    }

    let output = child.wait_with_output().expect("Wait REPL subprocess");
    let stdout = String::from_utf8_lossy(&output.stdout).to_string();
    let stderr = String::from_utf8_lossy(&output.stderr).to_string();
    (output.status.success(), stdout, stderr)
}

fn extract_disasm_lines(output: &str) -> Vec<String> {
    let mut collecting = false;
    let mut lines = Vec::new();
    for line in output.lines() {
        let trimmed = line.trim_end();
        if let Some(pos) = trimmed.find("--- Disassembly starting at") {
            collecting = true;
            lines.push(trimmed[pos..].to_string());
            continue;
        }
        if collecting {
            if trimmed.contains(": [") || trimmed.contains(": Even:") {
                lines.push(trimmed.to_string());
            } else if trimmed.starts_with("xl1200[") || trimmed.starts_with("[*] Exiting") {
                break;
            }
        }
    }
    lines
}

// ============================================================================
// Group 1: REPL "u" Disassembly Alias Parity with "d" and "disasm"
// ============================================================================

#[test]
fn challenge_repl_u_d_disasm_parity_default_pc() {
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let (ok_u, out_u, _) = run_repl_session(&["--ux1200"], "u\nquit\n");
    let (ok_d, out_d, _) = run_repl_session(&["--ux1200"], "d\nquit\n");
    let (ok_disasm, out_disasm, _) = run_repl_session(&["--ux1200"], "disasm\nquit\n");

    assert!(ok_u && ok_d && ok_disasm, "All three commands must exit 0");

    let lines_u = extract_disasm_lines(&out_u);
    let lines_d = extract_disasm_lines(&out_d);
    let lines_disasm = extract_disasm_lines(&out_disasm);

    assert!(!lines_u.is_empty(), "Disassembly lines must not be empty");
    assert_eq!(lines_u, lines_d, "'u' and 'd' disassembly must match verbatim");
    assert_eq!(lines_u, lines_disasm, "'u' and 'disasm' disassembly must match verbatim");
}

#[test]
fn challenge_repl_u_d_disasm_parity_explicit_octal_address() {
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let target = "0o777400100";
    let (ok_u, out_u, _) = run_repl_session(&["--ux1200"], &format!("u {target}\nquit\n"));
    let (ok_d, out_d, _) = run_repl_session(&["--ux1200"], &format!("d {target}\nquit\n"));
    let (ok_disasm, out_disasm, _) = run_repl_session(&["--ux1200"], &format!("disasm {target}\nquit\n"));

    assert!(ok_u && ok_d && ok_disasm);
    let lines_u = extract_disasm_lines(&out_u);
    let lines_d = extract_disasm_lines(&out_d);
    let lines_disasm = extract_disasm_lines(&out_disasm);

    assert_eq!(lines_u, lines_d);
    assert_eq!(lines_u, lines_disasm);
    assert!(lines_u[0].contains("Disassembly starting at 0o0777400100"));
}

#[test]
fn challenge_repl_u_d_disasm_parity_explicit_count_16() {
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let target = "0o777400100 16";
    let (ok_u, out_u, _) = run_repl_session(&["--ux1200"], &format!("u {target}\nquit\n"));
    let (ok_d, out_d, _) = run_repl_session(&["--ux1200"], &format!("d {target}\nquit\n"));
    let (ok_disasm, out_disasm, _) = run_repl_session(&["--ux1200"], &format!("disasm {target}\nquit\n"));

    assert!(ok_u && ok_d && ok_disasm);
    let lines_u = extract_disasm_lines(&out_u);
    let lines_d = extract_disasm_lines(&out_d);
    let lines_disasm = extract_disasm_lines(&out_disasm);

    assert_eq!(lines_u, lines_d);
    assert_eq!(lines_u, lines_disasm);
    // Header line + 16 disassembled word lines = 17 lines
    assert_eq!(lines_u.len(), 17, "Expected header plus 16 disassembled lines");
}

#[test]
fn challenge_repl_u_d_disasm_parity_hex_address() {
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let target = "0x00f80000 4";
    let (ok_u, out_u, _) = run_repl_session(&["--ux1200"], &format!("u {target}\nquit\n"));
    let (ok_d, out_d, _) = run_repl_session(&["--ux1200"], &format!("d {target}\nquit\n"));
    let (ok_disasm, out_disasm, _) = run_repl_session(&["--ux1200"], &format!("disasm {target}\nquit\n"));

    assert!(ok_u && ok_d && ok_disasm);
    let lines_u = extract_disasm_lines(&out_u);
    let lines_d = extract_disasm_lines(&out_d);
    let lines_disasm = extract_disasm_lines(&out_disasm);

    assert_eq!(lines_u, lines_d);
    assert_eq!(lines_u, lines_disasm);
    assert_eq!(lines_u.len(), 5, "Expected header plus 4 disassembled lines");
}

#[test]
fn challenge_repl_u_d_disasm_invalid_address_fallback() {
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let (ok_u, out_u, _) = run_repl_session(&["--ux1200"], "u not_an_address 4\nquit\n");
    let (ok_d, out_d, _) = run_repl_session(&["--ux1200"], "d not_an_address 4\nquit\n");

    assert!(ok_u && ok_d);
    let lines_u = extract_disasm_lines(&out_u);
    let lines_d = extract_disasm_lines(&out_d);

    assert_eq!(lines_u, lines_d, "Invalid address fallback must be identical");
    // Fallback disassembles at current PC (0o0777553140)
    assert!(lines_u[0].contains("0o0777553140"));
}

#[test]
fn challenge_repl_u_post_stepping_tracking() {
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    // Step 5 halfwords, then disassemble with 'u' vs 'd'
    let (ok_u, out_u, _) = run_repl_session(&["--ux1200"], "s 5\nu\nquit\n");
    let (ok_d, out_d, _) = run_repl_session(&["--ux1200"], "s 5\nd\nquit\n");

    assert!(ok_u && ok_d);
    let lines_u = extract_disasm_lines(&out_u);
    let lines_d = extract_disasm_lines(&out_d);

    assert_eq!(lines_u, lines_d, "Disassembly after stepping must match between 'u' and 'd'");
    // Current PC marker '=>' must exist in output
    assert!(lines_u.iter().any(|l| l.contains("=>")), "Must mark current PC with =>");
}

#[test]
fn challenge_repl_u_case_insensitivity() {
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let (ok_upper, out_upper, _) = run_repl_session(&["--ux1200"], "U 0o777400100 4\nquit\n");
    let (ok_lower, out_lower, _) = run_repl_session(&["--ux1200"], "u 0o777400100 4\nquit\n");

    assert!(ok_upper && ok_lower);
    let lines_upper = extract_disasm_lines(&out_upper);
    let lines_lower = extract_disasm_lines(&out_lower);
    assert_eq!(lines_upper, lines_lower, "'U' and 'u' must produce identical disassembly");
}

#[test]
fn challenge_repl_help_command_includes_u() {
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let (ok, stdout, _) = run_repl_session(&["--ux1200"], "help\nquit\n");
    assert!(ok);
    assert!(
        stdout.contains("disasm [addr] [count] / d / u"),
        "Help output must document 'u' alias for disassembly, got:\n{}",
        stdout
    );
}

// ============================================================================
// Group 2: CLI Flag Combinations Stress with `--debugger-on-halt`
// ============================================================================

#[test]
fn challenge_cli_debugger_on_halt_macivory_short_and_long_flag() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("docs/reference/macivory/fep/Device-PROM");
    if !prom.exists() {
        return;
    }

    for flag in ["--debugger-on-halt", "-H"] {
        let output = Command::new(exe)
            .current_dir(&ws)
            .args(["--macivory", "--no-gui", flag, "-s", "50"])
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped())
            .output()
            .unwrap_or_else(|_| panic!("Run with {}", flag));

        assert!(output.status.success(), "Must exit 0 with {}", flag);
        let stdout = String::from_utf8_lossy(&output.stdout);

        assert!(
            stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"),
            "Must intercept halt on MacIvory with {}",
            flag
        );
        assert!(stdout.contains("Cycle Count:    13"));
        assert!(stdout.contains("--- Register State ---"));
        assert!(stdout.contains("--- Disassembly Context ---"));
        assert!(stdout.contains("--- Control Stack (Top Words) ---"));
        assert!(stdout.contains("Non-interactive environment detected"));
    }
}

#[test]
fn challenge_cli_debugger_on_halt_ux1200_exact_boundary_stepping() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    // Step 18 (before halt): must NOT intercept halt
    let out_18 = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-s", "18"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run -s 18");
    assert!(out_18.status.success());
    let s_18 = String::from_utf8_lossy(&out_18.stdout);
    assert!(!s_18.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
    assert!(s_18.contains("Final cycle count: 18"));

    // Step 19 (last valid step): executes 19 steps without encountering halt
    let out_19 = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-s", "19"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run -s 19");
    assert!(out_19.status.success());
    let s_19 = String::from_utf8_lossy(&out_19.stdout);
    assert!(!s_19.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
    assert!(s_19.contains("Final cycle count: 19"));

    // Step 20 (encounters halt on instruction 20 fetch): must intercept halt
    let out_20 = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-s", "20"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run -s 20");
    assert!(out_20.status.success());
    let s_20 = String::from_utf8_lossy(&out_20.stdout);
    assert!(s_20.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
    assert!(s_20.contains("Cycle Count:    19"));

    // Step 100 (budget exceeds halt): must intercept halt at 19 without running 100
    let out_100 = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-s", "100"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run -s 100");
    assert!(out_100.status.success());
    let s_100 = String::from_utf8_lossy(&out_100.stdout);
    assert!(s_100.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
    assert!(s_100.contains("Cycle Count:    19"));
}

#[test]
fn challenge_cli_debugger_on_halt_ux1200_continuous_piped() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let start = Instant::now();
    // Continuous mode (no -s) with --debugger-on-halt and piped stdin
    let out = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--debugger-on-halt"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run continuous with debugger-on-halt");

    let elapsed = start.elapsed();
    assert!(elapsed < Duration::from_secs(5), "Must complete quickly (took {:?})", elapsed);
    assert!(out.status.success());

    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
    assert!(stdout.contains("Cycle Count:    19"));
    assert!(stdout.contains("Execution finished. Final cycle count: 19"));
}

#[test]
fn challenge_cli_debugger_on_halt_with_send_command_batch() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let out = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--debugger-on-halt", "--send-command", "Show Status", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run send-command with debugger-on-halt");

    assert!(out.status.success(), "Must exit 0");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("Queued command to FEP console: \"Show Status\""));
    assert!(stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
    assert!(stdout.contains("Cycle Count:    19"));
}

#[test]
fn challenge_cli_debugger_on_halt_macivory_send_command_batch() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("docs/reference/macivory/fep/Device-PROM");
    if !prom.exists() {
        return;
    }

    let out = Command::new(exe)
        .current_dir(&ws)
        .args(["--macivory", "--no-gui", "--debugger-on-halt", "--send-command", "Show Status", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run macivory send-command with debugger-on-halt");

    assert!(out.status.success(), "Must exit 0");
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("Queued command to FEP console: \"Show Status\""));
    assert!(stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
    assert!(stdout.contains("Cycle Count:    13"));
}

#[test]
fn challenge_cli_debugger_on_halt_with_trace_stepping() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let out = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-t", "1", "-s", "30"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run trace with debugger-on-halt");

    assert!(out.status.success());
    let stdout = String::from_utf8_lossy(&out.stdout);
    // Tracing lines printed
    assert!(stdout.contains("[CYCLE "), "Must contain trace lines [CYCLE ");
    // Diagnostic summary printed at halt
    assert!(stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
    assert!(stdout.contains("Cycle Count:    19"));
}

#[test]
fn challenge_cli_debugger_on_halt_with_breakpoint_before_halt() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let out = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-b", "0o0777553145", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run breakpoint with debugger-on-halt");

    assert!(out.status.success());
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("Breakpoint hit at: 0o0777553145"));
    // Must NOT trigger halt exception report because CPU stopped at breakpoint
    assert!(!stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
}

#[test]
fn challenge_cli_debugger_on_halt_with_max_cycles_limit() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    // Limit to 10 cycles, strictly before cycle 19 halt
    let out = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "--max-cycles", "10"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run max-cycles with debugger-on-halt");

    assert!(out.status.success());
    let stdout = String::from_utf8_lossy(&out.stdout);
    assert!(stdout.contains("Reached max cycle limit (10 cycles)"));
    assert!(!stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"));
}

#[test]
fn challenge_cli_debugger_on_halt_standalone_xl1200_and_nxp1000() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let rom = ws.join("ivory-fep-roms/fep330/rom.dump");
    if !rom.exists() {
        return;
    }

    // XL1200
    let out_xl = Command::new(exe)
        .current_dir(&ws)
        .args(["-m", "xl1200", "--no-gui", "-H", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run xl1200");
    assert!(out_xl.status.success());
    let s_xl = String::from_utf8_lossy(&out_xl.stdout);
    assert!(s_xl.contains("Platform Model: XL1200"));
    assert!(s_xl.contains("Batch stepping complete. Final cycle count: 50"));

    // NXP1000
    let out_nxp = Command::new(exe)
        .current_dir(&ws)
        .args(["-m", "nxp1000", "--no-gui", "-H", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run nxp1000");
    assert!(out_nxp.status.success());
    let s_nxp = String::from_utf8_lossy(&out_nxp.stdout);
    assert!(s_nxp.contains("Platform Model: NXP1000"));
    assert!(s_nxp.contains("Batch stepping complete. Final cycle count: 50"));
}

#[test]
fn challenge_cli_debugger_on_halt_save_snapshot_on_exit() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom.exists() {
        return;
    }

    let snap_path = std::env::temp_dir().join(format!("test_snap_m1_{}.json", std::process::id()));
    let _ = fs::remove_file(&snap_path);

    let out = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-s", "50", "--save-on-exit", snap_path.to_str().unwrap()])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run with save-on-exit");

    assert!(out.status.success());
    assert!(snap_path.exists(), "Snapshot file must be written to disk");

    let snap_res = EmulatorSnapshot::load_from_file(&snap_path);
    assert!(snap_res.is_ok(), "Snapshot must parse successfully");
    let snap = snap_res.unwrap();
    assert_eq!(snap.cycle_count, 19, "Snapshot must record cycle 19 at halt");
    assert_eq!(snap.cpu_state.pc.address, Address(0o0777553163), "Snapshot must record faulting PC");

    let _ = fs::remove_file(&snap_path);
}

// ============================================================================
// Group 3: Terminal Guard, Stdin Reader, and Summary Under Stress
// ============================================================================

#[test]
fn challenge_terminal_guard_repeated_lifecycle_safety() {
    let initial_is_tty = std::io::stdin().is_terminal();
    for _ in 0..500 {
        let guard = RawTerminalGuard::enter().expect("RawTerminalGuard::enter must succeed");
        assert_eq!(guard.is_raw(), initial_is_tty, "is_raw must match stdin TTY status");
        drop(guard);
    }
}

#[test]
fn challenge_non_blocking_stdin_reader_spawn_drop_immediate() {
    // Spawn and drop NonBlockingStdinReader under 1GB virtual memory limit
    for _ in 0..5 {
        let reader = NonBlockingStdinReader::spawn();
        assert!(reader.try_recv().is_none(), "Reader queue should initially be empty");
        drop(reader);
        std::thread::sleep(Duration::from_millis(15));
    }
}

#[test]
fn challenge_diagnostic_summary_extreme_edge_cases() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut dbg = Debugger::new(bus);

    // 1. Underflow edge case: PC = 0, SP = 0
    dbg.cpu.state.pc = Pc::new(Address(0), Phase::Even);
    dbg.cpu.state.sp = Address(0);
    dbg.cpu.state.fp = Address(0);
    dbg.cpu.state.lp = Address(0);
    dbg.cpu.state.tos = Word::new(CdrCode::Illegal, DataType::Null, 0);

    let s1 = dbg.format_diagnostic_summary("Zero boundary test");
    assert!(s1.contains("Fault Reason:   Zero boundary test"));
    assert!(s1.contains("Faulting PC:    0o0000000000"));
    assert!(s1.contains("SP:             0o0000000000"));

    // 2. Overflow edge case: PC = u32::MAX, SP = u32::MAX
    dbg.cpu.state.pc = Pc::new(Address(u32::MAX), Phase::Odd);
    dbg.cpu.state.sp = Address(u32::MAX);
    dbg.cpu.state.tos = Word::new(CdrCode::Jump, DataType::Unknown(0o77), 0xFFFFFFFF);

    let s2 = dbg.format_diagnostic_summary("Max boundary test");
    assert!(s2.contains("Fault Reason:   Max boundary test"));
    assert!(s2.contains("Phase: Odd"));

    // 3. Special data types
    dbg.cpu.state.tos = Word::new(CdrCode::Normal, DataType::Locative, 0x12345678);
    let s3 = dbg.format_diagnostic_summary("Tag Locative test");
    assert!(s3.contains("Tag: Locative"));
}

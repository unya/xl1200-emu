//! Comprehensive Integration & Diagnostic Tests for "Debugger on Halt" Facility (Milestone 1)
//!
//! Verifies:
//! 1. `Debugger::format_diagnostic_summary` and `print_diagnostic_summary`:
//!    - Rich post-mortem output on halt/exception.
//!    - Fault reason, cycle count, PC, PMA, memory word, instruction disassembly.
//!    - Registers: SP, FP, LP, TOS, Continuation, Control register (decoded fields).
//!    - Context window: 3 instructions before, faulting PC, 3 instructions after.
//!    - Control stack dump: top 8 items on stack.
//! 2. `CallIndirect` non-callable target:
//!    - Sets `self.state.halted = true;` when target has non-executable tag.
//! 3. REPL `"u"` alias:
//!    - `"u"` alias for disassembly in REPL dispatch produces valid disassembly matching `"d"`.
//! 4. CLI `--debugger-on-halt` and `-H` flag:
//!    - CLI help documents `-H, --debugger-on-halt`.
//!    - Intercepts unexpected halts in batch runs with piped stdin and outputs diagnostic summary.
//!    - Non-interactive batch safety: detects `!stdin().is_terminal()`, avoids blocking/hanging on `readline()`.
//!    - Default behavior preserves standard batch stepping when `--debugger-on-halt` is omitted.
//!    - Subsequent `--send-command` stepping is safely guarded when CPU is halted.

use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;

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
// Section 1: Debugger Diagnostic Summary Formatting Unit Tests
// ============================================================================

#[test]
fn test_diagnostic_summary_formatting_fields() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut dbg = Debugger::new(bus);
    dbg.bus.allow_rom_writes = true;

    // Set distinctive state values
    dbg.cpu.state.cycle_count = 42;
    dbg.cpu.state.pc = Pc::new(Address(0o0777553163), Phase::Even);
    dbg.cpu.state.sp = Address(0o0000020022);
    dbg.cpu.state.fp = Address(0o0000020000);
    dbg.cpu.state.lp = Address(0o0000020000);
    dbg.cpu.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, 0x0001c035);
    dbg.cpu.registers.continuation = Word::new(CdrCode::Next, DataType::PhysicalAddress, 0x00002000);
    dbg.cpu.state.control = 0x00000200; // CallerFrameSize=1

    // Populate memory around PC with test words
    dbg.bus.write_word(Address(0o0777553160), Word::new(CdrCode::Next, DataType::Fixnum, 0x11111111));
    dbg.bus.write_word(Address(0o0777553161), Word::new(CdrCode::Next, DataType::Fixnum, 0x22222222));
    dbg.bus.write_word(Address(0o0777553162), Word::new(CdrCode::Next, DataType::Fixnum, 0x33333333));
    dbg.bus.write_word(Address(0o0777553163), Word::new(CdrCode::Next, DataType::Null, 0x1106f9d8));
    dbg.bus.write_word(Address(0o0777553164), Word::new(CdrCode::Next, DataType::Null, 0x00000000));
    dbg.bus.write_word(Address(0o0777553165), Word::new(CdrCode::Next, DataType::Null, 0x00000000));
    dbg.bus.write_word(Address(0o0777553166), Word::new(CdrCode::Next, DataType::Null, 0x00000000));

    // Populate stack entries
    for i in 0..8 {
        let addr = Address(0o0000020022 - i);
        dbg.bus.write_word(addr, Word::new(CdrCode::Next, DataType::Fixnum, 0x100 + i));
    }

    let reason = "Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC 0o0777553163:even";
    let summary = dbg.format_diagnostic_summary(reason);

    // 1. Header and identification
    assert!(summary.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"), "Summary header missing");
    assert!(summary.contains(&format!("Fault Reason:   {}", reason)), "Fault reason missing");
    assert!(summary.contains("Cycle Count:    42"), "Cycle count missing");

    // 2. PC, PMA, Word, Disassembly
    assert!(summary.contains("Faulting PC:    0o0777553163"), "Faulting PC octal missing");
    assert!(summary.contains("Phase: Even"), "PC phase missing");
    assert!(summary.contains("PMA:"), "PMA missing");
    assert!(summary.contains("Memory Word:"), "Memory Word missing");
    assert!(summary.contains("Tag: Null"), "Tag missing in memory word");
    assert!(summary.contains("CDR: Next"), "CDR missing in memory word");
    assert!(summary.contains("0x1106f9d8"), "Data missing in memory word");
    assert!(summary.contains("Disassembly:    =>"), "Disassembly arrow missing");

    // 3. Register State
    assert!(summary.contains("--- Register State ---"), "Register State header missing");
    assert!(summary.contains("SP:             0o0000020022"), "SP missing");
    assert!(summary.contains("FP:             0o0000020000"), "FP missing");
    assert!(summary.contains("LP:             0o0000020000"), "LP missing");
    assert!(summary.contains("TOS:"), "TOS missing");
    assert!(summary.contains("0x0001c035"), "TOS payload missing");
    assert!(summary.contains("Continuation:"), "Continuation missing");
    assert!(summary.contains("Control:"), "Control missing");
    assert!(summary.contains("TrapMode="), "Control TrapMode field missing");
    assert!(summary.contains("Preempt="), "Control Preempt field missing");
    assert!(summary.contains("CallerFrameSize="), "Control CallerFrameSize field missing");
    assert!(summary.contains("ArgSize="), "Control ArgSize field missing");

    // 4. Disassembly Context Window (3 before, current, 3 after)
    assert!(summary.contains("--- Disassembly Context ---"), "Disassembly Context header missing");
    assert!(summary.contains("0o0777553160:"), "Context -3 missing");
    assert!(summary.contains("0o0777553161:"), "Context -2 missing");
    assert!(summary.contains("0o0777553162:"), "Context -1 missing");
    assert!(summary.contains("=> 0o0777553163:"), "Current PC marker in context missing");
    assert!(summary.contains("0o0777553164:"), "Context +1 missing");
    assert!(summary.contains("0o0777553165:"), "Context +2 missing");
    assert!(summary.contains("0o0777553166:"), "Context +3 missing");

    // 5. Control Stack Dump (Top 8 entries)
    assert!(summary.contains("--- Control Stack (Top Words) ---"), "Stack dump header missing");
    assert!(summary.contains("[TOS] SP[+00] 0o0000020022:"), "TOS stack marker missing");
    assert!(summary.contains("SP[-01] 0o0000020021:"), "Stack -1 missing");
    assert!(summary.contains("SP[-07] 0o0000020013:"), "Stack -7 missing");
}

#[test]
fn test_diagnostic_summary_print_executes() {
    let bus = SystemBus::new(RomImage::empty());
    let dbg = Debugger::new(bus);
    // Ensure print_diagnostic_summary does not panic
    dbg.print_diagnostic_summary("Unit test sanity check reason");
}

// ============================================================================
// Section 2: CallIndirect Non-Callable Target Sets Halted
// ============================================================================

#[test]
fn test_call_indirect_non_callable_target_sets_halted() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let code_addr = Address(0o1000);
    let target_addr = Address(0o2000);

    // Write a CallIndirect instruction pointing to target_addr
    bus.write_word(code_addr, Word::new(CdrCode::Next, DataType::CallIndirect, target_addr.0));

    // Target contains a non-callable word (DataType::Null)
    bus.write_word(target_addr, Word::new(CdrCode::Next, DataType::Null, 0x12345678));

    cpu.state.pc = Pc::new(code_addr, Phase::Even);
    cpu.state.halted = false;

    let res = cpu.step(&mut bus);
    assert!(res.is_err(), "CallIndirect to non-callable target must return Err");
    let err_msg = res.unwrap_err();
    assert!(
        err_msg.contains("call-indirect-non-callable-target"),
        "Error message must indicate non-callable target, got: {}",
        err_msg
    );
    assert!(
        cpu.state.halted,
        "CPU state.halted must be set to true on non-callable target"
    );
}

// ============================================================================
// Section 3: CLI Argument Parsing & Help Documentation
// ============================================================================

#[test]
fn test_cli_help_documents_debugger_on_halt_flags() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();

    let output = Command::new(exe)
        .current_dir(&ws)
        .arg("--help")
        .output()
        .expect("Run xl1200-emu --help");

    assert!(output.status.success(), "--help must exit with 0");
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout.contains("-H, --debugger-on-halt"),
        "--help must document -H, --debugger-on-halt flag, got:\n{}",
        stdout
    );
    assert!(
        stdout.contains("Automatically drop into interactive debugger REPL"),
        "--help must explain debugger-on-halt purpose"
    );
}

// ============================================================================
// Section 4: Interactive REPL Disassembly Alias "u" Tests
// ============================================================================

#[test]
fn test_repl_u_alias_disassembles() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    // 1. Run REPL session using "u" command
    let mut child_u = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-i"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn REPL with 'u'");

    if let Some(mut stdin) = child_u.stdin.take() {
        let _ = stdin.write_all(b"u\nquit\n");
        let _ = stdin.flush();
    }

    let output_u = child_u.wait_with_output().expect("Wait child_u");
    assert!(output_u.status.success(), "REPL with 'u' must exit 0");
    let stdout_u = String::from_utf8_lossy(&output_u.stdout);
    assert!(
        stdout_u.contains("--- Disassembly starting at"),
        "Output from 'u' command must contain disassembly header, got:\n{}",
        stdout_u
    );
    assert!(
        stdout_u.contains("=>"),
        "Output from 'u' command must mark current PC with '=>'"
    );

    // 2. Run REPL session using "d" command
    let mut child_d = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-i"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn REPL with 'd'");

    if let Some(mut stdin) = child_d.stdin.take() {
        let _ = stdin.write_all(b"d\nquit\n");
        let _ = stdin.flush();
    }

    let output_d = child_d.wait_with_output().expect("Wait child_d");
    assert!(output_d.status.success(), "REPL with 'd' must exit 0");
    let stdout_d = String::from_utf8_lossy(&output_d.stdout);

    // Extract the disassembly portions and verify "u" and "d" produce identical disassembly
    let u_disasm = stdout_u
        .lines()
        .filter(|l| l.contains("--- Disassembly") || l.contains("=>") || l.starts_with("  0o"))
        .collect::<Vec<_>>();
    let d_disasm = stdout_d
        .lines()
        .filter(|l| l.contains("--- Disassembly") || l.contains("=>") || l.starts_with("  0o"))
        .collect::<Vec<_>>();

    assert_eq!(
        u_disasm, d_disasm,
        "'u' and 'd' commands must produce identical disassembly output"
    );
}

// ============================================================================
// Section 5: CLI Debugger-on-Halt Non-Interactive & Batch Safety Tests
// ============================================================================

#[test]
fn test_cli_debugger_on_halt_batch_non_interactive_ux1200() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    let start = Instant::now();
    // Run with --debugger-on-halt and piped stdin (non-interactive)
    let child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--debugger-on-halt", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn xl1200-emu with --debugger-on-halt");

    let output = child.wait_with_output().expect("Wait child");
    let elapsed = start.elapsed();

    // Must NOT hang or deadlock waiting on stdin
    assert!(
        elapsed < Duration::from_secs(4),
        "Must finish quickly without hanging on stdin (took {:?})",
        elapsed
    );
    assert!(output.status.success(), "Must exit cleanly with 0");

    let combined = format!(
        "{}\n{}",
        String::from_utf8_lossy(&output.stdout),
        String::from_utf8_lossy(&output.stderr)
    );

    // Verify rich diagnostic report was printed
    assert!(
        combined.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"),
        "Diagnostic report banner missing, got:\n{}",
        combined
    );
    assert!(
        combined.contains("Fault Reason:"),
        "Fault reason line missing"
    );
    assert!(
        combined.contains("Cycle Count:    19"),
        "Cycle count 19 expected for UX1200 early halt"
    );
    assert!(
        combined.contains("Faulting PC:    0o0777553163"),
        "Faulting PC 0o0777553163 missing"
    );
    assert!(
        combined.contains("--- Register State ---"),
        "Register state section missing"
    );
    assert!(
        combined.contains("--- Disassembly Context ---"),
        "Disassembly context section missing"
    );
    assert!(
        combined.contains("--- Control Stack (Top Words) ---"),
        "Stack dump section missing"
    );
    assert!(
        combined.contains("Non-interactive environment detected (stdin is not a TTY). Post-mortem state captured above."),
        "Non-interactive environment notice missing"
    );
}

#[test]
fn test_cli_debugger_on_halt_short_flag_h() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    let start = Instant::now();
    // Run with -H flag and piped stdin
    let child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn xl1200-emu with -H");

    let output = child.wait_with_output().expect("Wait child");
    let elapsed = start.elapsed();

    assert!(elapsed < Duration::from_secs(4), "Must finish quickly (took {:?})", elapsed);
    assert!(output.status.success(), "Must exit cleanly with 0");

    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"),
        "Diagnostic report must be emitted with -H flag"
    );
    assert!(
        stdout.contains("Non-interactive environment detected"),
        "Non-interactive notice must be emitted"
    );
}

#[test]
fn test_cli_default_no_debugger_on_halt_in_batch() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    // Run standard batch mode without -H or --debugger-on-halt
    let output = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run batch without debugger-on-halt");

    assert!(output.status.success(), "Must exit cleanly with 0");
    let stdout = String::from_utf8_lossy(&output.stdout);

    // In default batch mode without -H, standard halt log is emitted without full diagnostic summary
    assert!(
        stdout.contains("CPU halted at cycle 19"),
        "Standard halt message must be present"
    );
    assert!(
        !stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"),
        "Full diagnostic summary must NOT be emitted when --debugger-on-halt was omitted in batch"
    );
}

#[test]
fn test_cli_send_command_guarded_against_halted_cpu() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    // Run batch with --send-command and -s 50 where CPU halts at cycle 19
    let output = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--send-command", "Show Status", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Run send-command with halted CPU");

    // Must exit cleanly without crashing with "CPU execution error while consuming command: CPU is halted"
    assert!(output.status.success(), "Must exit with code 0");
    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout.contains("CPU halted at cycle 19"),
        "Must cleanly note CPU halt at cycle 19"
    );
}

//! Empirical Challenger Tests for Milestone 1: Debugger-on-Halt Facility
//!
//! Adversarial verification under adverse conditions:
//! 1. Halt Conditions:
//!    - `%halt` instruction execution
//!    - Uninitialized `DataType::Null` instruction fetch
//!    - Bus faults (NXM unmapped address, hardware register space, unmapped ROM)
//!    - Non-callable call targets (`CallIndirect` to Null, Fixnum, Symbol, Locative, chained forwarders)
//! 2. Stdin & Process Edge Cases:
//!    - Piped empty input (immediate EOF on stdin)
//!    - Closed stdin (`Stdio::null()`)
//!    - Piped REPL commands terminated by EOF (without explicit `quit`)
//!    - Piped REPL commands with unknown commands and multi-step inspection (`u`, `r`, `m`, `st`)
//!    - CLI batch execution timing (< 4s, no deadlocks)
//! 3. Diagnostic Summary Field Assertions & Boundary Conditions:
//!    - Comprehensive field verification (Header, Reason, Cycle, PC, PMA, Word, Disasm, Regs, Context, Stack)
//!    - Boundary conditions: PC at 0, PC at max address, SP at 0, SP < 8, Odd phase PC, negative signed TOS
//! 4. Repeatability & Determinism:
//!    - Repeated resets and halt interception consistency

use std::io::Write;
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::HalfwordInstruction;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::hw::HardwareManager;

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

fn pack_instruction_word(even: HalfwordInstruction, odd: HalfwordInstruction, cdr: CdrCode) -> Word {
    let even_raw = even.raw & 0x3_FFFF;
    let odd_raw = odd.raw & 0x3_FFFF;
    let data = even_raw | ((odd_raw & 0x3FFF) << 18);
    let tag_bits = 0o60 | (((odd_raw >> 14) & 0xF) as u8);
    let tag = DataType::from_bits(tag_bits);
    Word::new(cdr, tag, data)
}

// ============================================================================
// Group 1: Halt Condition Stress Testing
// ============================================================================

#[test]
fn test_adversarial_halt_opcode_execution() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let code_addr = Address(0o2000);
    // Halt instruction is opcode 0o057 in packed halfword (tag 0o60)
    let halt_inst = HalfwordInstruction::from_raw((ivory_core::instruction::op::HALT as u32) << 10);
    let halt_word = pack_instruction_word(halt_inst, halt_inst, CdrCode::Next);
    bus.write_word(code_addr, halt_word);

    cpu.state.pc = Pc::new(code_addr, Phase::Even);
    cpu.state.halted = false;

    // Step the halt instruction
    let res = cpu.step(&mut bus);
    assert!(res.is_ok(), "CPU step on %halt returns Ok");
    assert!(cpu.state.halted, "CPU state.halted must be true after %halt execution");

    // Stepping a halted CPU must return an Err("CPU is halted")
    let step_again = cpu.step(&mut bus);
    assert!(step_again.is_err(), "Stepping an already halted CPU must return Err");
    assert_eq!(step_again.unwrap_err(), "CPU is halted");
}

#[test]
fn test_adversarial_uninitialized_null_instruction_fetch() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let code_addr = Address(0o3000);
    // Word at code_addr is DataType::Null
    bus.write_word(code_addr, Word::new(CdrCode::Next, DataType::Null, 0xdeadbeef));

    cpu.state.pc = Pc::new(code_addr, Phase::Even);
    cpu.state.halted = false;

    let res = cpu.step(&mut bus);
    assert!(res.is_err(), "Fetching DataType::Null must return Err");
    let err_msg = res.unwrap_err();
    assert!(
        err_msg.contains("Sequencer error: instruction fetch encountered uninitialized DataType::Null"),
        "Error message must specify Null sequencer error, got: {}",
        err_msg
    );
    assert!(cpu.state.halted, "CPU state.halted must be true on Null fetch");
}

#[test]
fn test_adversarial_bus_fault_hardware_register_fetch() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    bus.attach_hardware(HardwareManager::new());
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    // Hardware register address: e.g. 0x00880000 (VMA for motherboard peripherals)
    let hw_addr = Address(0x0088_0000);
    cpu.state.pc = Pc::new(hw_addr, Phase::Even);
    cpu.state.halted = false;

    let res = cpu.step(&mut bus);
    assert!(res.is_err(), "Fetching from hardware register space must fail");
    let err = res.unwrap_err();
    assert!(
        err.contains("Bus fault: instruction fetch attempted from hardware register space"),
        "Expected hardware register bus fault, got: {}",
        err
    );
    assert!(cpu.state.halted, "CPU must be marked halted on bus fault");
}

#[test]
fn test_adversarial_bus_fault_unmapped_nxm_fetch() {
    let bus = SystemBus::new(RomImage::empty());
    // allow_rom_writes is false, memory is empty, ROM is empty
    let unmapped_addr = Address(0o0100000000); // 16 MW - outside 8MW RAM
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let mut bus_mut = bus;
    cpu.state.pc = Pc::new(unmapped_addr, Phase::Even);
    cpu.state.halted = false;

    let res = cpu.step(&mut bus_mut);
    assert!(res.is_err(), "Fetching from unmapped NXM must return Err");
    let err = res.unwrap_err();
    assert!(
        err.contains("Bus fault: instruction fetch from unmapped physical address"),
        "Expected NXM bus fault, got: {}",
        err
    );
    assert!(cpu.state.halted, "CPU must be marked halted on NXM bus fault");
}

#[test]
fn test_adversarial_bus_fault_unmapped_boot_rom_fetch() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = false; // authentic ROM mode
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    // Boot ROM address 0o777400100 but ROM image is empty
    let rom_addr = Address(0o777400100);
    cpu.state.pc = Pc::new(rom_addr, Phase::Even);
    cpu.state.halted = false;

    let res = cpu.step(&mut bus);
    assert!(res.is_err(), "Fetching from empty ROM must return Err");
    let err = res.unwrap_err();
    assert!(
        err.contains("Bus fault: instruction fetch from unmapped ROM address"),
        "Expected unmapped ROM bus fault, got: {}",
        err
    );
    assert!(cpu.state.halted, "CPU must be marked halted on unmapped ROM bus fault");
}

#[test]
fn test_adversarial_call_indirect_non_callable_matrix() {
    let non_callable_types = [
        (DataType::Null, 0x00000000),
        (DataType::Fixnum, 0x00000042),
        (DataType::Symbol, 0x00012345),
        (DataType::Locative, 0x00002000),
        (DataType::Character, 0x00000065),
        (DataType::String, 0x00003000),
    ];

    for (tag, payload) in non_callable_types {
        let mut bus = SystemBus::new(RomImage::empty());
        bus.allow_rom_writes = true;
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);

        let code_addr = Address(0o4000);
        let target_addr = Address(0o5000);

        bus.write_word(code_addr, Word::new(CdrCode::Next, DataType::CallIndirect, target_addr.0));
        bus.write_word(target_addr, Word::new(CdrCode::Next, tag, payload));

        cpu.state.pc = Pc::new(code_addr, Phase::Even);
        cpu.state.halted = false;

        let res = cpu.step(&mut bus);
        assert!(
            res.is_err(),
            "CallIndirect targeting {:?} must return Err",
            tag
        );
        let err = res.unwrap_err();
        assert!(
            err.contains("call-indirect-non-callable-target"),
            "Error must identify call-indirect-non-callable-target, got: {}",
            err
        );
        assert!(
            cpu.state.halted,
            "CPU state.halted must be true for non-callable target {:?}",
            tag
        );
    }
}

#[test]
fn test_adversarial_call_indirect_forwarding_chain_ending_in_non_callable() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let code_addr = Address(0o4000);
    let hop1_addr = Address(0o4010);
    let hop2_addr = Address(0o4020);
    let hop3_addr = Address(0o4030);

    // CallIndirect -> hop1 (OneQForward) -> hop2 (HeaderForward) -> hop3 (Fixnum 0x999)
    bus.write_word(code_addr, Word::new(CdrCode::Next, DataType::CallIndirect, hop1_addr.0));
    bus.write_word(hop1_addr, Word::new(CdrCode::Next, DataType::OneQForward, hop2_addr.0));
    bus.write_word(hop2_addr, Word::new(CdrCode::Next, DataType::HeaderForward, hop3_addr.0));
    bus.write_word(hop3_addr, Word::new(CdrCode::Next, DataType::Fixnum, 0x999));

    cpu.state.pc = Pc::new(code_addr, Phase::Even);
    cpu.state.halted = false;

    let res = cpu.step(&mut bus);
    assert!(res.is_err(), "Chained forwarding pointer to Fixnum must return Err");
    let err = res.unwrap_err();
    assert!(
        err.contains("call-indirect-non-callable-target"),
        "Must identify non-callable terminal target, got: {}",
        err
    );
    assert!(cpu.state.halted, "CPU must be halted on non-callable forwarding resolution");
}

// ============================================================================
// Group 2: Stdin Edge Cases & Non-Interactive Safety
// ============================================================================

#[test]
fn test_adversarial_piped_empty_stdin_with_debugger_on_halt() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    let start = Instant::now();
    // Spawn with piped stdin, but write nothing and close immediately (simulate empty pipe /dev/null)
    let mut child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "--debugger-on-halt", "-s", "50"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn xl1200-emu");

    // Immediately drop stdin
    drop(child.stdin.take());

    let output = child.wait_with_output().expect("Wait child");
    let elapsed = start.elapsed();

    assert!(
        elapsed < Duration::from_secs(4),
        "Piped empty stdin must finish quickly without hanging (took {:?})",
        elapsed
    );
    assert!(output.status.success(), "Must exit 0");

    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"),
        "Must emit diagnostic summary on halt"
    );
    assert!(
        stdout.contains("Non-interactive environment detected (stdin is not a TTY)"),
        "Must detect non-interactive TTY"
    );
}

#[test]
fn test_adversarial_closed_stdin_null_with_debugger_on_halt() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    let start = Instant::now();
    // Spawn with Stdio::null() (no stdin at all)
    let child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-H", "-s", "50"])
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn xl1200-emu with Stdio::null");

    let output = child.wait_with_output().expect("Wait child");
    let elapsed = start.elapsed();

    assert!(
        elapsed < Duration::from_secs(4),
        "Closed stdin must finish quickly without deadlocks (took {:?})",
        elapsed
    );
    assert!(output.status.success(), "Must exit 0");

    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout.contains("IVORY CPU HALT / EXCEPTION INTERCEPTED"),
        "Diagnostic report must be emitted"
    );
}

#[test]
fn test_adversarial_repl_eof_handling_without_quit() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    let start = Instant::now();
    // Launch interactive REPL (-i) and pipe commands that do NOT end in 'quit', followed by immediate EOF
    let mut child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-i"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn REPL");

    if let Some(mut stdin) = child.stdin.take() {
        // Send a command but do NOT send quit; close pipe directly to send EOF
        let _ = stdin.write_all(b"regs\n");
        let _ = stdin.flush();
        drop(stdin);
    }

    let output = child.wait_with_output().expect("Wait child");
    let elapsed = start.elapsed();

    assert!(
        elapsed < Duration::from_secs(4),
        "REPL must handle EOF cleanly and exit without hanging (took {:?})",
        elapsed
    );
    assert!(output.status.success(), "REPL on EOF must exit with code 0");

    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(
        stdout.contains("^D (EOF)"),
        "Must print EOF notice ^D (EOF), got:\n{}",
        stdout
    );
    assert!(
        stdout.contains("=== CPU Execution State"),
        "Must have executed regs command before EOF"
    );
}

#[test]
fn test_adversarial_repl_multicommand_batch_with_unknown_cmd() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping: authentic solstice-device.prom missing");
        return;
    }

    let mut child = Command::new(exe)
        .current_dir(&ws)
        .args(["--ux1200", "--no-gui", "-i"])
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .spawn()
        .expect("Spawn REPL");

    if let Some(mut stdin) = child.stdin.take() {
        // Feed sequence: empty line, whitespace, regs, stack, disasm alias u, unknown command, quit
        let input = b"\n   \nr\nst 4\nu 0o777400100 2\nnonexistent_cmd_xyz\nq\n";
        let _ = stdin.write_all(input);
        let _ = stdin.flush();
    }

    let output = child.wait_with_output().expect("Wait child");
    assert!(output.status.success(), "REPL multi-command script must exit 0");

    let stdout = String::from_utf8_lossy(&output.stdout);
    assert!(stdout.contains("=== CPU Execution State"), "Must execute 'r'");
    assert!(stdout.contains("--- Control Stack (Top 4 words) ---"), "Must execute 'st 4'");
    assert!(stdout.contains("--- Disassembly starting at 0o0777400100 ---"), "Must execute 'u'");
    assert!(
        stdout.contains("[!] Unknown command: 'nonexistent_cmd_xyz'"),
        "Must report unknown command gracefully"
    );
    assert!(stdout.contains("Exiting debugger. Goodbye."), "Must exit cleanly on 'q'");
}

// ============================================================================
// Group 3: Diagnostic Summary Field Assertions & Boundary Conditions
// ============================================================================

#[test]
fn test_adversarial_diagnostic_summary_extreme_boundaries() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut dbg = Debugger::new(bus);
    dbg.bus.allow_rom_writes = true;

    // Boundary 1: PC at Address 0, SP at Address 0
    dbg.cpu.state.cycle_count = 0;
    dbg.cpu.state.pc = Pc::new(Address(0), Phase::Even);
    dbg.cpu.state.sp = Address(0);
    dbg.cpu.state.fp = Address(0);
    dbg.cpu.state.lp = Address(0);
    dbg.cpu.state.tos = Word::new(CdrCode::Next, DataType::Fixnum, 0xFFFF_FFFF); // signed -1

    let summary = dbg.format_diagnostic_summary("Zero-address boundary stress test");

    assert!(summary.contains("Faulting PC:    0o0000000000 (0x00000000) [Phase: Even]"));
    assert!(summary.contains("Cycle Count:    0"));
    assert!(summary.contains("Signed: -1"));
    assert!(summary.contains("--- Disassembly Context ---"));
    assert!(summary.contains("=> 0o0000000000:"));
    // Stack at SP=0 should have exactly 1 entry (depth = 8.min(0 + 1) = 1)
    assert!(summary.contains("[TOS] SP[+00] 0o0000000000:"));
    assert!(!summary.contains("SP[-01]"), "SP=0 must not underflow or dump SP[-01]");

    // Boundary 2: PC in Odd phase at max address
    dbg.cpu.state.pc = Pc::new(Address(0xFFFF_FFFF), Phase::Odd);
    dbg.cpu.state.sp = Address(3); // depth should be 4
    let summary_max = dbg.format_diagnostic_summary("Max-address Odd-phase test");
    assert!(summary_max.contains("[Phase: Odd]"));
    assert!(summary_max.contains("SP[+00] 0o0000000003:"));
    assert!(summary_max.contains("SP[-03] 0o0000000000:"));
    assert!(!summary_max.contains("SP[-04]"), "SP=3 must not dump SP[-04]");
}

#[test]
fn test_adversarial_diagnostic_summary_all_control_register_fields() {
    let bus = SystemBus::new(RomImage::empty());
    let mut dbg = Debugger::new(bus);

    // Set control register bits:
    // ArgSize = 0x2A (42) -> bits <7:0>
    // TrapMode = 1 -> bit 8 = 0x100
    // CallerFrameSize = 0x1F (31) -> bits <16:9> = (31 << 9) = 0x3E00
    // Preempt = 1 -> bit 10 = 0x400
    let control_val = 42 | (1 << 8) | (31 << 9) | (1 << 10);
    dbg.cpu.state.control = control_val;

    let summary = dbg.format_diagnostic_summary("Control register decode test");

    assert!(summary.contains("TrapMode=1"), "TrapMode bit must decode to 1");
    assert!(summary.contains("Preempt=1"), "Preempt bit must decode to 1");
    assert!(summary.contains("CallerFrameSize=31"), "CallerFrameSize must decode to 31");
    assert!(summary.contains("ArgSize=42"), "ArgSize must decode to 42");
}

// ============================================================================
// Group 4: Repeatability & Determinism
// ============================================================================

#[test]
fn test_adversarial_deterministic_halt_repetition() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut dbg = Debugger::new(bus);
    dbg.bus.allow_rom_writes = true;

    let halt_addr = Address(0o7000);
    let halt_inst = HalfwordInstruction::from_raw((ivory_core::instruction::op::HALT as u32) << 10);
    dbg.bus.write_word(
        halt_addr,
        pack_instruction_word(
            halt_inst, // %halt Even
            halt_inst, // %halt Odd
            CdrCode::Next,
        ),
    );

    // Run 10 consecutive reset-and-halt iterations
    for iteration in 0..10 {
        dbg.cpu.state.halted = false;
        dbg.cpu.state.cycle_count = 0;
        dbg.cpu.state.pc = Pc::new(halt_addr, Phase::Even);

        let res = dbg.step_instruction();
        assert!(res.is_ok(), "Iteration {} step must succeed", iteration);
        assert!(dbg.cpu.state.halted, "Iteration {} must be halted", iteration);
        assert_eq!(dbg.cpu.state.cycle_count, 1, "Cycle count must be exactly 1");

        let summary = dbg.format_diagnostic_summary("Repeated halt verification");
        assert!(summary.contains("Cycle Count:    1"));
        assert!(summary.contains("Faulting PC:    0o0000007000"));
    }
}

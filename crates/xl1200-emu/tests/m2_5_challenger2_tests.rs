//! Empirical Challenger 2 Verification & Stress Suite for Milestone 2.5
//!
//! Objectives:
//! 1. Deep Stepping & Stack Invariant:
//!    - Step 5,000 cycles in Coprocessor Mode; verify zero stack drift (SP == 0o20000, FP == 0o20000, LP == 0o20000).
//! 2. Graceful Subroutine Fallback Resilience:
//!    - Test unmapped or unsupported subroutine calls: verify stack resets to 0o000100000, warning is emitted to ColdLoadChannel,
//!      prompt "FEP> " returns, and CPU status remains Running (no panics, halts, or illegal memory access).
//! 3. Consecutive Fallbacks & Recovery:
//!    - Test multiple consecutive unmapped/unsupported commands followed by authentic commands (Show Status, Help).
//! 4. Fullword Call Trampoline into Unmapped Space:
//!    - Execute CallCompiledEven targeting unmapped kernel space and verify graceful trampoline recovery.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::{generate_coprocessor_bootloader_with_fallback, COPROCESSOR_BOOT_ENTRY};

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

fn setup_test_debugger() -> Debugger {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let rom = if prom_path.exists() {
        RomImage::from_dump_file(&prom_path).unwrap_or_else(|_| RomImage::empty())
    } else {
        RomImage::empty()
    };

    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
    let mut bus = SystemBus::new(rom);
    let mut ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        if kernel_path.exists() { Some(&kernel_path) } else { None },
        None,
        None,
        0,
    );
    ls.cold_load.print_to_stdout = false;

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    // Step until prompt is reached
    let mut prompt_reached = false;
    for _ in 0..500 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        if dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ") {
            prompt_reached = true;
            break;
        }
    }
    assert!(prompt_reached, "Prompt FEP> must be rendered by genuine guest execution");
    assert!(!dbg.cpu.state.halted, "CPU must not be halted");
    dbg
}

fn execute_command_and_wait(dbg: &mut Debugger, cmd: &str, max_drain_steps: usize) {
    let ls = dbg.life_support.as_mut().unwrap();
    assert!(ls.cold_load.send_command(&mut dbg.bus, cmd));

    // Wait for keystrokes to be consumed
    let mut consumed = false;
    for _ in 0..3000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        if dbg.life_support.as_ref().unwrap().cold_load.keyboard_queue.filled(&dbg.bus) == 0 {
            consumed = true;
            break;
        }
    }
    assert!(consumed, "Keystrokes for command '{}' must be consumed", cmd);

    // Step until display output is emitted and prompt returns to loop entry
    for i in 0..max_drain_steps {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        let ls = dbg.life_support.as_ref().unwrap();
        if i > 50
            && ls.cold_load.display_queue.filled(&dbg.bus) == 0
            && dbg.cpu.state.pc.address == Address(0o0777551152)
            && ls.cold_load.has_prompt("FEP> ")
        {
            break;
        }
    }
}

// ============================================================================
// Objective 1: Deep Stepping & Stack Invariant (5,000 cycles)
// ============================================================================

#[test]
fn test_empirical_deep_stepping_5000_cycles_stack_invariance() {
    let mut dbg = setup_test_debugger();

    let loop_head = Address(0o0777551152);
    let mut loop_head_hits = 0;
    let mut sp_at_loop_head = Vec::new();

    for cycle in 1..=5000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
        assert!(!dbg.cpu.state.halted, "CPU halted unexpectedly at cycle {}: PC={}", cycle, dbg.cpu.state.pc.address);

        // Track SP, FP, LP whenever at loop header
        if dbg.cpu.state.pc.address == loop_head {
            loop_head_hits += 1;
            sp_at_loop_head.push((cycle, dbg.cpu.state.sp.as_u32(), dbg.cpu.state.fp.as_u32(), dbg.cpu.state.lp.as_u32()));
        }

        // Stack pointer should never blow up or drift uncontrollably
        let current_sp = dbg.cpu.state.sp.as_u32();
        assert!(
            current_sp >= 0o20000 && current_sp <= 0o20002,
            "SP out of bounded range at cycle {}: SP=0o{:o}",
            cycle,
            current_sp
        );
    }

    assert!(loop_head_hits > 100, "CPU must enter polling loop head many times (got {})", loop_head_hits);

    // Verify zero stack drift across all loop iterations
    for &(cycle, sp, fp, lp) in &sp_at_loop_head {
        assert_eq!(sp, 0o20000, "SP drifted at cycle {}: SP=0o{:o}, expected 0o20000", cycle, sp);
        assert_eq!(fp, 0o20000, "FP drifted at cycle {}: FP=0o{:o}, expected 0o20000", cycle, fp);
        assert_eq!(lp, 0o20000, "LP drifted at cycle {}: LP=0o{:o}, expected 0o20000", cycle, lp);
    }

    // FP and LP remain exactly 0o20000
    assert_eq!(dbg.cpu.state.fp, Address(0o20000));
    assert_eq!(dbg.cpu.state.lp, Address(0o20000));

    // Step until the current polling loop iteration completes and reaches loop_head again
    while dbg.cpu.state.pc.address != loop_head {
        dbg.step_instruction().unwrap();
    }
    assert_eq!(dbg.cpu.state.sp, Address(0o20000), "SP at loop head must be 0o20000");
    assert_eq!(dbg.cpu.state.fp, Address(0o20000));
    assert_eq!(dbg.cpu.state.lp, Address(0o20000));

    assert!(dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> "));
    assert!(!dbg.cpu.state.halted);
}

// ============================================================================
// Objective 2: Graceful Subroutine Fallback Resilience (Unmapped / Direct Jump)
// ============================================================================

#[test]
fn test_empirical_graceful_fallback_unmapped_direct_jump() {
    let offsets_to_test = [0, 2, 10, 50, 100, 150, 198];

    for &offset in &offsets_to_test {
        let mut dbg = setup_test_debugger();

        let (words, _) = generate_coprocessor_bootloader_with_fallback();
        let unmapped_addr = COPROCESSOR_BOOT_ENTRY + words.len() as u32 + offset;

        // Dirty the stack registers prior to unmapped call
        dbg.cpu.state.sp = Address(0o000045670);
        dbg.cpu.state.fp = Address(0o000045600);
        dbg.cpu.state.lp = Address(0o000045620);
        dbg.cpu.state.pc = Pc::new(Address(unmapped_addr), Phase::Even);

        let mut fallback_warning_seen = false;
        let mut prompt_seen_after_warning = false;

        for _ in 0..15000 {
            let step_res = dbg.step_instruction();
            assert!(step_res.is_ok());
            assert!(!dbg.cpu.state.halted, "CPU must not halt during fallback execution");

            let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
            if screen.contains("[FEP Warning: Unsupported command or kernel subroutine]") {
                fallback_warning_seen = true;
                if screen.contains("FEP>") {
                    prompt_seen_after_warning = true;
                    break;
                }
            }
        }

        assert!(
            fallback_warning_seen,
            "Fallback warning must be emitted for unmapped offset {}",
            offset
        );
        assert!(
            prompt_seen_after_warning,
            "FEP> prompt must return after fallback for unmapped offset {}",
            offset
        );

        // Verify stack registers reset to 0o000100000
        assert_eq!(
            dbg.cpu.state.sp,
            Address(0o000100000),
            "SP must be reset to 0o000100000 at offset {}",
            offset
        );
        assert_eq!(
            dbg.cpu.state.fp,
            Address(0o000100000),
            "FP must be reset to 0o000100000 at offset {}",
            offset
        );
        assert_eq!(
            dbg.cpu.state.lp,
            Address(0o000100000),
            "LP must be reset to 0o000100000 at offset {}",
            offset
        );

        assert!(!dbg.cpu.state.halted, "CPU must remain running after fallback");
    }
}

// ============================================================================
// Objective 2 & 3: Unsupported Subroutine Commands in Command Loop
// ============================================================================

#[test]
fn test_empirical_graceful_fallback_unsupported_resident_commands() {
    let commands_to_test = ["Boot", "Reset", "Scan", "Set", "Shutdown", "Start"];

    for cmd in commands_to_test {
        let mut dbg = setup_test_debugger();

        execute_command_and_wait(&mut dbg, cmd, 20000);

        let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
        assert!(
            screen.contains("[FEP Warning: Unsupported command or kernel subroutine]"),
            "Command '{}' must trigger fallback warning",
            cmd
        );
        assert!(
            screen.contains("FEP>"),
            "Command '{}' must restore prompt FEP>",
            cmd
        );

        // Verify stack reset to 0o000100000
        assert_eq!(
            dbg.cpu.state.sp,
            Address(0o000100000),
            "Command '{}' must reset SP to 0o000100000",
            cmd
        );
        assert_eq!(
            dbg.cpu.state.fp,
            Address(0o000100000),
            "Command '{}' must reset FP to 0o000100000",
            cmd
        );
        assert_eq!(
            dbg.cpu.state.lp,
            Address(0o000100000),
            "Command '{}' must reset LP to 0o000100000",
            cmd
        );
        assert!(!dbg.cpu.state.halted, "Command '{}' must leave CPU running", cmd);

        // Now verify recovery: can we immediately run "Show Status" on the same session?
        execute_command_and_wait(&mut dbg, "Show Status", 20000);

        let screen_after = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
        assert!(
            screen_after.contains("Machine Status: Running (Coprocessor Mode)"),
            "Show Status must execute successfully after fallback from '{}'",
            cmd
        );
        assert!(
            screen_after.contains("Processor: Symbolics Ivory"),
            "Show Status must show processor info after fallback from '{}'",
            cmd
        );
        assert!(!dbg.cpu.state.halted);
    }
}

// ============================================================================
// Objective 2 Stress: Multiple Consecutive Fallbacks and Recovery
// ============================================================================

#[test]
fn test_empirical_multiple_consecutive_fallbacks_and_recovery() {
    let mut dbg = setup_test_debugger();

    let sequence = [
        ("Boot", true),
        ("Reset", true),
        ("Scan", true),
        ("Show Status", false),
        ("Set", true),
        ("Help", false),
        ("Start", true),
        ("Show Status", false),
    ];

    for (cmd, is_fallback) in sequence {
        let max_steps = if cmd == "Help" { 60000 } else { 35000 };
        execute_command_and_wait(&mut dbg, cmd, max_steps);

        let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
        if is_fallback {
            assert!(
                screen.contains("[FEP Warning: Unsupported command or kernel subroutine]"),
                "Command '{}' must emit fallback warning. Screen was:\n{}",
                cmd,
                screen
            );
            assert_eq!(dbg.cpu.state.sp, Address(0o000100000));
            assert_eq!(dbg.cpu.state.fp, Address(0o000100000));
            assert_eq!(dbg.cpu.state.lp, Address(0o000100000));
        } else if cmd == "Show Status" {
            assert!(screen.contains("Machine Status: Running"));
        } else if cmd == "Help" {
            assert!(screen.contains("Resident FEP Commands:"));
        }

        assert!(!dbg.cpu.state.halted, "CPU must not halt after command '{}'", cmd);
        assert!(dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> "));
    }

    // After all commands and fallbacks, verify zero stack leak:
    // When in polling loop, SP must be stable at 0o000100000
    let loop_head = Address(0o0777551152);
    let mut sp_samples = Vec::new();
    for _ in 0..1000 {
        dbg.step_instruction().unwrap();
        if dbg.cpu.state.pc.address == loop_head {
            sp_samples.push(dbg.cpu.state.sp.as_u32());
        }
    }
    assert!(!sp_samples.is_empty());
    for &sp in &sp_samples {
        assert_eq!(sp, 0o000100000, "SP drifted during post-fallback polling: 0o{:o}", sp);
    }
}

// ============================================================================
// Objective 2 Deep: Fullword Call into Unmapped Kernel Space
// ============================================================================

#[test]
fn test_empirical_fullword_call_into_unmapped_kernel_space() {
    let mut dbg = setup_test_debugger();

    let (words, _) = generate_coprocessor_bootloader_with_fallback();
    let unmapped_callee = COPROCESSOR_BOOT_ENTRY + words.len() as u32 + 20;

    // Simulate CallCompiledEven with cdr=Jump directly into unmapped space
    let call_word = Word::new(CdrCode::Jump, DataType::CallCompiledEven, unmapped_callee);
    let caller_addr = Address(0o000025000);
    dbg.bus.write_word_ram(caller_addr, call_word);

    // Set PC to call instruction
    dbg.cpu.state.pc = Pc::new(caller_addr, Phase::Even);
    dbg.cpu.state.sp = Address(0o000025100);
    dbg.cpu.state.fp = Address(0o000025050);
    dbg.cpu.state.lp = Address(0o000025070);

    // Execute call
    let step_res = dbg.step_instruction();
    assert!(step_res.is_ok());

    // CPU should have branched to unmapped_callee
    assert_eq!(dbg.cpu.state.pc.address, Address(unmapped_callee));

    // Now step through unmapped trampoline and fallback
    let mut recovered = false;
    for _ in 0..15000 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok());
        assert!(!dbg.cpu.state.halted);

        let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
        if screen.contains("[FEP Warning: Unsupported command or kernel subroutine]") && screen.contains("FEP>") {
            recovered = true;
            break;
        }
    }

    assert!(recovered, "Fullword call into unmapped kernel space must recover gracefully via fallback");
    assert_eq!(dbg.cpu.state.sp, Address(0o000100000));
    assert_eq!(dbg.cpu.state.fp, Address(0o000100000));
    assert_eq!(dbg.cpu.state.lp, Address(0o000100000));
    assert!(!dbg.cpu.state.halted);
}

// ============================================================================
// Adversarial Vulnerability Mining
// ============================================================================

/// Vulnerability 1: In `macivory.rs` lines 617-622, `char < 0o177` is checked
/// to classify characters as printable. ASCII Backspace `\b` (`0o010` = 8) is `< 0o177`,
/// so it erroneously falls through to `HandlePrintable`, storing byte 8 into `SCRATCH_LINE_BUF`
/// and incrementing `SCRATCH_LINE_LEN` instead of triggering `HandleRubout`.
#[test]
fn test_adversarial_ascii_backspace_0o010_misclassified_as_printable() {
    let mut dbg = setup_test_debugger();

    // Verify initial line length is 0
    assert_eq!(dbg.bus.read_word(Address(0o000010002)).data(), 0);

    // Send ASCII Backspace (0o010 = 8)
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 0o010));

    // Step 100 cycles to consume keystroke
    for _ in 0..100 {
        dbg.step_instruction().unwrap();
    }

    // Fixed: line_len remains 0!
    let line_len = dbg.bus.read_word(Address(0o000010002)).data();
    assert_eq!(
        line_len, 0,
        "Remediation verified: 0o010 was correctly routed to HandleRubout (line_len=0)"
    );
}

/// Verification: In `macivory.rs`, the unmapped trampoline populates
/// unmapped space with single-word fullword CallCompiledEven jumps to `fallback_addr`.
/// Jumping to an odd offset (or even offset) safely branches directly to `fallback_addr`.
#[test]
fn test_adversarial_unmapped_odd_offset_trampoline_hazard() {
    let mut dbg = setup_test_debugger();

    let (words, fallback_addr) = generate_coprocessor_bootloader_with_fallback();
    // Offset 1 is an odd word offset
    let unmapped_odd = COPROCESSOR_BOOT_ENTRY + words.len() as u32 + 1;

    // Set TOS to 0
    dbg.cpu.push_stack(&mut dbg.bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    dbg.cpu.state.pc = Pc::new(Address(unmapped_odd), Phase::Even);

    // Execute step
    let step_res = dbg.step_instruction();
    assert!(step_res.is_ok());

    // Single-word CallCompiledEven with CdrCode::Jump branches safely to fallback_addr
    assert_eq!(
        dbg.cpu.state.pc.address,
        Address(fallback_addr),
        "Remediation verified: Jumping to odd offset unmapped address safely branched to fallback_addr"
    );
}


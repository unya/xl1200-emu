//! Milestone 2.5 Challenger Adversarial Verification Suite
//!
//! Author: Challenger Agent (critic, specialist)
//! Target: Symbolics Ivory CPU Coprocessor Mode (MacIvory / UX1200)
//!
//! Empirical Stress Challenges:
//! 1. Rapid Multi-Command Bursts (injecting sequential commands without delays).
//! 2. Hardware Queue Overflow Stress (> 32 characters, exceeding 32-word circular FIFO).
//! 3. Rubout & Line Editing Boundary Stress:
//!    - ASCII BS (`0o010`) misclassified as printable character (Fast printable check bug).
//!    - Multi-character rubout sequence corrupting line buffer (Operand order inversion in `SUB`).
//! 4. Unrecognized & Malformed Commands:
//!    - Special characters (`@#$%^&*`).
//!    - Empty commands (`\r` only).
//!    - Spaces only (`"     "`).
//!    - Fallback commands (`Boot`, `Mount`, `Reset`).
//! 5. Stack Balance & Continuity Under Sequential Commands.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::SCRATCH_LINE_LEN;

pub const LOOP_ENTRY: Address = Address(0o0777551152);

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

fn setup_fep_debugger() -> Debugger {
    let root = get_workspace_root();
    let prom_path = root.join("docs/reference/macivory/fep/Device-PROM");
    let rom = if prom_path.exists() {
        RomImage::from_dump_file(&prom_path).unwrap_or_else(|_| RomImage::empty())
    } else {
        RomImage::empty()
    };

    let kernel_path = root.join("docs/reference/macivory/fep/IFEP-Kernel");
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
    dbg.cpu.reset_with_bus(&dbg.bus);

    // Step until initial FEP> prompt is visible on terminal
    let mut prompt_reached = false;
    for _ in 0..500 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Initial boot step failed: {:?}", step_res.err());
        if dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ") {
            prompt_reached = true;
            break;
        }
    }
    assert!(prompt_reached, "Initial FEP> prompt must be reached");
    assert!(!dbg.cpu.state.halted, "CPU must not halt during initial boot");
    dbg
}

/// Helper: Step CPU until keyboard queue and pending keys are completely consumed.
fn step_until_keyboard_drained(dbg: &mut Debugger, max_cycles: usize) -> bool {
    for _ in 0..max_cycles {
        if dbg.step_instruction().is_err() || dbg.cpu.state.halted {
            return false;
        }
        let ls = dbg.life_support.as_ref().unwrap();
        if ls.cold_load.pending_keys.is_empty()
            && ls.cold_load.keyboard_queue.filled(&dbg.bus) == 0
        {
            return true;
        }
    }
    false
}

/// Helper: Step CPU until guest command execution finishes and returns to LOOP_ENTRY with display drained.
fn step_until_command_settled(dbg: &mut Debugger, max_cycles: usize) -> bool {
    for _ in 0..max_cycles {
        if dbg.step_instruction().is_err() || dbg.cpu.state.halted {
            return false;
        }
        let ls = dbg.life_support.as_ref().unwrap();
        if ls.cold_load.display_queue.filled(&dbg.bus) == 0
            && ls.cold_load.keyboard_queue.filled(&dbg.bus) == 0
            && ls.cold_load.pending_keys.is_empty()
            && dbg.cpu.state.pc.address == LOOP_ENTRY
        {
            return true;
        }
    }
    false
}

// ============================================================================
// 1. Rapid Multi-Command Bursts
// ============================================================================

#[test]
fn test_challenger_rapid_multicommand_burst_all_at_once() {
    let mut dbg = setup_fep_debugger();

    let commands = [
        "Show Status",
        "Help",
        "Hello",
        "Version",
        "UnknownCmd",
    ];

    // Inject all 5 commands rapidly into pending_keys without stepping
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for cmd in &commands {
        for ch in cmd.chars() {
            ls_mut.cold_load.inject_keystroke(ch);
        }
        ls_mut.cold_load.inject_keystroke('\r');
    }

    // Step until all keystrokes are consumed through the hardware FIFO
    let consumed = step_until_keyboard_drained(&mut dbg, 15000);
    assert!(
        consumed,
        "All commands injected at once must be consumed without queue deadlock"
    );

    step_until_command_settled(&mut dbg, 20000);

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();

    assert!(!dbg.cpu.state.halted, "CPU must not halt during multi-command burst");
    assert!(screen.contains("FEP>"), "Final FEP> prompt must be present");

    for cmd in &commands {
        assert!(
            screen.contains(cmd),
            "Terminal must contain echoed command '{}' from burst",
            cmd
        );
    }
}

#[test]
fn test_challenger_rapid_multicommand_interleaved_no_wait() {
    let mut dbg = setup_fep_debugger();

    let commands = [
        "Show Status",
        "Help",
        "Hello",
        "Version",
        "UnknownCmd",
    ];

    for cmd in &commands {
        let ls_mut = dbg.life_support.as_mut().unwrap();
        for ch in cmd.chars() {
            ls_mut.cold_load.inject_keystroke(ch);
        }
        ls_mut.cold_load.inject_keystroke('\r');

        // Step 100 cycles to begin processing without waiting for output to complete
        for _ in 0..100 {
            dbg.step_instruction().unwrap();
        }
    }

    let consumed = step_until_keyboard_drained(&mut dbg, 15000);
    assert!(consumed, "All interleaved commands must be consumed");

    step_until_command_settled(&mut dbg, 25000);

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(!dbg.cpu.state.halted);
    assert!(screen.contains("FEP>"));

    for cmd in &commands {
        assert!(
            screen.contains(cmd),
            "Terminal must contain command '{}'",
            cmd
        );
    }
}

// ============================================================================
// 2. Hardware Queue Overflow Stress
// ============================================================================

#[test]
fn test_challenger_hardware_queue_overflow_75_chars() {
    let mut dbg = setup_fep_debugger();

    let long_cmd = "Show Configuration /Detailed /Verbose /Memory /Disks /Network /Devices /All";
    assert_eq!(long_cmd.len(), 75);

    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in long_cmd.chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    let initial_filled = dbg.life_support.as_ref().unwrap().cold_load.keyboard_queue.filled(&dbg.bus);
    assert!(initial_filled <= 32);

    let drained = step_until_keyboard_drained(&mut dbg, 6000);
    assert!(
        drained,
        "76 characters exceeding circular queue size must be drained without loss"
    );

    step_until_command_settled(&mut dbg, 10000);

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(!dbg.cpu.state.halted);
    assert!(
        screen.contains(long_cmd),
        "Full 75-character long command must be echoed verbatim on terminal"
    );
    assert!(screen.contains("FEP>"));
}

#[test]
fn test_challenger_hardware_queue_overflow_128_chars() {
    let mut dbg = setup_fep_debugger();

    let massive_cmd = "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_Alpha_Beta_Gamma_Delta_Epsilon_Zeta_Eta_Theta_Iota_Kappa_Lambda01";
    assert_eq!(massive_cmd.len(), 128);

    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in massive_cmd.chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    let drained = step_until_keyboard_drained(&mut dbg, 10000);
    assert!(drained, "129 characters must be drained without loss or deadlock");

    step_until_command_settled(&mut dbg, 20000);

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(!dbg.cpu.state.halted);
    // Because TERM_COLS = 80, the 128-character command wraps across rows:
    // Verify first chunk (75 chars after 'FEP> ') and second chunk are present on terminal
    assert!(
        screen.contains(&massive_cmd[..50]),
        "First chunk of 128-character command must appear on terminal"
    );
    assert!(
        screen.contains(&massive_cmd[80..]),
        "Second chunk of 128-character command must appear on terminal"
    );
    assert!(
        screen.contains("Error: Unknown command '"),
        "Must produce error diagnostic for unrecognized massive command"
    );
    assert!(screen.contains("FEP>"));
}

// ============================================================================
// 3. Rubout & Line Editing Boundary Stress
// ============================================================================

#[test]
fn test_challenger_rubout_on_empty_buffer_symbolics_backspace_0o210() {
    let mut dbg = setup_fep_debugger();

    assert_eq!(
        dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data(),
        0,
        "Initial line length must be 0"
    );

    // Inject 5 consecutive Symbolics rubout keystrokes (0o210) on empty line buffer
    for _ in 0..5 {
        assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 0o210));
        for _ in 0..100 {
            dbg.step_instruction().unwrap();
        }
    }

    // Verify bell was triggered
    assert!(
        dbg.life_support.as_ref().unwrap().cold_load.terminal.bell_active,
        "Bell must be active after rubout on empty buffer"
    );

    // Line length must not underflow
    assert_eq!(
        dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data(),
        0,
        "SCRATCH_LINE_LEN must remain 0 and never underflow"
    );
    assert!(!dbg.cpu.state.halted, "CPU must not crash on underflow");

    // Terminal cursor must remain at prompt boundary
    let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
    assert_eq!(term.cursor_x, 5, "Cursor X must stay at column 5 (after 'FEP> ')");
}

#[test]
fn test_challenger_rubout_on_empty_buffer_ascii_bs_0o010_bug() {
    let mut dbg = setup_fep_debugger();

    assert_eq!(dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data(), 0);

    // Inject ASCII Backspace (code 0o010 / 8) on empty buffer
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 0o010));
    for _ in 0..100 {
        dbg.step_instruction().unwrap();
    }

    // BUG CHECK: In macivory.rs: `LESSP Immediate 0o177` misclassifies 0o010 as printable ASCII!
    // SCRATCH_LINE_LEN should be 0, but if bug is present, it increments to 1!
    let len = dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data();
    assert_eq!(
        len, 0,
        "CRITICAL BUG: ASCII Backspace (0o010) was misclassified as printable character by LESSP 0o177 and incremented SCRATCH_LINE_LEN to 1!"
    );
}

#[test]
fn test_challenger_rubout_multichar_erase_sub_operand_inversion_bug() {
    let mut dbg = setup_fep_debugger();

    // Type 3 characters: "abc"
    for ch in ['a', 'b', 'c'] {
        dbg.life_support.as_mut().unwrap().cold_load.inject_keystroke(ch);
    }
    for _ in 0..200 {
        dbg.step_instruction().unwrap();
    }
    assert_eq!(dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data(), 3);

    // Send 1 rubout (0o210)
    dbg.life_support.as_mut().unwrap().cold_load.inject_keystroke('\x08');
    for _ in 0..100 {
        dbg.step_instruction().unwrap();
    }

    // Expected line_len: 3 - 1 = 2.
    // BUG CHECK: In cpu.rs: op::SUB computes `arg1 - arg2 = (TOS) - (second item) = 1 - 3 = -2 = 4294967294`!
    let len_after_1_rubout = dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data();
    assert_eq!(
        len_after_1_rubout, 2,
        "CRITICAL BUG: Rubout computed 1 - line_len instead of line_len - 1! line_len is 0x{:08X} ({}) instead of 2!",
        len_after_1_rubout, len_after_1_rubout
    );
}

#[test]
fn test_challenger_rubout_complete_erase_and_new_command() {
    let mut dbg = setup_fep_debugger();

    // 1. Type erroneous string "WrongCmd" (8 chars)
    let bogus = "WrongCmd";
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in bogus.chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }

    // 2. Erase it completely: send 8 rubouts
    for _ in 0..bogus.len() {
        ls_mut.cold_load.inject_keystroke('\x08'); // 0o210
    }

    // 3. Send 2 extra rubouts on the now-empty buffer
    for _ in 0..2 {
        ls_mut.cold_load.inject_keystroke('\x7f'); // 0o177
    }

    // 4. Now type genuine command "Show Status\r"
    for ch in "Show Status".chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    let drained = step_until_keyboard_drained(&mut dbg, 10000);
    assert!(drained);

    step_until_command_settled(&mut dbg, 20000);

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(!dbg.cpu.state.halted);

    // The genuine command Show Status must execute
    assert!(
        screen.contains("Machine Status: Running"),
        "Show Status must execute after complete erase of prior input"
    );
    assert!(screen.contains("Processor: Symbolics Ivory"));
}

#[test]
fn test_challenger_rubout_during_output_streaming_bug() {
    let mut dbg = setup_fep_debugger();

    // 1. Send Help command (which emits 928 chars)
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in "Help".chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    // Step 200 cycles so CPU is inside EmitAndFinish streaming Help output
    for _ in 0..200 {
        dbg.step_instruction().unwrap();
    }

    // While output is actively streaming, inject 'x', Rubout (0o210), 'y', '\r'
    let ls_mut = dbg.life_support.as_mut().unwrap();
    ls_mut.cold_load.inject_keystroke('x');
    ls_mut.cold_load.inject_keystroke('\x08'); // rubout to erase 'x'
    ls_mut.cold_load.inject_keystroke('y');
    ls_mut.cold_load.inject_keystroke('\r');

    assert!(step_until_keyboard_drained(&mut dbg, 15000));
    assert!(step_until_command_settled(&mut dbg, 60000));

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(
        screen.contains("Error: Unknown command 'y'"),
        "BUG: Rubout during output streaming was not handled by EmitAndFinish; command was corrupted!"
    );
}

// ============================================================================
// 4. Unrecognized & Malformed Commands
// ============================================================================

#[test]
fn test_challenger_malformed_command_special_characters() {
    let mut dbg = setup_fep_debugger();

    let malformed = "@#$%^&*";
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in malformed.chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    assert!(step_until_keyboard_drained(&mut dbg, 3000));
    assert!(step_until_command_settled(&mut dbg, 10000));

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(
        screen.contains("Error: Unknown command '@#$%^&*'. Type 'help' for commands."),
        "Must output clean diagnostic for special characters"
    );
    assert!(screen.contains("FEP>"));
    assert!(!dbg.cpu.state.halted);
}

#[test]
fn test_challenger_empty_command_newline_only() {
    let mut dbg = setup_fep_debugger();

    let ls_mut = dbg.life_support.as_mut().unwrap();
    ls_mut.cold_load.inject_keystroke('\r');

    assert!(step_until_keyboard_drained(&mut dbg, 1000));
    assert!(step_until_command_settled(&mut dbg, 5000));

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(!dbg.cpu.state.halted);
    assert!(
        !screen.contains("Error: Unknown command"),
        "Empty command must not produce error diagnostic"
    );
    assert!(screen.matches("FEP>").count() >= 2);
}

#[test]
fn test_challenger_spaces_only_command() {
    let mut dbg = setup_fep_debugger();

    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in "     ".chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    assert!(step_until_keyboard_drained(&mut dbg, 2000));
    assert!(step_until_command_settled(&mut dbg, 8000));

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(!dbg.cpu.state.halted);
    assert!(
        screen.contains("Error: Unknown command '     '. Type 'help' for commands."),
        "Spaces-only command should be treated cleanly as unknown command"
    );
    assert!(screen.contains("FEP>"));
}

#[test]
fn test_challenger_graceful_fallback_resident_commands() {
    let mut dbg = setup_fep_debugger();

    let fallback_cmds = ["Boot", "Mount disk0", "Reset FEP"];

    for cmd in &fallback_cmds {
        let ls_mut = dbg.life_support.as_mut().unwrap();
        for ch in cmd.chars() {
            ls_mut.cold_load.inject_keystroke(ch);
        }
        ls_mut.cold_load.inject_keystroke('\r');

        assert!(step_until_keyboard_drained(&mut dbg, 3000));
        assert!(step_until_command_settled(&mut dbg, 10000));

        let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
        assert!(
            screen.contains("[FEP Warning: Unsupported command or kernel subroutine]"),
            "Command '{}' must trigger graceful fallback warning",
            cmd
        );
        assert!(!dbg.cpu.state.halted, "CPU must remain running");
        assert_eq!(
            dbg.cpu.state.sp,
            Address(0o000100000),
            "SP must be reset to 0o000100000"
        );
    }
}

// ============================================================================
// 5. Stack Balance Invariant Across Multiple Sequential Commands
// ============================================================================

#[test]
fn test_challenger_stack_stability_across_mixed_commands() {
    let mut dbg = setup_fep_debugger();

    let script = [
        "Show Status",
        "Help",
        "xyzzy",
        "Hello",
    ];

    for cmd in &script {
        let ls_mut = dbg.life_support.as_mut().unwrap();
        for ch in cmd.chars() {
            ls_mut.cold_load.inject_keystroke(ch);
        }
        ls_mut.cold_load.inject_keystroke('\r');

        assert!(step_until_keyboard_drained(&mut dbg, 3000));
        assert!(
            step_until_command_settled(&mut dbg, 60000),
            "Command '{}' must settle within cycle budget",
            cmd
        );

        assert!(!dbg.cpu.state.halted);
        assert_eq!(dbg.cpu.state.sp, Address(0o20000), "SP drifted after '{}'", cmd);
        assert_eq!(dbg.cpu.state.fp, Address(0o20000), "FP drifted after '{}'", cmd);
        assert_eq!(dbg.cpu.state.lp, Address(0o20000), "LP drifted after '{}'", cmd);
    }
}

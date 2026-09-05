//! Remediation Round 2 Challenger 2 Adversarial Verification Suite
//!
//! Author: Challenger 2 (teamwork_preview_challenger_rem2_2)
//! Roles: critic, specialist
//!
//! Empirical Stress Challenges:
//! 1. Deep Stepping & Stack Balance Invariant (1,000 to 5,000 cycles in Coprocessor Mode).
//! 2. Rapid Keystroke Injection Burst (multi-command sequence).
//! 3. Long Keystroke Injection Stress (exceeding hardware queue size 32).
//! 4. Terminal Text Rendering Verification from Guest DrawChar words.
//! 5. Cold Load Console Screen Grid & Cursor Position Invariants.
//! 6. Coprocessor Reset Handshake and Status Register Alignment.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::{
    slot, FepCommStatus, FEPStatus, GuestStatus, ResetRequest,
};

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

fn setup_macivory_debugger() -> Debugger {
    let root = get_workspace_root();
    let prom_path = root.join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = root.join("docs/reference/macivory/fep/IFEP-Kernel");

    let rom = if prom_path.exists() {
        RomImage::from_dump_file(&prom_path).unwrap_or_else(|_| RomImage::empty())
    } else {
        RomImage::empty()
    };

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
    dbg
}

// ============================================================================
// 1. Deep Stepping & Stack Balance Invariant (1,000 to 5,000 Cycles)
// ============================================================================

#[test]
fn test_challenger2_deep_stepping_stack_balance_and_stability_5000_cycles() {
    let mut dbg = setup_macivory_debugger();

    // Verify reset vector points to authentic coprocessor entry point 0o777550473
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777550473));

    let mut prompt_detected_cycle = 0;
    let mut sp_samples_in_loop = Vec::new();

    // Loop header instruction is at 0o0777551152
    let loop_head = Address(0o0777551152);

    for cycle in 1..=5000 {
        let step_res = dbg.step_instruction();
        assert!(
            step_res.is_ok(),
            "Execution failed at cycle {}: {:?}",
            cycle,
            step_res.err()
        );
        assert!(
            !dbg.cpu.state.halted,
            "CPU halted at cycle {}: PC={}",
            cycle,
            dbg.cpu.state.pc.address
        );

        // Detect prompt
        if prompt_detected_cycle == 0
            && dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ")
        {
            prompt_detected_cycle = cycle;
        }

        // Whenever PC reaches loop_head, record SP
        if dbg.cpu.state.pc.address == loop_head {
            sp_samples_in_loop.push((cycle, dbg.cpu.state.sp.as_u32()));
        }
    }

    assert!(
        prompt_detected_cycle > 0,
        "FEP> prompt must be detected during 5000 cycles"
    );
    assert!(
        !sp_samples_in_loop.is_empty(),
        "Guest execution must enter the interactive polling loop"
    );

    // Verify that SP is invariant across all loop iterations (zero stack leak)
    for &(cycle, sp) in &sp_samples_in_loop {
        assert_eq!(
            sp, 0o20000,
            "Stack pointer drifted at cycle {}: SP=0o{:o}, expected 0o20000",
            cycle, sp
        );
    }

    // Verify FP and LP remain stable
    assert_eq!(dbg.cpu.state.fp, Address(0o20000));
    assert_eq!(dbg.cpu.state.lp, Address(0o20000));
}

// ============================================================================
// 2. Keystroke Injection Stress - Rapid Multi-Command Sequence
// ============================================================================

#[test]
fn test_challenger2_rapid_multicommand_burst_and_drain() {
    let mut dbg = setup_macivory_debugger();

    // 1. Step until prompt is reached
    let mut prompt_reached = false;
    for _ in 0..400 {
        dbg.step_instruction().unwrap();
        if dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ") {
            prompt_reached = true;
            break;
        }
    }
    assert!(prompt_reached);

    let commands = ["Show Status", "Help", "Show Memory", "Version"];

    for cmd in commands {
        // Inject command via cold_load
        let ls_mut = dbg.life_support.as_mut().unwrap();
        assert!(ls_mut.cold_load.send_command(&mut dbg.bus, cmd));

        // Step until the command is fully consumed by the guest CPU
        let mut consumed = false;
        for _ in 0..1500 {
            dbg.step_instruction().unwrap();
            let ls = dbg.life_support.as_ref().unwrap();
            if ls.cold_load.pending_keys.is_empty()
                && ls.cold_load.keyboard_queue.filled(&dbg.bus) == 0
            {
                consumed = true;
                break;
            }
        }
        assert!(
            consumed,
            "Guest CPU failed to consume command '{}' within step budget",
            cmd
        );

        // Verify echoed command is visible on terminal
        let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
        assert!(
            term.screen_text().contains(cmd),
            "Terminal must contain echoed command '{}'",
            cmd
        );
    }
}

// ============================================================================
// 3. Long Keystroke Injection Stress (Exceeding Queue Size 32)
// ============================================================================

#[test]
fn test_challenger2_long_keystroke_exceeding_hardware_queue_size_32() {
    let mut dbg = setup_macivory_debugger();

    // Step until prompt
    for _ in 0..400 {
        dbg.step_instruction().unwrap();
        if dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ") {
            break;
        }
    }

    // Construct a long command (70 characters)
    let long_cmd = "Show Configuration /Detailed /Verbose /Memory /Disks /Network /Devices";
    assert!(long_cmd.len() > 32);

    let ls_mut = dbg.life_support.as_mut().unwrap();
    // Inject all characters into pending_keys
    for ch in long_cmd.chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    // Step until all characters are fed through hardware queue and consumed by guest CPU
    let mut fully_consumed = false;
    for _ in 0..4000 {
        dbg.step_instruction().unwrap();
        let ls = dbg.life_support.as_ref().unwrap();
        if ls.cold_load.pending_keys.is_empty()
            && ls.cold_load.keyboard_queue.filled(&dbg.bus) == 0
        {
            fully_consumed = true;
            break;
        }
    }

    assert!(
        fully_consumed,
        "All 71 characters (long command + CR) must be consumed without deadlock"
    );

    // Verify full string is echoed into terminal
    let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
    assert!(
        term.screen_text().contains(long_cmd),
        "Terminal must contain the full 70-character long command"
    );
}

// ============================================================================
// 4. Terminal Text Rendering from Guest DrawChar Words
// ============================================================================

#[test]
fn test_challenger2_terminal_text_rendering_grid_and_cursor_accuracy() {
    let mut dbg = setup_macivory_debugger();

    // Step 350 cycles to allow full banner (294 cycles + handshake) to finish rendering
    for _ in 0..350 {
        dbg.step_instruction().unwrap();
    }
    assert!(dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> "));

    let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;

    // Line 0: "Symbolics Ivory Coprocessor FEP Release 3.3"
    let line0: String = term.grid[0].iter().map(|c| c.ch).collect::<String>().trim_end().to_string();
    assert_eq!(
        line0,
        "Symbolics Ivory Coprocessor FEP Release 3.3",
        "Line 0 mismatch"
    );

    // Line 1: starts with "FEP> "
    let line1_prefix: String = term.grid[1][0..5].iter().map(|c| c.ch).collect();
    assert_eq!(line1_prefix, "FEP> ", "Line 1 prefix must be 'FEP> '");

    // Check cursor position
    assert_eq!(term.cursor_x, 5, "Cursor should be at col 5 after 'FEP> '");
    assert_eq!(term.cursor_y, 1, "Cursor should be at row 1");

    // Inject "ABC"
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in "ABC".chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }

    // Step until all keys are consumed and echoed to terminal
    for _ in 0..300 {
        dbg.step_instruction().unwrap();
        let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
        let line1: String = term.grid[1].iter().map(|c| c.ch).collect::<String>().trim_end().to_string();
        if line1 == "FEP> ABC" {
            break;
        }
    }

    let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
    let line1_after: String = term.grid[1].iter().map(|c| c.ch).collect::<String>().trim_end().to_string();
    assert_eq!(line1_after, "FEP> ABC");
    assert_eq!(term.cursor_x, 8);
    assert_eq!(term.cursor_y, 1);
}

// ============================================================================
// 5. Coprocessor Reset Handshake and Status Register Alignment
// ============================================================================

#[test]
fn test_challenger2_coprocessor_handshake_and_status_alignment() {
    let mut dbg = setup_macivory_debugger();

    let ca = Address(0o001011000);

    // Initial state before bootloader runs:
    // GUEST_STATUS is Initializing (1)
    let initial_guest_status = dbg.bus.read_word(ca + slot::GUEST_STATUS).data();
    assert_eq!(initial_guest_status, GuestStatus::Initializing as u32);

    // Step 20 instructions to let bootloader execute its initial handshake
    for _ in 0..20 {
        dbg.step_instruction().unwrap();
    }

    // Verify slot 32 (RESET_REQUEST) is 0 (NoReset)
    let reset_req = dbg.bus.read_word(ca + slot::RESET_REQUEST).data();
    assert_eq!(reset_req, ResetRequest::NoReset as u32);

    // Verify slot 58 (GUEST_STATUS) is 5 (Running)
    let guest_status = dbg.bus.read_word(ca + slot::GUEST_STATUS).data();
    assert_eq!(guest_status, GuestStatus::Running as u32);

    // Verify slot 39 (FEP_STATUS) is 0 (Running)
    let fep_status_raw = dbg.bus.read_word(ca + slot::FEP_STATUS).data();
    let fep_comm = FepCommStatus::from_u32(fep_status_raw);
    assert_eq!(fep_comm.status, FEPStatus::Running);
}

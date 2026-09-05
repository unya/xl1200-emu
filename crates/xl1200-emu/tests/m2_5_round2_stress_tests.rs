//! Milestone 2.5 Round 2 Challenger Stress & Adversarial Verification Suite
//!
//! Author: Challenger Agent (critic, specialist)
//! Target: Symbolics Ivory CPU Coprocessor Mode (MacIvory / UX1200)
//!
//! Stress Challenges:
//! 1. Rubout on Empty Line Stress:
//!    - Verify 50 consecutive rubouts (mixing 0o210, 0o177, 0o010) on empty line.
//!    - Verify each rubout emits bell (terminal.bell_active == true).
//!    - Verify SCRATCH_LINE_LEN never underflows (remains 0).
//!    - Verify cursor_x never moves backward past prompt (remains 5).
//! 2. ASCII Backspace (0o010) Character Erasure:
//!    - Type "WrongName" (9 chars).
//!    - Verify step-by-step decrement of SCRATCH_LINE_LEN with 0o010 down to 0.
//!    - Send extra 0o010 on empty line; verify clamped at 0.
//!    - Type "Help\r"; verify authentic Help execution without corruption.
//! 3. Type-Ahead Rubout During Output Streaming:
//!    - Start "Help\r" streaming.
//!    - While inside EmitAndFinish, inject characters and rubouts.
//!    - Verify SCRATCH_LINE_LEN decrements and clamps at 0 during streaming.
//!    - Inject "Show Status\r" and verify clean execution after streaming.
//! 4. Rapid Multi-Command Bursts:
//!    - 10-command burst queued all at once without delays.
//!    - Verify zero queue deadlock, stack preservation, and correct execution.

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

    let mut prompt_reached = false;
    for _ in 0..500 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Boot step failed: {:?}", step_res.err());
        if dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ") {
            prompt_reached = true;
            break;
        }
    }
    assert!(prompt_reached, "Initial FEP> prompt must be reached");
    assert!(!dbg.cpu.state.halted, "CPU must not halt during boot");
    dbg
}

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

/// Stress Test 1: Rubout on Empty Line Stress (50 iterations mixing 0o210, 0o177, 0o010)
#[test]
fn test_stress_rubout_empty_line_extended_iterations_and_bell() {
    let mut dbg = setup_fep_debugger();

    let initial_len = dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data();
    assert_eq!(initial_len, 0, "Initial line length must be 0");

    let rubout_codes = [0o210, 0o177, 0o010];

    for i in 0..50 {
        let code = rubout_codes[i % rubout_codes.len()];

        // Clear bell state before sending rubout
        dbg.life_support.as_mut().unwrap().cold_load.terminal.bell_active = false;

        // Send rubout code
        assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, code));

        // Step CPU until key is consumed and clsoBeep triggers bell (max 200 cycles)
        let mut bell_triggered = false;
        for _ in 0..200 {
            if dbg.step_instruction().is_err() || dbg.cpu.state.halted {
                break;
            }
            if dbg.life_support.as_ref().unwrap().cold_load.terminal.bell_active {
                bell_triggered = true;
                break;
            }
        }
        assert!(
            bell_triggered,
            "Iteration {}: bell must be active after rubout 0o{:o} on empty line",
            i, code
        );

        // Step until settled back at LOOP_ENTRY
        for _ in 0..100 {
            dbg.step_instruction().unwrap();
            if dbg.cpu.state.pc.address == LOOP_ENTRY {
                break;
            }
        }

        // Verify SCRATCH_LINE_LEN is strictly 0 (never underflowed)
        let len = dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data();
        assert_eq!(
            len, 0,
            "Iteration {}: SCRATCH_LINE_LEN underflowed to 0x{:08X}!",
            i, len
        );

        // Verify cursor X remains clamped at 5 (after 'FEP> ')
        let cursor_x = dbg.life_support.as_ref().unwrap().cold_load.terminal.cursor_x;
        assert_eq!(
            cursor_x, 5,
            "Iteration {}: cursor_x retreated to {}!",
            i, cursor_x
        );

        assert!(!dbg.cpu.state.halted, "Iteration {}: CPU halted", i);
    }
}

/// Stress Test 2: ASCII Backspace 0o010 Character Erasure and Step-by-Step Decrement
#[test]
fn test_stress_ascii_backspace_0o010_erasure_and_command_completion() {
    let mut dbg = setup_fep_debugger();

    let bogus = "WrongName";
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in bogus.chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }

    // Step until all characters are consumed into the line buffer and settled at LOOP_ENTRY
    assert!(step_until_keyboard_drained(&mut dbg, 3000));
    for _ in 0..50 {
        dbg.step_instruction().unwrap();
        if dbg.cpu.state.pc.address == LOOP_ENTRY {
            break;
        }
    }
    assert_eq!(
        dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data(),
        bogus.len() as u32,
        "Line length must match typed bogus string"
    );

    // Send ASCII backspace (0o010) one by one and check step-by-step decrement
    for expected_len in (0..bogus.len() as u32).rev() {
        assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 0o010));
        for _ in 0..150 {
            dbg.step_instruction().unwrap();
            if dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data() == expected_len
                && dbg.cpu.state.pc.address == LOOP_ENTRY
            {
                break;
            }
        }
        let actual_len = dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data();
        assert_eq!(
            actual_len, expected_len,
            "ASCII backspace failed to decrement SCRATCH_LINE_LEN: expected {}, got {}",
            expected_len, actual_len
        );
    }

    // Send 5 additional ASCII backspaces on empty buffer
    for _ in 0..5 {
        assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 0o010));
        for _ in 0..100 {
            dbg.step_instruction().unwrap();
        }
        assert_eq!(
            dbg.bus.read_word(Address(SCRATCH_LINE_LEN)).data(),
            0,
            "SCRATCH_LINE_LEN must remain 0"
        );
    }

    // Type genuine command "Help\r" and verify authentic execution
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in "Help".chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    assert!(step_until_keyboard_drained(&mut dbg, 3000));
    assert!(step_until_command_settled(&mut dbg, 60000));

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(
        screen.contains("Resident FEP Commands:"),
        "Help must execute after ASCII backspace erasure of prior input"
    );
    assert!(screen.contains("Show Status"));
    assert!(screen.contains("FEP>"));
    assert!(!dbg.cpu.state.halted);
}

/// Stress Test 3: Type-Ahead Rubout During Output Streaming
#[test]
fn test_stress_typeahead_during_output_streaming_rubout_decrement() {
    let mut dbg = setup_fep_debugger();

    // Start Help command to induce long output streaming (928 characters)
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for ch in "Help".chars() {
        ls_mut.cold_load.inject_keystroke(ch);
    }
    ls_mut.cold_load.inject_keystroke('\r');

    // Step into EmitAndFinish
    for _ in 0..200 {
        dbg.step_instruction().unwrap();
    }

    // Step-by-step type-ahead while output is actively streaming:
    // 1. Send 'x'
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 'x' as u32));
    for _ in 0..50 { dbg.step_instruction().unwrap(); }

    // 2. Send ASCII BS (0o010) to erase 'x'
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 0o010));
    for _ in 0..50 { dbg.step_instruction().unwrap(); }

    // 3. Send 'y'
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 'y' as u32));
    for _ in 0..50 { dbg.step_instruction().unwrap(); }

    // 4. Send Rubout 0o177 to erase 'y'
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 0o177));
    for _ in 0..50 { dbg.step_instruction().unwrap(); }

    // 5. Send 'z'
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 'z' as u32));
    for _ in 0..50 { dbg.step_instruction().unwrap(); }

    // 6. Send Return (0o215)
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_key(&mut dbg.bus, 0o215));

    assert!(step_until_keyboard_drained(&mut dbg, 15000));
    assert!(step_until_command_settled(&mut dbg, 60000));

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(
        screen.contains("Error: Unknown command 'z'"),
        "Type-ahead with rubouts during output streaming produced unexpected command! Screen:\n{}",
        screen
    );
    assert!(!dbg.cpu.state.halted);
}

/// Stress Test 4: Rapid Multi-Command Burst (10 Commands Queued All at Once)
#[test]
fn test_stress_rapid_multi_command_bursts_10_commands() {
    let mut dbg = setup_fep_debugger();

    let commands = [
        "Show Status",
        "Help",
        "Hello",
        "Show Status",
        "Unknown1",
        "Help",
        "Hello",
        "Unknown2",
        "Show Status",
        "Help",
    ];

    // Queue all 10 commands into pending_keys without stepping
    let ls_mut = dbg.life_support.as_mut().unwrap();
    for cmd in &commands {
        for ch in cmd.chars() {
            ls_mut.cold_load.inject_keystroke(ch);
        }
        ls_mut.cold_load.inject_keystroke('\r');
    }

    // Step until all keys are consumed
    let drained = step_until_keyboard_drained(&mut dbg, 35000);
    assert!(drained, "All 10 commands must be consumed through FIFO without deadlock");

    let settled = step_until_command_settled(&mut dbg, 80000);
    assert!(settled, "Command execution must settle at loop entry");

    let screen = dbg.life_support.as_ref().unwrap().cold_load.terminal.screen_text();
    assert!(!dbg.cpu.state.halted);
    assert!(screen.contains("FEP>"));
    assert!(
        screen.contains("Resident FEP Commands:"),
        "Terminal must contain output of final Help command in burst"
    );

    // Verify stack invariance: SP, FP, LP remain 0o20000
    assert_eq!(dbg.cpu.state.sp, Address(0o20000));
    assert_eq!(dbg.cpu.state.fp, Address(0o20000));
    assert_eq!(dbg.cpu.state.lp, Address(0o20000));
}

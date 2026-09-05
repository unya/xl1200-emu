//! Signal and interrupt handling subsystem for xl1200-emu.
//!
//! Provides thread-safe, signal-aware interrupt controls for pausing or terminating
//! long-running or continuous emulation loops.

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;

/// Global atomic flag updated by the OS signal handler (SIGINT / Ctrl-C, SIGTERM).
static GLOBAL_INTERRUPT: AtomicBool = AtomicBool::new(false);

/// Thread-safe interrupt controller for halting CPU execution loops.
#[derive(Clone, Debug)]
pub struct InterruptHandle {
    local_flag: Arc<AtomicBool>,
}

impl Default for InterruptHandle {
    fn default() -> Self {
        Self::new()
    }
}

impl InterruptHandle {
    /// Create a new interrupt handle with an unasserted local flag.
    pub fn new() -> Self {
        Self {
            local_flag: Arc::new(AtomicBool::new(false)),
        }
    }

    /// Check if either the local handle or the global OS signal has requested an interrupt.
    #[inline]
    pub fn is_interrupted(&self) -> bool {
        self.local_flag.load(Ordering::Relaxed) || GLOBAL_INTERRUPT.load(Ordering::Relaxed)
    }

    /// Assert an interrupt request on this handle.
    pub fn interrupt(&self) {
        self.local_flag.store(true, Ordering::SeqCst);
    }

    /// Clear both the local interrupt flag and the global OS signal interrupt flag.
    pub fn clear(&self) {
        self.local_flag.store(false, Ordering::SeqCst);
        GLOBAL_INTERRUPT.store(false, Ordering::SeqCst);
    }

    /// Check only if the local flag is asserted.
    #[inline]
    pub fn is_local_interrupted(&self) -> bool {
        self.local_flag.load(Ordering::Relaxed)
    }
}

/// Install the global OS signal handler (SIGINT / Ctrl-C and SIGTERM) via `ctrlc`.
///
/// Subsequent signals will set the global interrupt flag, allowing all active
/// emulator loops to detect the interruption and exit or pause cleanly.
pub fn install_signal_handler() -> Result<(), ctrlc::Error> {
    ctrlc::set_handler(move || {
        GLOBAL_INTERRUPT.store(true, Ordering::SeqCst);
    })
}

/// Query whether the global OS signal interrupt flag is set.
#[inline]
pub fn is_global_interrupted() -> bool {
    GLOBAL_INTERRUPT.load(Ordering::Relaxed)
}

/// Trigger the global interrupt flag manually (e.g. for testing or host shutdown).
pub fn trigger_global_interrupt() {
    GLOBAL_INTERRUPT.store(true, Ordering::SeqCst);
}

/// Clear the global OS signal interrupt flag.
pub fn clear_global_interrupt() {
    GLOBAL_INTERRUPT.store(false, Ordering::SeqCst);
}

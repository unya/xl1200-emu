//! Interactive Terminal Streaming & Raw TTY Management for Symbolics Ivory Life-Support.
//!
//! Provides RAII termios configuration for non-canonical, un-echoed raw mode,
//! and an asynchronous non-blocking background stdin reader.

use std::io::{IsTerminal, Read};
use std::sync::mpsc::{self, Receiver};
use std::thread;

pub use crate::gui::terminal::{Cell, TerminalState, TERM_COLS, TERM_ROWS};

/// RAII Guard for configuring host TTY in raw mode and restoring it on Drop.
pub struct RawTerminalGuard {
    is_raw: bool,
    orig_termios: Option<libc::termios>,
}

impl RawTerminalGuard {
    /// Enter raw mode if stdin is an authentic interactive terminal.
    pub fn enter() -> std::io::Result<Self> {
        let is_tty = std::io::stdin().is_terminal();
        if !is_tty {
            return Ok(Self {
                is_raw: false,
                orig_termios: None,
            });
        }

        unsafe {
            let mut termios: libc::termios = std::mem::zeroed();
            if libc::tcgetattr(libc::STDIN_FILENO, &mut termios) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            let orig = termios;

            // Non-canonical, no echo, no signal generation (handled via byte stream)
            termios.c_lflag &= !(libc::ICANON
                | libc::ECHO
                | libc::ECHOE
                | libc::ECHOK
                | libc::ECHONL
                | libc::ISIG
                | libc::IEXTEN);
            // Disable CR-to-NL translation and software flow control
            termios.c_iflag &= !(libc::IXON | libc::ICRNL | libc::INLCR | libc::IGNCR);
            termios.c_cflag |= libc::CS8;
            termios.c_cc[libc::VMIN] = 1;
            termios.c_cc[libc::VTIME] = 0;

            if libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, &termios) != 0 {
                return Err(std::io::Error::last_os_error());
            }

            Ok(Self {
                is_raw: true,
                orig_termios: Some(orig),
            })
        }
    }

    /// Return true if the terminal was successfully placed into raw mode.
    pub fn is_raw(&self) -> bool {
        self.is_raw
    }
}

impl Drop for RawTerminalGuard {
    fn drop(&mut self) {
        if let Some(ref orig) = self.orig_termios {
            unsafe {
                let _ = libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, orig);
            }
        }
    }
}

/// Events emitted by the background standard input reader thread.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StdinEvent {
    Byte(u8),
    Eof,
}

/// Asynchronous non-blocking reader polling host stdin in a background worker thread.
pub struct NonBlockingStdinReader {
    receiver: Receiver<StdinEvent>,
}

impl NonBlockingStdinReader {
    /// Spawn the background stdin reader thread.
    pub fn spawn() -> Self {
        let (tx, rx) = mpsc::channel();
        thread::Builder::new()
            .name("stdin-reader".into())
            .spawn(move || {
                let mut stdin = std::io::stdin();
                let mut buf = [0u8; 128];
                loop {
                    match stdin.read(&mut buf) {
                        Ok(0) => {
                            let _ = tx.send(StdinEvent::Eof);
                            break;
                        }
                        Ok(n) => {
                            for &b in &buf[..n] {
                                if tx.send(StdinEvent::Byte(b)).is_err() {
                                    return; // Receiver dropped, terminate thread
                                }
                            }
                        }
                        Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                        Err(_) => {
                            let _ = tx.send(StdinEvent::Eof);
                            break;
                        }
                    }
                }
            })
            .expect("Failed to spawn stdin reader thread");

        Self { receiver: rx }
    }

    /// Try to receive the next stdin event without blocking.
    pub fn try_recv(&self) -> Option<StdinEvent> {
        self.receiver.try_recv().ok()
    }
}

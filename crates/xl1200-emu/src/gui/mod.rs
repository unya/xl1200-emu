//! Graphical User Interface and Cold Load Console rendering.

pub mod font;
pub mod terminal;
#[cfg(feature = "gui")]
pub mod window;

pub use terminal::{Cell, TerminalState, TERM_COLS, TERM_ROWS};
#[cfg(feature = "gui")]
pub use window::SdlConsoleWindow;

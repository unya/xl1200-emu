//! Terminal Screen State Re-export and Life-Support Console Helpers.
//!
//! Exposes 80x24 character grid, cursor positioning, and prompt detection helpers
//! for the Cold Load Console life-support interface.

pub use crate::gui::terminal::{
    Cell, TerminalState, FONT_HEIGHT, FONT_WIDTH, TERM_COLS, TERM_HEIGHT_PIXELS, TERM_ROWS,
    TERM_WIDTH_PIXELS,
};

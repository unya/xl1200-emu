//! Cold Load Console Terminal Screen State.
//!
//! Maintains character cell grid, cursor positioning, lozenged highlights,
//! scrolling, and run lights state.

pub const TERM_COLS: usize = 80;
pub const TERM_ROWS: usize = 24;

/// A single cell in the terminal grid.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Cell {
    pub ch: char,
    pub lozenged: bool,
    pub inverse: bool,
}

impl Default for Cell {
    fn default() -> Self {
        Self {
            ch: ' ',
            lozenged: false,
            inverse: false,
        }
    }
}

/// In-memory terminal display state.
#[derive(Debug, Clone)]
pub struct TerminalState {
    pub grid: [[Cell; TERM_COLS]; TERM_ROWS],
    pub cursor_x: usize,
    pub cursor_y: usize,
    pub cursor_visible: bool,
    pub run_lights: u32,
    pub bell_active: bool,
}

impl Default for TerminalState {
    fn default() -> Self {
        Self::new()
    }
}

impl TerminalState {
    pub fn new() -> Self {
        Self {
            grid: [[Cell::default(); TERM_COLS]; TERM_ROWS],
            cursor_x: 0,
            cursor_y: 0,
            cursor_visible: true,
            run_lights: 0,
            bell_active: false,
        }
    }

    /// Reset screen grid and cursor.
    pub fn clear_all(&mut self) {
        self.grid = [[Cell::default(); TERM_COLS]; TERM_ROWS];
        self.cursor_x = 0;
        self.cursor_y = 0;
    }

    /// Move cursor with boundary clamping.
    pub fn set_cursor(&mut self, x: usize, y: usize) {
        self.cursor_x = x.min(TERM_COLS - 1);
        self.cursor_y = y.min(TERM_ROWS - 1);
    }

    /// Scroll terminal up by one row when reaching the bottom.
    pub fn scroll_up(&mut self) {
        for y in 0..TERM_ROWS - 1 {
            self.grid[y] = self.grid[y + 1];
        }
        self.grid[TERM_ROWS - 1] = [Cell::default(); TERM_COLS];
    }

    /// Write character at current cursor and advance cursor.
    pub fn draw_char(&mut self, ch: char) {
        match ch {
            '\r' => {
                self.cursor_x = 0;
            }
            '\n' => {
                self.cursor_x = 0;
                if self.cursor_y + 1 < TERM_ROWS {
                    self.cursor_y += 1;
                } else {
                    self.scroll_up();
                }
            }
            '\t' => {
                let next_tab = (self.cursor_x / 8 + 1) * 8;
                self.cursor_x = next_tab.min(TERM_COLS - 1);
            }
            '\x08' => {
                // Backspace
                if self.cursor_x > 0 {
                    self.cursor_x -= 1;
                }
            }
            _ => {
                if self.cursor_x < TERM_COLS && self.cursor_y < TERM_ROWS {
                    self.grid[self.cursor_y][self.cursor_x] = Cell {
                        ch,
                        lozenged: false,
                        inverse: false,
                    };
                }
                self.cursor_x += 1;
                if self.cursor_x >= TERM_COLS {
                    self.cursor_x = 0;
                    if self.cursor_y + 1 < TERM_ROWS {
                        self.cursor_y += 1;
                    } else {
                        self.scroll_up();
                    }
                }
            }
        }
    }

    /// Draw a lozenged (boxed / highlighted) character.
    pub fn draw_lozenged_char(&mut self, ch: char) {
        if self.cursor_x < TERM_COLS && self.cursor_y < TERM_ROWS {
            self.grid[self.cursor_y][self.cursor_x] = Cell {
                ch,
                lozenged: true,
                inverse: true,
            };
        }
        self.cursor_x += 1;
        if self.cursor_x >= TERM_COLS {
            self.cursor_x = 0;
            if self.cursor_y + 1 < TERM_ROWS {
                self.cursor_y += 1;
            } else {
                self.scroll_up();
            }
        }
    }

    /// Draw a lozenged string.
    pub fn draw_lozenged_string(&mut self, s: &str) {
        for ch in s.chars() {
            self.draw_lozenged_char(ch);
        }
    }

    /// Clear from current cursor_x to the end of the current row.
    pub fn clear_rest_of_line(&mut self) {
        for x in self.cursor_x..TERM_COLS {
            self.grid[self.cursor_y][x] = Cell::default();
        }
    }

    /// Clear from current cursor position to bottom right of window.
    pub fn clear_rest_of_window(&mut self) {
        self.clear_rest_of_line();
        for y in self.cursor_y + 1..TERM_ROWS {
            self.grid[y] = [Cell::default(); TERM_COLS];
        }
    }

    /// Trigger visual bell.
    pub fn beep(&mut self) {
        self.bell_active = true;
    }

    /// Update run lights bitmask.
    pub fn set_run_lights(&mut self, lights: u32) {
        self.run_lights = lights;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_terminal_draw_char_and_cursor() {
        let mut term = TerminalState::new();
        term.draw_char('H');
        term.draw_char('i');
        assert_eq!(term.cursor_x, 2);
        assert_eq!(term.cursor_y, 0);
        assert_eq!(term.grid[0][0].ch, 'H');
        assert_eq!(term.grid[0][1].ch, 'i');
        assert_eq!(term.grid[0][2].ch, ' ');
    }

    #[test]
    fn test_terminal_newline_and_scroll() {
        let mut term = TerminalState::new();
        term.set_cursor(0, TERM_ROWS - 1);
        term.draw_char('A');
        term.draw_char('\n');
        assert_eq!(term.cursor_y, TERM_ROWS - 1);
        assert_eq!(term.grid[TERM_ROWS - 2][0].ch, 'A');
        assert_eq!(term.grid[TERM_ROWS - 1][0].ch, ' ');
    }

    #[test]
    fn test_terminal_lozenged() {
        let mut term = TerminalState::new();
        term.draw_lozenged_string("FEP");
        assert_eq!(term.cursor_x, 3);
        assert!(term.grid[0][0].lozenged);
        assert!(term.grid[0][1].lozenged);
        assert!(term.grid[0][2].lozenged);
        assert_eq!(term.grid[0][0].ch, 'F');
        assert_eq!(term.grid[0][1].ch, 'E');
        assert_eq!(term.grid[0][2].ch, 'P');
    }

    #[test]
    fn test_terminal_clear_operations() {
        let mut term = TerminalState::new();
        term.draw_char('X');
        term.draw_char('Y');
        term.draw_char('Z');
        term.set_cursor(1, 0);
        term.clear_rest_of_line();
        assert_eq!(term.grid[0][0].ch, 'X');
        assert_eq!(term.grid[0][1].ch, ' ');
        assert_eq!(term.grid[0][2].ch, ' ');
    }
}

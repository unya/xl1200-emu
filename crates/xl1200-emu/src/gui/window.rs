//! SDL3 Graphics Window for Cold Load Console & Run Lights.

#[cfg(feature = "gui")]
use sdl3::event::Event;
#[cfg(feature = "gui")]
use sdl3::keyboard::Keycode;
#[cfg(feature = "gui")]
use sdl3::pixels::Color;
#[cfg(feature = "gui")]
use sdl3::render::{Canvas, FRect};
#[cfg(feature = "gui")]
use sdl3::video::Window;
#[cfg(feature = "gui")]
use sdl3::EventPump;

use crate::gui::font::{get_glyph, FONT_HEIGHT, FONT_WIDTH};
use crate::gui::terminal::{TerminalState, TERM_COLS, TERM_ROWS};

#[cfg(feature = "gui")]
pub struct SdlConsoleWindow {
    canvas: Canvas<Window>,
    event_pump: EventPump,
    pub cell_w: f32,
    pub cell_h: f32,
    pub width: u32,
    pub height: u32,
}

#[cfg(feature = "gui")]
impl SdlConsoleWindow {
    pub const RUN_LIGHT_BAR_HEIGHT: f32 = 36.0;

    /// Initialize an SDL3 window and renderer.
    pub fn new(title: &str) -> Result<Self, String> {
        let sdl_context = sdl3::init().map_err(|e| format!("SDL init error: {e}"))?;
        let video_subsystem = sdl_context.video().map_err(|e| format!("SDL video error: {e}"))?;

        let scale = 1.5f32;
        let cell_w = (FONT_WIDTH as f32) * scale; // 12.0
        let cell_h = (FONT_HEIGHT as f32) * scale; // 24.0

        let width = (cell_w * (TERM_COLS as f32)).round() as u32; // 960
        let height = ((cell_h * (TERM_ROWS as f32)) + Self::RUN_LIGHT_BAR_HEIGHT).round() as u32; // 576 + 36 = 612

        let window = video_subsystem
            .window(title, width, height)
            .position_centered()
            .build()
            .map_err(|e| format!("Window build error: {e}"))?;

        let canvas = window
            .into_canvas();

        let event_pump = sdl_context.event_pump().map_err(|e| format!("Event pump error: {e}"))?;

        Ok(Self {
            canvas,
            event_pump,
            cell_w,
            cell_h,
            width,
            height,
        })
    }

    /// Render terminal grid, cursor, and run lights.
    pub fn render(&mut self, terminal: &TerminalState) -> Result<(), String> {
        // Clear window to dark background (or white if visual bell)
        if terminal.bell_active {
            self.canvas.set_draw_color(Color::RGB(180, 180, 160));
        } else {
            self.canvas.set_draw_color(Color::RGB(18, 20, 24));
        }
        self.canvas.clear();

        let text_color = Color::RGB(220, 230, 220); // Warm terminal phosphor white/green
        let lozenge_color = Color::RGB(240, 240, 255);
        let border_color = Color::RGB(80, 160, 255);

        // Render each cell in grid
        for row in 0..TERM_ROWS {
            let y_pos = (row as f32) * self.cell_h;

            for col in 0..TERM_COLS {
                let cell = terminal.grid[row][col];
                let x_pos = (col as f32) * self.cell_w;

                let is_cursor = terminal.cursor_visible && (row == terminal.cursor_y) && (col == terminal.cursor_x);

                if cell.lozenged || is_cursor {
                    let bg_rect = FRect::new(x_pos, y_pos, self.cell_w, self.cell_h);
                    if cell.lozenged {
                        self.canvas.set_draw_color(Color::RGB(30, 60, 90));
                        let _ = self.canvas.fill_rect(bg_rect);
                        self.canvas.set_draw_color(border_color);
                        let _ = self.canvas.draw_rect(bg_rect);
                    }
                    if is_cursor {
                        self.canvas.set_draw_color(Color::RGBA(180, 220, 180, 140));
                        let _ = self.canvas.fill_rect(bg_rect);
                    }
                }

                if cell.ch != ' ' {
                    let glyph = get_glyph(cell.ch);
                    let fg = if cell.lozenged { lozenge_color } else { text_color };
                    self.canvas.set_draw_color(fg);

                    let px_w = self.cell_w / (FONT_WIDTH as f32);
                    let px_h = self.cell_h / (FONT_HEIGHT as f32);

                    for gy in 0..FONT_HEIGHT {
                        let row_bits = glyph[gy];
                        if row_bits == 0 {
                            continue;
                        }
                        for gx in 0..FONT_WIDTH {
                            if (row_bits & (0x80 >> gx)) != 0 {
                                let rect = FRect::new(
                                    x_pos + (gx as f32) * px_w,
                                    y_pos + (gy as f32) * px_h,
                                    px_w,
                                    px_h,
                                );
                                let _ = self.canvas.fill_rect(rect);
                            }
                        }
                    }
                }
            }
        }

        // Render Run Lights Bar along bottom
        self.render_run_lights_bar(terminal)?;

        self.canvas.present();
        Ok(())
    }

    fn render_run_lights_bar(&mut self, terminal: &TerminalState) -> Result<(), String> {
        let bar_y = (TERM_ROWS as f32) * self.cell_h;
        let bar_w = self.width as f32;
        let bar_h = Self::RUN_LIGHT_BAR_HEIGHT;

        // Bezel background
        self.canvas.set_draw_color(Color::RGB(28, 30, 36));
        let _ = self.canvas.fill_rect(FRect::new(0.0, bar_y, bar_w, bar_h));

        // Bezel divider line
        self.canvas.set_draw_color(Color::RGB(55, 60, 70));
        let _ = self.canvas.draw_line(
            sdl3::render::FPoint::new(0.0, bar_y),
            sdl3::render::FPoint::new(bar_w, bar_y),
        );

        // 8 Run Light LEDs
        const _RUN_LIGHT_LABELS: [&str; 8] = [
            "RUN", "IDLE", "TRAP", "PAGE", "GC", "DISK", "NET", "FEP"
        ];
        const ACTIVE_COLORS: [Color; 8] = [
            Color::RGB(40, 240, 60),   // RUN: Green
            Color::RGB(60, 140, 255),  // IDLE: Blue
            Color::RGB(255, 50, 50),   // TRAP: Red
            Color::RGB(255, 190, 30),  // PAGE: Amber
            Color::RGB(210, 70, 255),  // GC: Purple
            Color::RGB(40, 230, 240),  // DISK: Cyan
            Color::RGB(240, 240, 240), // NET: White
            Color::RGB(255, 220, 60),  // FEP: Gold
        ];
        const INACTIVE_COLORS: [Color; 8] = [
            Color::RGB(15, 60, 20),
            Color::RGB(18, 35, 65),
            Color::RGB(65, 18, 18),
            Color::RGB(65, 45, 12),
            Color::RGB(55, 20, 65),
            Color::RGB(15, 60, 65),
            Color::RGB(50, 50, 50),
            Color::RGB(65, 55, 15),
        ];

        let led_w = 48.0f32;
        let led_h = 16.0f32;
        let spacing = 12.0f32;
        let start_x = 24.0f32;
        let led_y = bar_y + (bar_h - led_h) / 2.0;

        for i in 0..8 {
            let is_lit = (terminal.run_lights & (1 << i)) != 0;
            let color = if is_lit { ACTIVE_COLORS[i] } else { INACTIVE_COLORS[i] };
            let x = start_x + (i as f32) * (led_w + spacing);

            let rect = FRect::new(x, led_y, led_w, led_h);
            self.canvas.set_draw_color(color);
            let _ = self.canvas.fill_rect(rect);

            // LED border
            self.canvas.set_draw_color(if is_lit { Color::RGB(255, 255, 255) } else { Color::RGB(40, 45, 50) });
            let _ = self.canvas.draw_rect(rect);
        }

        Ok(())
    }

    /// Poll pending window events and return typed characters to forward to guest.
    pub fn poll_events(&mut self) -> (Vec<char>, bool) {
        self.poll_events_slb(None)
    }

    /// Poll pending window events, dispatching SLB packets if SLB queue and matrix are provided.
    pub fn poll_events_slb(
        &mut self,
        mut slb: Option<(&mut crate::hw::ConsoleSlbQueue, &mut crate::hw::SymbolicsKeyboardMatrix)>,
    ) -> (Vec<char>, bool) {
        let mut typed = Vec::new();
        let mut quit_requested = false;

        for event in self.event_pump.poll_iter() {
            match event {
                Event::Quit { .. } => {
                    quit_requested = true;
                    if let Some((ref mut queue, ref mut matrix)) = slb {
                        crate::hw::SymbolicsKeyMapper::process_all_keys_up(queue, matrix);
                    }
                }
                Event::KeyDown { keycode: Some(kc), .. } => {
                    // Dispatch to authentic Symbolics hardware keyboard matrix & SLB queue
                    if let Some((ref mut queue, ref mut matrix)) = slb {
                        if let Some(host_key) = crate::hw::SymbolicsKeyMapper::from_sdl_keycode(kc) {
                            crate::hw::SymbolicsKeyMapper::process_key_down(host_key, queue, matrix);
                        }
                    }

                    // Legacy cold load text forwarding
                    match kc {
                        Keycode::Return => typed.push('\r'),
                        Keycode::Backspace => typed.push('\x08'),
                        Keycode::Tab => typed.push('\t'),
                        Keycode::Escape => typed.push('\x1B'),
                        _ => {}
                    }
                }
                Event::KeyUp { keycode: Some(kc), .. } => {
                    if let Some((ref mut queue, ref mut matrix)) = slb {
                        if let Some(host_key) = crate::hw::SymbolicsKeyMapper::from_sdl_keycode(kc) {
                            crate::hw::SymbolicsKeyMapper::process_key_up(host_key, queue, matrix);
                        }
                    }
                }
                Event::TextInput { text, .. } => {
                    for ch in text.chars() {
                        typed.push(ch);
                    }
                }
                _ => {}
            }
        }

        (typed, quit_requested)
    }
}


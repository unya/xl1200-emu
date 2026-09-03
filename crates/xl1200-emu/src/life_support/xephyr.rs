//! Automated nested Xephyr X11 server manager.
//!
//! Spawns and manages an isolated Xephyr nested X server for Genera / UX1200,
//! cleanly cleaning up child processes on exit.

use std::path::PathBuf;
use std::process::{Child, Command, Stdio};
use std::thread::sleep;
use std::time::{Duration, Instant};

/// Nested Xephyr server process manager.
pub struct XephyrServer {
    pub display_number: u32,
    pub screen: String,
    process: Option<Child>,
}

impl XephyrServer {
    /// Find the Xephyr executable on the system.
    pub fn find_binary() -> Option<PathBuf> {
        // 1. Check standard PATH
        if let Ok(output) = Command::new("which").arg("Xephyr").output() {
            if output.status.success() {
                let path_str = String::from_utf8_lossy(&output.stdout).trim().to_string();
                if !path_str.is_empty() {
                    return Some(PathBuf::from(path_str));
                }
            }
        }

        // 2. Common Nix / Linux system locations
        let candidates = [
            "/run/current-system/sw/bin/Xephyr",
            "/usr/bin/Xephyr",
            "/usr/local/bin/Xephyr",
        ];
        for c in &candidates {
            let p = PathBuf::from(c);
            if p.exists() {
                return Some(p);
            }
        }

        None
    }

    /// Launch a nested Xephyr X server on `:display_number`.
    pub fn start(display_number: u32, screen: &str) -> Result<Self, String> {
        let binary = Self::find_binary()
            .ok_or_else(|| "Xephyr binary not found. Ensure xorg-server / Xephyr is installed.".to_string())?;

        let disp_arg = format!(":{}", display_number);
        let title = format!("Symbolics UX1200 / Solstice - X11 (:{})", display_number);

        tracing::info!("Launching nested Xephyr server on {} with screen {}", disp_arg, screen);

        let child = Command::new(&binary)
            .arg(&disp_arg)
            .arg("-screen")
            .arg(screen)
            .arg("-title")
            .arg(&title)
            .arg("-ac") // disable access control for guest Genera connection
            .arg("-extension")
            .arg("Composite")
            .stdout(Stdio::null())
            .stderr(Stdio::inherit())
            .spawn()
            .map_err(|e| format!("Failed to spawn Xephyr: {}", e))?;

        let mut server = Self {
            display_number,
            screen: screen.to_string(),
            process: Some(child),
        };

        // Wait up to 3 seconds for X11 socket to become ready
        let socket_path = PathBuf::from(format!("/tmp/.X11-unix/X{}", display_number));
        let start_time = Instant::now();
        let timeout = Duration::from_secs(3);

        while start_time.elapsed() < timeout {
            if socket_path.exists() {
                tracing::info!("Nested Xephyr server is ready at {}", socket_path.display());
                return Ok(server);
            }

            // Check if process crashed prematurely
            if let Some(ref mut proc) = server.process {
                if let Ok(Some(status)) = proc.try_wait() {
                    return Err(format!("Xephyr exited prematurely with status: {}", status));
                }
            }

            sleep(Duration::from_millis(50));
        }

        // If socket didn't appear in 3 seconds, still return if process is running
        tracing::warn!("Xephyr socket {} not detected yet, continuing...", socket_path.display());
        Ok(server)
    }

    /// Terminate the Xephyr server process.
    pub fn stop(&mut self) {
        if let Some(mut child) = self.process.take() {
            tracing::info!("Shutting down nested Xephyr server (PID: {})", child.id());
            let _ = child.kill();
            let _ = child.wait();
        }
    }
}

impl Drop for XephyrServer {
    fn drop(&mut self) {
        self.stop();
    }
}

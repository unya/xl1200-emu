use std::path::PathBuf;
use clap::ValueEnum;
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, ValueEnum, Serialize, Deserialize, Default)]
pub enum NamingStyle {
    #[default]
    #[value(name = "sct")]
    Sct,
    #[value(name = "unix")]
    Unix,
    #[value(name = "clean")]
    Clean,
    #[value(name = "vms")]
    Vms,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SymbolicsPathname {
    pub host: Option<String>,
    pub directories: Vec<String>,
    pub name: String,
    pub extension: Option<String>,
    pub version: Option<String>,
}

impl SymbolicsPathname {
    pub fn parse(s: &str) -> Self {
        let trimmed = s.trim();

        // Host is before ':' if present
        let (host, rest) = if let Some(idx) = trimmed.find(':') {
            (Some(trimmed[..idx].to_string()), &trimmed[idx + 1..])
        } else {
            (None, trimmed)
        };

        // Directories are separated by ';'
        let mut directories = Vec::new();
        let mut filename_part = rest;

        while let Some(idx) = filename_part.find(';') {
            let dir = &filename_part[..idx];
            if !dir.is_empty() {
                directories.push(dir.to_string());
            }
            filename_part = &filename_part[idx + 1..];
        }

        // Filename part is NAME.TYPE.VERSION or NAME.VERSION or NAME
        let parts: Vec<&str> = filename_part.split('.').collect();
        let (name, extension, version) = match parts.len() {
            0 => ("".to_string(), None, None),
            1 => (parts[0].to_string(), None, None),
            2 => {
                // If second part is numeric, it's NAME.VERSION (no ext)
                if parts[1].chars().all(|c| c.is_ascii_digit()) && !parts[1].is_empty() {
                    (parts[0].to_string(), None, Some(parts[1].to_string()))
                } else {
                    (parts[0].to_string(), Some(parts[1].to_string()), None)
                }
            }
            _ => {
                let name = parts[0].to_string();
                let ext = if parts[1].is_empty() {
                    None
                } else {
                    Some(parts[1].to_string())
                };
                let ver = if parts[2].is_empty() {
                    None
                } else {
                    Some(parts[2].to_string())
                };
                (name, ext, ver)
            }
        };

        Self {
            host,
            directories,
            name,
            extension,
            version,
        }
    }

    pub fn to_path(&self, style: NamingStyle) -> PathBuf {
        let mut path = PathBuf::new();

        match style {
            NamingStyle::Sct => {
                if let Some(host) = &self.host {
                    let h = host.to_ascii_lowercase();
                    if h == "sys" {
                        path.push("sys.sct");
                    } else {
                        path.push(h);
                    }
                }
                for dir in &self.directories {
                    path.push(dir.to_ascii_lowercase());
                }

                let mut file_name = self.name.to_ascii_lowercase();
                if let Some(ext) = &self.extension {
                    file_name.push('.');
                    file_name.push_str(&ext.to_ascii_lowercase());
                }
                if let Some(ver) = &self.version {
                    file_name.push_str(&format!(".~{ver}~"));
                }
                path.push(file_name);
            }
            NamingStyle::Unix => {
                if let Some(host) = &self.host {
                    path.push(host.to_ascii_lowercase());
                }
                for dir in &self.directories {
                    path.push(dir.to_ascii_lowercase());
                }

                let mut file_name = self.name.to_ascii_lowercase();
                if let Some(ext) = &self.extension {
                    file_name.push('.');
                    file_name.push_str(&ext.to_ascii_lowercase());
                }
                if let Some(ver) = &self.version {
                    file_name.push_str(&format!(".~{ver}~"));
                }
                path.push(file_name);
            }
            NamingStyle::Clean => {
                for dir in &self.directories {
                    path.push(dir.to_ascii_lowercase());
                }

                let mut file_name = self.name.to_ascii_lowercase();
                if let Some(ext) = &self.extension {
                    file_name.push('.');
                    file_name.push_str(&ext.to_ascii_lowercase());
                }
                path.push(file_name);
            }
            NamingStyle::Vms => {
                if let Some(host) = &self.host {
                    path.push(host.to_ascii_uppercase());
                }
                for dir in &self.directories {
                    path.push(dir.to_ascii_uppercase());
                }

                let mut file_name = self.name.to_ascii_uppercase();
                if let Some(ext) = &self.extension {
                    file_name.push('.');
                    file_name.push_str(&ext.to_ascii_uppercase());
                }
                if let Some(ver) = &self.version {
                    file_name.push_str(&format!(";{ver}"));
                }
                path.push(file_name);
            }
        }

        path
    }
}

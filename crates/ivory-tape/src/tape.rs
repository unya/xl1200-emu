use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use clap::ValueEnum;
use serde::{Deserialize, Serialize};
use thiserror::Error;

use crate::attribute::FileAttributeInfo;
use crate::lzw::{self, translate_genera_characters, SYMBOLICS_MAGIC, UNIX_MAGIC};
use crate::pathname::{NamingStyle, SymbolicsPathname};
use crate::stream::{StreamError, TapeStreamReader};

#[derive(Debug, Error)]
pub enum TapeError {
    #[error("Stream error: {0}")]
    Stream(#[from] StreamError),
    #[error("LZW decompression error: {0}")]
    Lzw(#[from] lzw::LzwError),
    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),
    #[error("Attribute parse error: {0}")]
    Attribute(String),
}

#[derive(Debug, Clone, Copy, PartialEq, Eq, ValueEnum, Serialize, Deserialize, Default)]
pub enum TextMode {
    #[default]
    #[value(name = "auto")]
    Auto,
    #[value(name = "translate")]
    Translate,
    #[value(name = "raw")]
    Raw,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct TapeFile {
    pub pathname: String,
    pub attributes: Option<FileAttributeInfo>,
    pub compressed_size: usize,
    pub uncompressed_size: Option<u64>,
    pub is_compressed: bool,
    #[serde(skip)]
    pub raw_data: Vec<u8>,
}

impl TapeFile {
    pub fn parsed_path(&self) -> SymbolicsPathname {
        SymbolicsPathname::parse(&self.pathname)
    }

    pub fn decompress(&self, text_mode: TextMode) -> Result<Vec<u8>, TapeError> {
        let is_comp = self.is_compressed
            || (self.raw_data.len() >= 5 && &self.raw_data[0..5] == SYMBOLICS_MAGIC)
            || (self.raw_data.len() >= 3 && &self.raw_data[0..2] == UNIX_MAGIC);

        let decompressed = if is_comp {
            lzw::decompress(&self.raw_data)?
        } else {
            self.raw_data.clone()
        };

        let is_char = self.attributes.as_ref().map_or(true, |a| a.is_character());

        let final_data = match text_mode {
            TextMode::Translate => translate_genera_characters(&decompressed),
            TextMode::Raw => decompressed,
            TextMode::Auto => {
                if is_char {
                    translate_genera_characters(&decompressed)
                } else {
                    decompressed
                }
            }
        };

        Ok(final_data)
    }

    pub fn extract_to<P: AsRef<Path>>(
        &self,
        base_dir: P,
        naming: NamingStyle,
        text_mode: TextMode,
        preserve_mtime: bool,
    ) -> Result<PathBuf, TapeError> {
        let rel_path = self.parsed_path().to_path(naming);
        let out_path = base_dir.as_ref().join(&rel_path);

        if let Some(parent) = out_path.parent() {
            fs::create_dir_all(parent)?;
        }

        let data = self.decompress(text_mode)?;
        let mut file = File::create(&out_path)?;
        file.write_all(&data)?;

        if preserve_mtime {
            if let Some(attr) = &self.attributes {
                if let Some(time) = attr.creation_system_time() {
                    let file_times = fs::FileTimes::new().set_modified(time);
                    let _ = file.set_times(file_times);
                }
            }
        }

        Ok(out_path)
    }
}

pub struct TapeArchive {
    pub toc_banner: Option<String>,
    pub files: Vec<TapeFile>,
}

impl TapeArchive {
    pub fn load<R: Read>(reader: R) -> Result<Self, TapeError> {
        let mut stream_reader = TapeStreamReader::new(reader)?;
        let mut toc_banner = None;
        let mut pending_attr: Option<(String, FileAttributeInfo)> = None;
        let mut files = Vec::new();

        while let Some(entry) = stream_reader.next_entry()? {
            let name = entry.name.trim();

            if name == "Files on this tape" {
                let text = String::from_utf8_lossy(&translate_genera_characters(&entry.data)).to_string();
                toc_banner = Some(text);
                continue;
            }

            if let Some(pathname) = name.strip_prefix("ATTRIBUTES-File ") {
                let attr_text = String::from_utf8_lossy(&entry.data);
                let info = FileAttributeInfo::parse(&attr_text);
                pending_attr = Some((pathname.trim().to_string(), info));
                continue;
            }

            let file_pathname = if let Some(p) = name.strip_prefix("File ") {
                p.trim()
            } else {
                name
            };

            let attributes = if let Some((attr_path, info)) = pending_attr.take() {
                if attr_path == file_pathname {
                    Some(info)
                } else {
                    // Put it back if mismatch
                    pending_attr = Some((attr_path, info));
                    None
                }
            } else {
                None
            };

            let is_compressed = attributes.as_ref().map_or(false, |a| a.is_compressed());
            let uncompressed_size = attributes.as_ref().and_then(|a| a.length_in_bytes);
            let compressed_size = entry.data.len();

            files.push(TapeFile {
                pathname: file_pathname.to_string(),
                attributes,
                compressed_size,
                uncompressed_size,
                is_compressed,
                raw_data: entry.data,
            });
        }

        Ok(Self { toc_banner, files })
    }
}

use std::io::{self, Read};
use thiserror::Error;

#[derive(Debug, Error)]
pub enum StreamError {
    #[error("I/O error: {0}")]
    Io(#[from] io::Error),
    #[error("Invalid embedded length stream header: {0}")]
    InvalidHeader(String),
    #[error("Invalid record tag: {0:?}")]
    InvalidTag([u8; 4]),
    #[error("Invalid block length: {0}")]
    InvalidBlockLength(String),
    #[error("Unexpected EOF while reading tape stream")]
    UnexpectedEof,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum StreamVersion {
    Version1,
    Version2,
}

#[derive(Debug, Clone)]
pub struct RawTapeEntry {
    pub name: String,
    pub data: Vec<u8>,
}

pub struct TapeStreamReader<R> {
    reader: R,
    version: StreamVersion,
}

impl<R: Read> TapeStreamReader<R> {
    pub fn new(mut reader: R) -> Result<Self, StreamError> {
        let header_line = read_cr_line(&mut reader)?;
        let header_str = String::from_utf8_lossy(&header_line);
        let version = if header_str.contains("EMBEDDED-LENGTH-STREAM") && header_str.contains("VERSION 1") {
            StreamVersion::Version1
        } else if header_str.contains("EMBEDDED-LENGTH-STREAM") && header_str.contains("VERSION 2") {
            StreamVersion::Version2
        } else {
            return Err(StreamError::InvalidHeader(header_str.to_string()));
        };

        // Next line is END
        let end_line = read_cr_line(&mut reader)?;
        let end_str = String::from_utf8_lossy(&end_line);
        if !end_str.trim().eq_ignore_ascii_case("END") {
            return Err(StreamError::InvalidHeader(format!(
                "Expected END after header, got: {end_str}"
            )));
        }

        Ok(Self { reader, version })
    }

    pub fn version(&self) -> StreamVersion {
        self.version
    }

    /// Read the next entry (all BLOKs belonging to the next FILE record until EOF/EOV).
    pub fn next_entry(&mut self) -> Result<Option<RawTapeEntry>, StreamError> {
        let mut current_name: Option<String> = None;
        let mut data = Vec::new();

        loop {
            let mut tag = [0u8; 4];
            match self.reader.read_exact(&mut tag) {
                Ok(()) => {}
                Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => {
                    if let Some(name) = current_name {
                        return Ok(Some(RawTapeEntry { name, data }));
                    }
                    return Ok(None);
                }
                Err(e) => return Err(StreamError::Io(e)),
            }

            match &tag {
                b"FILE" => {
                    let line = read_cr_line(&mut self.reader)?;
                    let name = String::from_utf8_lossy(&line).trim().to_string();
                    current_name = Some(name);
                    data.clear();
                }
                b"BLOK" => {
                    let block_len = match self.version {
                        StreamVersion::Version1 => {
                            let mut len_buf = [0u8; 12];
                            self.reader.read_exact(&mut len_buf)?;
                            let len_str = std::str::from_utf8(&len_buf)
                                .map_err(|_| StreamError::InvalidBlockLength("non-utf8".into()))?;
                            len_str.trim().parse::<usize>()
                                .map_err(|e| StreamError::InvalidBlockLength(e.to_string()))?
                        }
                        StreamVersion::Version2 => {
                            let mut len_buf = [0u8; 10];
                            self.reader.read_exact(&mut len_buf)?;
                            let mut back_buf = [0u8; 10];
                            self.reader.read_exact(&mut back_buf)?;
                            let len_str = std::str::from_utf8(&len_buf)
                                .map_err(|_| StreamError::InvalidBlockLength("non-utf8".into()))?;
                            len_str.trim().parse::<usize>()
                                .map_err(|e| StreamError::InvalidBlockLength(e.to_string()))?
                        }
                    };

                    let start_offset = data.len();
                    data.resize(start_offset + block_len, 0);
                    self.reader.read_exact(&mut data[start_offset..])?;
                }
                b"EOF " => {
                    if self.version == StreamVersion::Version2 {
                        let mut back_pointers = [0u8; 20];
                        self.reader.read_exact(&mut back_pointers)?;
                    }
                    if let Some(name) = current_name.take() {
                        return Ok(Some(RawTapeEntry { name, data }));
                    }
                }
                b"EOV " => {
                    if let Some(name) = current_name.take() {
                        return Ok(Some(RawTapeEntry { name, data }));
                    }
                    return Ok(None);
                }
                _ => {
                    return Err(StreamError::InvalidTag(tag));
                }
            }
        }
    }
}

pub fn read_cr_line<R: Read>(reader: &mut R) -> Result<Vec<u8>, io::Error> {
    let mut buf = Vec::new();
    let mut byte = [0u8; 1];
    loop {
        match reader.read_exact(&mut byte) {
            Ok(()) => {
                let b = byte[0];
                if b == 0x8D || b == b'\n' || b == b'\r' {
                    break;
                }
                buf.push(b);
            }
            Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => {
                if buf.is_empty() {
                    return Err(e);
                }
                break;
            }
            Err(e) => return Err(e),
        }
    }
    Ok(buf)
}

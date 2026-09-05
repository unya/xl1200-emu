use thiserror::Error;

#[derive(Debug, Error)]
pub enum LzwError {
    #[error("Data too short for compression preamble")]
    TooShort,
    #[error("Unknown or invalid compression preamble: {0:02X?}")]
    InvalidPreamble(Vec<u8>),
    #[error("Invalid LZW code {0} (exceeds table size)")]
    InvalidCode(usize),
}

pub const SYMBOLICS_MAGIC: &[u8; 5] = &[0x55, 0xAA, 0x54, 0xA8, 0x8D];
pub const UNIX_MAGIC: &[u8; 2] = &[0x1F, 0x9D];

#[derive(Debug, Clone)]
pub struct PreambleInfo {
    pub is_symbolics: bool,
    pub code_size_min: usize,
    pub code_size_max: usize,
    pub create_reset_code: bool,
    pub extra_codes: usize,
    pub flush_buffer_on_code_size_changes: bool,
    pub element_type: Option<String>,
    pub data_offset: usize,
}

pub fn parse_preamble(data: &[u8]) -> Result<PreambleInfo, LzwError> {
    if data.len() >= 5 && &data[0..5] == SYMBOLICS_MAGIC {
        if data.len() < 16 {
            return Err(LzwError::TooShort);
        }
        let length = data[7] as usize;
        let data_offset = length + 7;
        if data.len() < data_offset {
            return Err(LzwError::TooShort);
        }

        let code_size_min = data[8] as usize;
        let code_size_max = data[9] as usize;
        let create_reset_code = data[10] != 0;
        let extra_codes = data[11] as usize;
        let flush_buffer_on_code_size_changes = data[13] != 0;

        let mut elem_type = None;
        let mut idx = 16;
        if idx < data_offset {
            let chk_len = data[idx] as usize;
            idx += 1 + chk_len;
            if idx < data_offset {
                let elem_len = data[idx] as usize;
                idx += 1;
                if idx + elem_len <= data_offset {
                    elem_type = Some(String::from_utf8_lossy(&data[idx..idx + elem_len]).to_string());
                }
            }
        }

        Ok(PreambleInfo {
            is_symbolics: true,
            code_size_min,
            code_size_max,
            create_reset_code,
            extra_codes,
            flush_buffer_on_code_size_changes,
            element_type: elem_type,
            data_offset,
        })
    } else if data.len() >= 3 && &data[0..2] == UNIX_MAGIC {
        let flags = data[2] as usize;
        let code_size_max = flags & 0x1F;
        let create_reset_code = (flags & 0x80) != 0;
        Ok(PreambleInfo {
            is_symbolics: false,
            code_size_min: 9,
            code_size_max,
            create_reset_code,
            extra_codes: 0,
            flush_buffer_on_code_size_changes: true,
            element_type: None,
            data_offset: 3,
        })
    } else {
        Err(LzwError::InvalidPreamble(data[..std::cmp::min(data.len(), 8)].to_vec()))
    }
}

pub fn decompress(data: &[u8]) -> Result<Vec<u8>, LzwError> {
    let preamble = parse_preamble(data)?;
    decompress_payload(&data[preamble.data_offset..], &preamble)
}

pub fn decompress_payload(data: &[u8], preamble: &PreambleInfo) -> Result<Vec<u8>, LzwError> {
    let mut nbits = preamble.code_size_min;
    let mut code_limit = 1usize << nbits;
    let maxmaxcode = 1usize << preamble.code_size_max;
    let reset_code = 256usize;

    let mut prefix_table = vec![0u16; maxmaxcode];
    let mut suffix_table = vec![0u8; maxmaxcode];
    for (i, slot) in suffix_table.iter_mut().take(256).enumerate() {
        *slot = i as u8;
    }

    let initial_next_code = if preamble.create_reset_code {
        256 + 1 + preamble.extra_codes
    } else {
        256 + preamble.extra_codes
    };

    let mut next_code = initial_next_code;
    let mut old_code: Option<usize> = None;
    let mut finchar: Option<u8> = None;
    let mut output = Vec::new();
    let mut offset = 0;

    let mut stack = Vec::with_capacity(4096);

    while offset < data.len() {
        let bytes_needed = nbits;
        let (ncodes, block_bytes) = if offset + bytes_needed > data.len() {
            let avail = data.len() - offset;
            let n = (avail * 8) / nbits;
            let slice = &data[offset..offset + avail];
            offset += avail;
            (n, slice)
        } else {
            let slice = &data[offset..offset + bytes_needed];
            offset += bytes_needed;
            (8, slice)
        };

        let mut codes = Vec::with_capacity(ncodes);
        for i in 0..ncodes {
            let first_bit = i * nbits;
            let last_bit = first_bit + nbits - 1;
            let first_byte = first_bit / 8;
            let last_byte = last_bit / 8;
            let mut val: u64 = 0;
            let end_byte = std::cmp::min(last_byte + 1, block_bytes.len());
            for (b_idx, &byte) in block_bytes.iter().enumerate().take(end_byte).skip(first_byte) {
                val |= (byte as u64) << ((b_idx - first_byte) * 8);
            }
            val >>= first_bit % 8;
            val &= (1u64 << nbits) - 1;
            codes.push(val as usize);
        }

        let mut code_size_changed = false;
        for code in codes {
            if preamble.create_reset_code && code == reset_code {
                next_code = initial_next_code;
                nbits = preamble.code_size_min;
                code_limit = 1 << preamble.code_size_min;
                old_code = None;
                code_size_changed = true;
                break;
            }

            stack.clear();
            let incode = code;
            let mut curr_code = code;

            if curr_code >= next_code {
                if let Some(fc) = finchar {
                    stack.push(fc);
                }
                curr_code = match old_code {
                    Some(c) => c,
                    None => return Err(LzwError::InvalidCode(curr_code)),
                };
            }

            while curr_code >= 256 {
                if curr_code >= maxmaxcode {
                    return Err(LzwError::InvalidCode(curr_code));
                }
                stack.push(suffix_table[curr_code]);
                curr_code = prefix_table[curr_code] as usize;
            }

            if curr_code >= maxmaxcode {
                return Err(LzwError::InvalidCode(curr_code));
            }
            let fc = suffix_table[curr_code];
            finchar = Some(fc);
            stack.push(fc);

            // Output stack in reverse
            for &byte in stack.iter().rev() {
                output.push(byte);
            }

            if next_code < maxmaxcode {
                if let Some(oc) = old_code {
                    prefix_table[next_code] = oc as u16;
                    suffix_table[next_code] = fc;
                    old_code = Some(incode);
                    next_code += 1;
                    if next_code == code_limit {
                        nbits += 1;
                        code_limit <<= 1;
                        if code_limit == maxmaxcode {
                            code_limit = usize::MAX;
                        }
                        if preamble.flush_buffer_on_code_size_changes {
                            code_size_changed = true;
                            break;
                        }
                    }
                } else {
                    old_code = Some(incode);
                }
            } else {
                old_code = Some(incode);
            }
        }

        if code_size_changed {
            continue;
        }
    }

    Ok(output)
}

/// Translate Symbolics Genera character codes to standard ASCII/UTF-8:
/// - 0x8D (Genera Return) -> 0x0A ('\n')
/// - 0x89 (Genera Tab)    -> 0x09 ('\t')
/// - 0x8C (Genera Page)   -> 0x0C ('\x0c')
pub fn translate_genera_characters(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(data.len());
    for &b in data {
        match b {
            0x8D => out.push(b'\n'),
            0x89 => out.push(b'\t'),
            0x8C => out.push(0x0C),
            _ => out.push(b),
        }
    }
    out
}

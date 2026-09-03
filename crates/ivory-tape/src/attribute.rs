use std::time::{Duration, SystemTime};
use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct FileAttributeInfo {
    pub user_id: Option<String>,
    pub author: Option<String>,
    pub dump_time: Option<u64>,
    pub creation_date: Option<u64>,
    pub compression: Option<String>,
    pub reel_title: Option<String>,
    pub original_pathname: Option<String>,
    pub element_type: Option<String>,
    pub length_in_bytes: Option<u64>,
}

impl FileAttributeInfo {
    pub fn is_character(&self) -> bool {
        match &self.element_type {
            Some(t) => {
                let upper = t.to_ascii_uppercase();
                upper.contains("CHARACTER") || upper.contains("STRING-CHAR")
            }
            None => true, // default to character if unknown
        }
    }

    pub fn is_compressed(&self) -> bool {
        match &self.compression {
            Some(c) => {
                let upper = c.to_ascii_uppercase();
                upper.contains("SYMBOLICS") || upper.contains("UNIX")
            }
            None => false,
        }
    }

    pub fn creation_system_time(&self) -> Option<SystemTime> {
        self.creation_date.or(self.dump_time).and_then(universal_to_system_time)
    }

    pub fn parse(text: &str) -> Self {
        let mut info = FileAttributeInfo::default();

        // Extract :USER-ID
        if let Some(val) = extract_string_param(text, ":USER-ID") {
            info.user_id = Some(val);
        }
        // Extract :AUTHOR
        if let Some(val) = extract_string_param(text, ":AUTHOR") {
            info.author = Some(val);
        }
        // Extract :REEL-TITLE
        if let Some(val) = extract_string_param(text, ":REEL-TITLE") {
            info.reel_title = Some(val);
        }
        // Extract :ORIGINAL-PATHNAME
        if let Some(val) = extract_string_param(text, ":ORIGINAL-PATHNAME") {
            info.original_pathname = Some(val);
        } else if let Some(idx) = text.find(":ORIGINAL-PATHNAME") {
            // Might be #P"..."
            let rest = &text[idx + ":ORIGINAL-PATHNAME".len()..];
            if let Some(q1) = rest.find('"') {
                if let Some(q2) = rest[q1 + 1..].find('"') {
                    info.original_pathname = Some(rest[q1 + 1..q1 + 1 + q2].to_string());
                }
            }
        }

        // Extract :COMPRESSION
        if let Some(val) = extract_symbol_param(text, ":COMPRESSION") {
            if val != "NIL" {
                info.compression = Some(val.trim_start_matches(':').to_string());
            }
        }

        // Extract :DUMP-TIME
        if let Some(val) = extract_int_param(text, ":DUMP-TIME") {
            info.dump_time = Some(val);
        }
        // Extract :CREATION-DATE
        if let Some(val) = extract_int_param(text, ":CREATION-DATE") {
            info.creation_date = Some(val);
        }
        // Extract :LENGTH-IN-BYTES
        if let Some(val) = extract_int_param(text, ":LENGTH-IN-BYTES") {
            info.length_in_bytes = Some(val);
        }

        // Extract :ELEMENT-TYPE
        if let Some(idx) = text.find(":ELEMENT-TYPE") {
            let rest = text[idx + ":ELEMENT-TYPE".len()..].trim_start();
            if rest.starts_with('(') {
                if let Some(end) = find_matching_paren(rest) {
                    info.element_type = Some(rest[..=end].trim().to_string());
                }
            } else {
                let token: String = rest.chars().take_while(|c| !c.is_whitespace() && *c != ')').collect();
                if !token.is_empty() {
                    info.element_type = Some(token);
                }
            }
        }

        info
    }
}

/// Convert Symbolics Universal Time (seconds since Jan 1 1900 00:00:00 GMT)
/// to std::time::SystemTime (seconds since Jan 1 1970 00:00:00 UTC).
pub fn universal_to_system_time(universal_secs: u64) -> Option<SystemTime> {
    const UNIX_EPOCH_OFFSET_SECS: u64 = 2_208_988_800;
    if universal_secs >= UNIX_EPOCH_OFFSET_SECS {
        let unix_secs = universal_secs - UNIX_EPOCH_OFFSET_SECS;
        Some(SystemTime::UNIX_EPOCH + Duration::from_secs(unix_secs))
    } else {
        None
    }
}

fn extract_string_param(text: &str, key: &str) -> Option<String> {
    let idx = text.find(key)?;
    let rest = &text[idx + key.len()..];
    let q1 = rest.find('"')?;
    let q2 = rest[q1 + 1..].find('"')?;
    Some(rest[q1 + 1..q1 + 1 + q2].to_string())
}

fn extract_symbol_param(text: &str, key: &str) -> Option<String> {
    let idx = text.find(key)?;
    let rest = text[idx + key.len()..].trim_start();
    let token: String = rest.chars().take_while(|c| !c.is_whitespace() && *c != ')' && *c != '(').collect();
    if token.is_empty() {
        None
    } else {
        Some(token)
    }
}

fn extract_int_param(text: &str, key: &str) -> Option<u64> {
    let idx = text.find(key)?;
    let rest = text[idx + key.len()..].trim_start();
    let digits: String = rest.chars().take_while(|c| c.is_ascii_digit()).collect();
    digits.parse::<u64>().ok()
}

fn find_matching_paren(s: &str) -> Option<usize> {
    let mut depth = 0;
    for (i, c) in s.char_indices() {
        if c == '(' {
            depth += 1;
        } else if c == ')' {
            depth -= 1;
            if depth == 0 {
                return Some(i);
            }
        }
    }
    None
}

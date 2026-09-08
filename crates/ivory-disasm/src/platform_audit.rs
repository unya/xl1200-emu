//! Automated platform and hardware capability audit for Ivory Boot ROM images.

use ivory_core::address::Address;
use ivory_rom::RomImage;

/// Audit findings for an Ivory ROM image.
#[derive(Debug, Clone)]
pub struct PlatformAuditReport {
    pub total_words: usize,
    pub reset_pc: Address,
    pub reset_target: Address,
    pub detected_platforms: Vec<String>,
    pub detected_frequencies: Vec<String>,
    pub detected_peripherals: Vec<String>,
    pub version_identifiers: Vec<String>,
    pub all_discovered_keywords: Vec<(usize, Address, String)>,
}

const AUDIT_KEYWORDS: &[&str] = &[
    "XL400", "XL1200", "UX400", "UX1200", "MACIVORY-1&2", "MACIVORY-3",
    "MacIvory", "MB400", "NXP1000", "ALPHA-VLM",
    "80MHz", "100MHz", "80MHZ",
    "WD33C93", "ISO9660", "CD-ROM", "DISK-CONTROLLER",
    "339.0", "329.22",
];

/// Perform platform audit on a ROM image.
pub fn audit_rom(rom: &RomImage) -> PlatformAuditReport {
    let words = rom.words();
    let mut detected_platforms = Vec::new();
    let mut detected_frequencies = Vec::new();
    let mut detected_peripherals = Vec::new();
    let mut version_identifiers = Vec::new();
    let mut all_discovered_keywords = Vec::new();

    // Extract ASCII strings across all words
    let mut raw_bytes = Vec::with_capacity(words.len() * 4);
    for w in words {
        raw_bytes.extend_from_slice(&w.data().to_be_bytes());
    }

    let ascii_text: String = raw_bytes
        .iter()
        .map(|&b| if (32..=126).contains(&b) { b as char } else { ' ' })
        .collect();

    for &kw in AUDIT_KEYWORDS {
        if let Some(pos) = ascii_text.find(kw) {
            let word_idx = pos / 4;
            let addr = Address::BOOT_ROM_START + (word_idx as u32);
            all_discovered_keywords.push((word_idx, addr, kw.to_string()));

            match kw {
                "XL400" | "XL1200" | "UX400" | "UX1200" | "MACIVORY-1&2" | "MACIVORY-3"
                | "MacIvory" | "MB400" | "NXP1000" | "ALPHA-VLM" => {
                    if !detected_platforms.contains(&kw.to_string()) {
                        detected_platforms.push(kw.to_string());
                    }
                }
                "80MHz" | "100MHz" | "80MHZ" => {
                    if !detected_frequencies.contains(&kw.to_string()) {
                        detected_frequencies.push(kw.to_string());
                    }
                }
                "WD33C93" | "ISO9660" | "CD-ROM" | "DISK-CONTROLLER" => {
                    if !detected_peripherals.contains(&kw.to_string()) {
                        detected_peripherals.push(kw.to_string());
                    }
                }
                "339.0" | "329.22" => {
                    if !version_identifiers.contains(&kw.to_string()) {
                        version_identifiers.push(kw.to_string());
                    }
                }
                _ => {}
            }
        }
    }

    let reset_word = rom.read_reset_vector().unwrap_or_default();
    let raw_data = reset_word.data();
    let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) as u32;
    let reset_target = Address::BOOT_ROM_START + target_idx;

    PlatformAuditReport {
        total_words: rom.word_count(),
        reset_pc: Address::RESET_PC,
        reset_target,
        detected_platforms,
        detected_frequencies,
        detected_peripherals,
        version_identifiers,
        all_discovered_keywords,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_audit_fep330_rom() {
        let path = "ivory-fep-roms/fep330/rom.dump";
        if !std::path::Path::new(path).exists() {
            return;
        }

        let rom = RomImage::from_dump_file(path).expect("load rom.dump");
        let audit = audit_rom(&rom);

        assert_eq!(audit.total_words, 26214);
        assert_eq!(audit.reset_pc, Address(0o777400100));

        assert!(audit.detected_platforms.contains(&"XL1200".to_string()));
        assert!(audit.detected_platforms.contains(&"XL400".to_string()));
        assert!(audit.detected_platforms.contains(&"UX1200".to_string()));
        assert!(audit.detected_platforms.contains(&"UX400".to_string()));
        assert!(audit.detected_platforms.contains(&"MacIvory".to_string()));
        assert!(audit.detected_platforms.contains(&"MB400".to_string()));
        assert!(audit.detected_platforms.contains(&"NXP1000".to_string()));
        assert!(audit.detected_platforms.contains(&"ALPHA-VLM".to_string()));

        assert!(audit.detected_frequencies.contains(&"80MHz".to_string()));
        assert!(audit.detected_frequencies.contains(&"100MHz".to_string()));

        assert!(audit.detected_peripherals.contains(&"WD33C93".to_string()));
        assert!(audit.version_identifiers.contains(&"339.0".to_string()));
    }
}

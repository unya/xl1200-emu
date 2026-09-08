//! Canonical Ivory internal register definitions and address mapping.
//!
//! Ground truth derived from Symbolics Genera 8.3 sources:
//! `i-sys/sysdf1.lisp` (`DEFINE-INTERNAL-REGISTERS`) and
//! `i-compiler/i-sysdef-support.lisp` (`*INTERNAL-READABLE-REGISTER-MAP*`,
//! `*INTERNAL-WRITABLE-REGISTER-MAP*`).

/// Lookup human-readable internal register name by 10-bit address and access mode.
pub fn get_register_name(address: u16, is_write: bool) -> Option<&'static str> {
    if address >= 0o1000 {
        // Scratchpad registers (shared read/write, base #o1000)
        let idx = address - 0o1000;
        return match idx {
            0 => Some("%REGISTER-TOS"),
            1 => Some("%REGISTER-EVENT-COUNT"),
            2 => Some("%REGISTER-BINDING-STACK-POINTER"),
            3 => Some("%REGISTER-CATCH-BLOCK-LIST"),
            4 => Some("%REGISTER-CONTROL-STACK-LIMIT"),
            5 => Some("%REGISTER-CONTROL-STACK-EXTRA-LIMIT"),
            6 => Some("%REGISTER-BINDING-STACK-LIMIT"),
            7 => Some("%REGISTER-PHT-BASE"),
            8 => Some("%REGISTER-PHT-MASK"),
            9 => Some("%REGISTER-COUNT-MAP-RELOADS"),
            10 => Some("%REGISTER-LIST-CACHE-AREA"),
            11 => Some("%REGISTER-LIST-CACHE-ADDRESS"),
            12 => Some("%REGISTER-LIST-CACHE-LENGTH"),
            13 => Some("%REGISTER-STRUCTURE-CACHE-AREA"),
            14 => Some("%REGISTER-STRUCTURE-CACHE-ADDRESS"),
            15 => Some("%REGISTER-STRUCTURE-CACHE-LENGTH"),
            16 => Some("%REGISTER-DYNAMIC-BINDING-CACHE-BASE"),
            17 => Some("%REGISTER-DYNAMIC-BINDING-CACHE-MASK"),
            18 => Some("%REGISTER-CHOICE-POINTER"),
            19 => Some("%REGISTER-STRUCTURE-STACK-CHOICE-POINTER"),
            20 => Some("%REGISTER-FEP-MODE-TRAP-VECTOR-ADDRESS"),
            22 => Some("%REGISTER-MAPPING-TABLE-CACHE"),
            23 => Some("%REGISTER-MAPPING-TABLE-LENGTH"),
            24 => Some("%REGISTER-STACK-FRAME-MAXIMUM-SIZE"),
            25 => Some("%REGISTER-STACK-CACHE-DUMP-QUANTUM"),
            30 => Some("%REGISTER-CONSTANT-NIL"),
            31 => Some("%REGISTER-CONSTANT-T"),
            _ => None,
        };
    }

    // External registers (base 0)
    let block = (address >> 7) & 0x3;
    let base_reg = address & 0x7F;

    if is_write {
        match base_reg {
            0 => Some("%REGISTER-EA-REG"),
            1 => Some("%REGISTER-FP"),
            2 => Some("%REGISTER-LP"),
            3 => Some("%REGISTER-D.SP"),
            5 => Some("%REGISTER-STACK-CACHE-LOWER-BOUND"),
            6 => match block {
                0 => Some("%REGISTER-BAR-0"),
                1 => Some("%REGISTER-BAR-1"),
                2 => Some("%REGISTER-BAR-2"),
                _ => Some("%REGISTER-BAR-3"),
            },
            8 => Some("%REGISTER-I.PC"),
            10 => Some("%REGISTER-CONTINUATION"),
            11 => Some("%REGISTER-ALU-AND-ROTATE-CONTROL"),
            12 => Some("%REGISTER-CONTROL-REGISTER"),
            14 => Some("%REGISTER-EPHEMERAL-OLDSPACE-REGISTER"),
            15 => Some("%REGISTER-ZONE-OLDSPACE-REGISTER"),
            17 => Some("%REGISTER-FP-COPROCESSOR-PRESENT"),
            19 => Some("%REGISTER-PREEMPT-REGISTER"),
            20 => Some("%REGISTER-ICACHE-CONTROL"),
            21 => Some("%REGISTER-PREFETCHER-CONTROL"),
            22 => Some("%REGISTER-MAP-CACHE-CONTROL"),
            23 => Some("%REGISTER-MEMORY-CONTROL"),
            26 => match block {
                0 => Some("%REGISTER-INVALIDATE-MAP-0"),
                1 => Some("%REGISTER-INVALIDATE-MAP-1"),
                2 => Some("%REGISTER-INVALIDATE-MAP-2"),
                _ => Some("%REGISTER-INVALIDATE-MAP-3"),
            },
            28 => Some("%REGISTER-STACK-CACHE-OVERFLOW-LIMIT"),
            31 => Some("%REGISTER-ADDRESS-MASK"),
            33 => Some("%REGISTER-LEXICAL-VARIABLE"),
            36 => Some("%REGISTER-MEMORY-DATA"),
            37 => Some("%REGISTER-DATA-PINS"),
            38 => Some("%REGISTER-EXTENSION-REGISTER"),
            40 => Some("%REGISTER-ARRAY-HEADER-LENGTH"),
            _ => None,
        }
    } else {
        match base_reg {
            0 => Some("%REGISTER-EA"),
            1 => Some("%REGISTER-FP"),
            2 => Some("%REGISTER-LP"),
            3 => Some("%REGISTER-E.SP"),
            4 => Some("%REGISTER-C.MACRO-SP"),
            5 => Some("%REGISTER-STACK-CACHE-LOWER-BOUND"),
            6 => match block {
                0 => Some("%REGISTER-BAR-0"),
                1 => Some("%REGISTER-BAR-1"),
                2 => Some("%REGISTER-BAR-2"),
                _ => Some("%REGISTER-BAR-3"),
            },
            7 => match block {
                0 => Some("%REGISTER-PHT-HASH-0"),
                1 => Some("%REGISTER-PHT-HASH-1"),
                2 => Some("%REGISTER-PHT-HASH-2"),
                _ => Some("%REGISTER-PHT-HASH-3"),
            },
            8 => Some("%REGISTER-E.PC"),
            9 => Some("%REGISTER-D.PC"),
            10 => Some("%REGISTER-CONTINUATION"),
            11 => Some("%REGISTER-ALU-AND-ROTATE-CONTROL"),
            12 => Some("%REGISTER-CONTROL-REGISTER"),
            13 => Some("%REGISTER-CR.ARGUMENT-SIZE"),
            14 => Some("%REGISTER-EPHEMERAL-OLDSPACE-REGISTER"),
            15 => Some("%REGISTER-ZONE-OLDSPACE-REGISTER"),
            16 => Some("%REGISTER-CHIP-REVISION"),
            17 => Some("%REGISTER-FP-COPROCESSOR-PRESENT"),
            18 => Some("%REGISTER-MICROCODE-RETURN-ADDRESS"),
            19 => Some("%REGISTER-PREEMPT-REGISTER"),
            20 => Some("%REGISTER-ICACHE-CONTROL"),
            21 => Some("%REGISTER-PREFETCHER-CONTROL"),
            22 => Some("%REGISTER-MAP-CACHE-CONTROL"),
            23 => Some("%REGISTER-MEMORY-CONTROL"),
            24 => Some("%REGISTER-ECC-LOG"),
            25 => Some("%REGISTER-ECC-LOG-ADDRESS"),
            28 => Some("%REGISTER-STACK-CACHE-OVERFLOW-LIMIT"),
            29 => Some("%REGISTER-UCODE-ROM-CONTENTS"),
            31 => Some("%REGISTER-ADDRESS-MASK"),
            32 => Some("%REGISTER-ENTRY-MAXIMUM-ARGUMENTS"),
            33 => Some("%REGISTER-LEXICAL-VARIABLE"),
            34 => Some("%REGISTER-INSTRUCTION"),
            36 => Some("%REGISTER-MEMORY-DATA"),
            37 => Some("%REGISTER-DATA-PINS"),
            38 => Some("%REGISTER-EXTENSION-REGISTER"),
            39 => Some("%REGISTER-MICROSECOND-CLOCK"),
            40 => Some("%REGISTER-ARRAY-HEADER-LENGTH"),
            _ => None,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_register_lookup() {
        assert_eq!(get_register_name(0o1000, false), Some("%REGISTER-TOS"));
        assert_eq!(get_register_name(0o1000, true), Some("%REGISTER-TOS"));
        assert_eq!(get_register_name(0o1001, false), Some("%REGISTER-EVENT-COUNT"));
        assert_eq!(get_register_name(0o1037, false), Some("%REGISTER-CONSTANT-T"));

        // External readable
        assert_eq!(get_register_name(12, false), Some("%REGISTER-CONTROL-REGISTER"));
        assert_eq!(get_register_name(16, false), Some("%REGISTER-CHIP-REVISION"));
        assert_eq!(get_register_name(39, false), Some("%REGISTER-MICROSECOND-CLOCK"));

        // External writable
        assert_eq!(get_register_name(8, true), Some("%REGISTER-I.PC"));
        assert_eq!(get_register_name(12, true), Some("%REGISTER-CONTROL-REGISTER"));
    }
}

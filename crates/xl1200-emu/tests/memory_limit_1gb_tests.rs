//! Integration tests verifying that host memory is limited to 8MW and max 1GB.

use ivory_core::types::{CdrCode, DataType, Word};
use xl1200_emu::bus::{
    PhysicalMemory, CHUNK_WORDS, MAX_8MW_CHUNKS, PHYSICAL_MEMORY_WORDS,
};

#[test]
fn test_physical_memory_initial_footprint_is_tiny() {
    let mem = PhysicalMemory::new();

    // The directory has 4096 entries (32 KiB)
    assert_eq!(mem.allocated_chunks(), 0);
    assert_eq!(mem.len(), 0);
    assert!(mem.is_empty());

    // Allocated bytes for directory should be roughly 32 KiB
    let initial_bytes = mem.allocated_bytes();
    assert!(
        initial_bytes <= 64 * 1024,
        "Initial footprint must be <= 64 KiB, was {} bytes",
        initial_bytes
    );
    assert_eq!(mem.capacity_words(), PHYSICAL_MEMORY_WORDS);
}

#[test]
fn test_physical_memory_on_demand_chunk_allocation() {
    let mut mem = PhysicalMemory::new();

    // Write a word in chunk 0 (PMA 0x100)
    let w1 = Word::new(CdrCode::Next, DataType::Fixnum, 42);
    mem.write_word(0x100, w1);
    assert_eq!(mem.allocated_chunks(), 1);
    assert_eq!(mem.read_word(0x100), w1);

    // Reading unallocated chunk returns Word::NULL without allocating
    assert_eq!(mem.read_word(0x0020_0000), Word::NULL);
    assert_eq!(mem.allocated_chunks(), 1);

    // Write a word in chunk 32 (PMA 0x0020_0000 = 32 * 65536)
    let w2 = Word::new(CdrCode::Normal, DataType::Symbol, 999);
    mem.write_word(0x0020_0000, w2);
    assert_eq!(mem.allocated_chunks(), 2);
    assert_eq!(mem.read_word(0x0020_0000), w2);

    // Clear drops all allocated chunks
    mem.clear();
    assert_eq!(mem.allocated_chunks(), 0);
    assert_eq!(mem.len(), 0);
    assert_eq!(mem.read_word(0x100), Word::NULL);
}

#[test]
fn test_physical_memory_8mw_allocation_boundary() {
    let mut mem = PhysicalMemory::new();

    // Allocate up to MAX_8MW_CHUNKS (128 chunks = 8 MegaWords = 64 MiB)
    for i in 0..MAX_8MW_CHUNKS {
        let pma = (i * CHUNK_WORDS) as u32;
        mem.write_word(pma, Word::new(CdrCode::Next, DataType::Fixnum, i as u32));
    }
    assert_eq!(mem.allocated_chunks(), MAX_8MW_CHUNKS);

    // Host memory for full 8MW should be ~64 MiB + 32 KiB, well below 1GB limit!
    let total_bytes = mem.allocated_bytes();
    assert!(
        total_bytes <= 68 * 1024 * 1024,
        "Total 8MW footprint must be <= 68 MiB, was {} bytes",
        total_bytes
    );
    assert!(
        total_bytes < 1024 * 1024 * 1024,
        "Memory must be strictly under 1GB"
    );
}

#[test]
#[should_panic(expected = "Physical memory limit exceeded: 8 MegaWords")]
fn test_physical_memory_exceeding_8mw_ceiling_panics() {
    let mut mem = PhysicalMemory::new();

    // Allocate all 128 chunks (8 MegaWords)
    for i in 0..MAX_8MW_CHUNKS {
        let pma = (i * CHUNK_WORDS) as u32;
        mem.write_word(pma, Word::new(CdrCode::Next, DataType::Fixnum, i as u32));
    }

    // Attempt to allocate chunk 129 (exceeding 8MW) must panic cleanly
    let overflow_pma = (MAX_8MW_CHUNKS * CHUNK_WORDS) as u32;
    mem.write_word(overflow_pma, Word::new(CdrCode::Next, DataType::Fixnum, 999));
}

//! `ivory-disk`: Symbolics Ivory virtual disk formatting, FEP filesystem manipulation, and kernel packaging.

pub mod block;
pub mod dir;
pub mod error;
pub mod fepfs;
pub mod fs;
pub mod geometry;
pub mod ilod;
pub mod kernel;
pub mod label;
pub mod verify;

pub use fepfs::{bswap32_slice, FepExtent, FepdEntry, FepfBlock, Fepfs, FepfsError, FepfsFileInfo, LablBlock};
pub use ilod::{
    detect_ilod_endianness, unpack_ilod_page, IlodHeader, IlodMapEntry, IlodWorld,
    NEW_WORLD_HEADER_COOKIE_BE, NEW_WORLD_HEADER_COOKIE_LE,
};
pub use block::{FepBlock, FepBlockHeader, BLOCK_SIZE, CHECKWORD_A, CHECKWORD_B, FEPF_MAGIC, PAYLOAD_SIZE};
pub use dir::{
    coalesce_extents, DataMapExtent, DirError, FepDirEntry, FepFileEntry, FEP_BLOCK_DATA_SIZE,
    FEP_DIR_ENTRY_SIZE, FEP_PAGE_SIZE, FLAG_BOOTABLE, FLAG_CONTIGUOUS, FLAG_DELETED, FLAG_LOCKED,
    FLAG_SYSTEM,
};
pub use error::DiskError;
pub use fs::{FepFilesystem, FreePagesBitmap, FsError, BOOT_BOOT_TEXT, HELLO_BOOT_TEXT};
pub use geometry::{
    DiskGeometry, GeometryError, IVORY_PAGE_WORDS_32, IVORY_PAGE_WORDS_40, SECTOR_SIZE_1280,
    SECTOR_SIZE_512,
};
pub use kernel::{
    KernelError, KernelInfo, KernelPackager, IFEP_KERNEL_PAYLOAD_BYTES, IFEP_KERNEL_WORDS,
    KERNEL_COLD_BOOT_ENTRY_ADDR, KERNEL_COLD_BOOT_WORD_INDEX,
};
pub use label::{
    DiskLabel, LabelError, DEFAULT_CREATOR, DEFAULT_KERNEL_PATH, DEFAULT_PACK_NAME, LABEL_MAGIC,
    LABEL_SIZE_BYTES,
};
pub use verify::{DiskVerifier, VerificationError, VerificationReport};

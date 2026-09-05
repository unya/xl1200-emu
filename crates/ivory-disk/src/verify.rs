//! 7-tier FEP filesystem self-audit and verification engine (`DiskVerifier`).

use crate::block::{CHECKWORD_A, CHECKWORD_B, FEPF_MAGIC, BLOCK_SIZE};
use crate::dir::{FepFileEntry, FEP_BLOCK_DATA_SIZE};
use crate::fs::FreePagesBitmap;
use byteorder::{BigEndian, ByteOrder};
use crate::kernel::{
    IFEP_KERNEL_PAYLOAD_BYTES, KERNEL_COLD_BOOT_WORD_INDEX,
};
use crate::label::{DiskLabel, LABEL_MAGIC};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::Path;
use thiserror::Error;

#[derive(Error, Debug, Clone, PartialEq, Eq)]
pub enum VerificationError {
    #[error("I/O error during verification: {0}")]
    Io(String),

    #[error("Invalid Disk Label magic: expected \"LABL\", found {0:?}")]
    InvalidLabelMagic([u8; 4]),

    #[error("Disk size mismatch: image file is {file_size} bytes, but label defines {expected_size} bytes")]
    GeometryMismatch { file_size: u64, expected_size: u64 },

    #[error("Extent out of bounds: file '{file}' extent [{start}..{end}) exceeds total pages {total_pages}")]
    OutOfBoundsExtent {
        file: String,
        start: u32,
        end: u32,
        total_pages: u32,
    },

    #[error("Extent overlap detected at DPN {dpn}: claimed by '{file_a}' and '{file_b}'")]
    ExtentOverlap {
        dpn: u32,
        file_a: String,
        file_b: String,
    },

    #[error("Block header corruption at DPN {dpn}: magic is not \"FEPF\"")]
    InvalidBlockMagic { dpn: u32 },

    #[error("Checkword mismatch at DPN {dpn}: checkword_a=0x{cw_a:08X} (expected 0x{CHECKWORD_A:08X}), checkword_b=0x{cw_b:08X} (expected 0x{CHECKWORD_B:08X})")]
    CheckwordMismatch { dpn: u32, cw_a: u32, cw_b: u32 },

    #[error("Sequence number mismatch at DPN {dpn}: block has {block_seq}, file '{file}' expects {file_seq}")]
    SequenceMismatch {
        dpn: u32,
        block_seq: u32,
        file_seq: u32,
        file: String,
    },

    #[error("Block index mismatch at DPN {dpn}: block has index {block_idx}, expected {expected_idx}")]
    BlockIndexMismatch {
        dpn: u32,
        block_idx: u32,
        expected_idx: u32,
    },

    #[error("Free pages bitmap inconsistency at DPN {dpn}: allocated={allocated}, bitmap_used={bitmap_used}")]
    BitmapInconsistency {
        dpn: u32,
        allocated: bool,
        bitmap_used: bool,
    },

    #[error("Boot kernel '{path}' not found in directory")]
    KernelNotFound { path: String },

    #[error("Boot kernel validation failed: {0}")]
    KernelInvalid(String),
}

impl From<std::io::Error> for VerificationError {
    fn from(e: std::io::Error) -> Self {
        VerificationError::Io(e.to_string())
    }
}

#[derive(Debug, Default)]
pub struct VerificationReport {
    pub total_pages: u32,
    pub verified_files: usize,
    pub verified_blocks: usize,
    pub errors: Vec<VerificationError>,
    pub warnings: Vec<String>,
    pub kernel_bootable: bool,
}

impl VerificationReport {
    pub fn is_ok(&self) -> bool {
        self.errors.is_empty()
    }

    pub fn print_summary(&self) {
        println!("\n{:=<68}", "");
        println!("              FEP FILESYSTEM VERIFICATION REPORT");
        println!("{:=<68}", "");
        println!("Total Pages Audited:    {}", self.total_pages);
        println!("Files Audited:          {}", self.verified_files);
        println!("Block Headers Checked:  {}", self.verified_blocks);
        println!(
            "Kernel Bootable:        {}",
            if self.kernel_bootable {
                "YES (0o777550473)"
            } else {
                "NO"
            }
        );
        println!(
            "Status:                 {}",
            if self.is_ok() {
                "PASSED (0 errors)"
            } else {
                "FAILED"
            }
        );
        println!("{:-<68}", "");

        for w in &self.warnings {
            println!("  [!] WARNING: {w}");
        }
        for e in &self.errors {
            println!("  [X] ERROR: {e}");
        }
        println!("{:=<68}\n", "");
    }
}

pub struct DiskVerifier;

impl DiskVerifier {
    /// Verify an on-disk image file.
    pub fn verify_image<P: AsRef<Path>>(
        path: P,
        verbose: bool,
    ) -> Result<VerificationReport, VerificationError> {
        let mut file = File::open(path)?;
        Self::verify_device(&mut file, verbose)
    }

    /// Verify an open storage stream.
    pub fn verify_device<T: Read + Seek>(
        device: &mut T,
        verbose: bool,
    ) -> Result<VerificationReport, VerificationError> {
        let mut report = VerificationReport::default();

        let file_len = device.seek(SeekFrom::End(0))?;
        device.seek(SeekFrom::Start(0))?;

        // -------------------------------------------------------------
        // Tier 1: Volume Label & Geometry
        // -------------------------------------------------------------
        let mut label_buf = [0u8; BLOCK_SIZE];
        device.read_exact(&mut label_buf)?;

        if label_buf[0..4] != LABEL_MAGIC {
            let mut magic = [0u8; 4];
            magic.copy_from_slice(&label_buf[0..4]);
            return Err(VerificationError::InvalidLabelMagic(magic));
        }

        let label = DiskLabel::from_bytes(&label_buf)
            .map_err(|e| VerificationError::KernelInvalid(e.to_string()))?;

        let expected_size = (label.total_pages as u64) * (label.bytes_per_sector as u64);
        if file_len < expected_size {
            report.errors.push(VerificationError::GeometryMismatch {
                file_size: file_len,
                expected_size,
            });
        }
        report.total_pages = label.total_pages;

        // Allocation map to catch overlaps: DPN -> file name
        let mut alloc_map: Vec<Option<String>> = vec![None; label.total_pages as usize];
        alloc_map[0] = Some("DISK-LABEL.FEP.1".to_string());

        // -------------------------------------------------------------
        // Tier 2: Directory Structure
        // -------------------------------------------------------------
        let root_dir_bytes = (label.root_dir_length as usize) * BLOCK_SIZE;
        let mut dir_raw = vec![0u8; root_dir_bytes];
        device.seek(SeekFrom::Start(
            (label.root_dir_start_dpn as u64) * (BLOCK_SIZE as u64),
        ))?;
        device.read_exact(&mut dir_raw)?;

        let mut dir_payload = Vec::with_capacity((label.root_dir_length as usize) * FEP_BLOCK_DATA_SIZE);
        for i in 0..label.root_dir_length as usize {
            let start = i * BLOCK_SIZE;
            let blk = &dir_raw[start..start + BLOCK_SIZE];
            if blk[0..4] != FEPF_MAGIC {
                report.errors.push(VerificationError::InvalidBlockMagic {
                    dpn: label.root_dir_start_dpn + i as u32,
                });
            }
            dir_payload.extend_from_slice(&blk[20..BLOCK_SIZE]);
        }

        let entries = FepFileEntry::parse_directory_table(&dir_payload)
            .map_err(|e| VerificationError::KernelInvalid(e.to_string()))?;

        report.verified_files = entries.len();

        // -------------------------------------------------------------
        // Tier 3 & 4: Extents, Partitions, Block Headers & Checkwords
        // -------------------------------------------------------------
        for entry in &entries {
            let file_name = entry.pathname();
            let mut current_block_idx = 0u32;

            for ext in entry.extents() {
                let start = ext.start_dpn;
                let end = ext.start_dpn + ext.n_blocks;

                if end > label.total_pages || start == 0 {
                    report.errors.push(VerificationError::OutOfBoundsExtent {
                        file: file_name.clone(),
                        start,
                        end,
                        total_pages: label.total_pages,
                    });
                    continue;
                }

                for dpn in start..end {
                    // Overlap check
                    if let Some(ref prev_file) = alloc_map[dpn as usize] {
                        report.errors.push(VerificationError::ExtentOverlap {
                            dpn,
                            file_a: prev_file.clone(),
                            file_b: file_name.clone(),
                        });
                    } else {
                        alloc_map[dpn as usize] = Some(file_name.clone());
                    }

                    // Read block and verify header
                    let mut blk = [0u8; BLOCK_SIZE];
                    device.seek(SeekFrom::Start((dpn as u64) * (BLOCK_SIZE as u64)))?;
                    device.read_exact(&mut blk)?;

                    if blk[0..4] != FEPF_MAGIC {
                        report.errors.push(VerificationError::InvalidBlockMagic { dpn });
                    }

                    let seq = BigEndian::read_u32(&blk[4..8]);
                    let idx = BigEndian::read_u32(&blk[8..12]);
                    let cw_a = BigEndian::read_u32(&blk[12..16]);
                    let cw_b = BigEndian::read_u32(&blk[16..20]);

                    if cw_a != CHECKWORD_A || cw_b != CHECKWORD_B {
                        report.errors.push(VerificationError::CheckwordMismatch {
                            dpn,
                            cw_a,
                            cw_b,
                        });
                    }

                    if seq != entry.sequence_number() {
                        report.errors.push(VerificationError::SequenceMismatch {
                            dpn,
                            block_seq: seq,
                            file_seq: entry.sequence_number(),
                            file: file_name.clone(),
                        });
                    }

                    if idx != current_block_idx {
                        report.errors.push(VerificationError::BlockIndexMismatch {
                            dpn,
                            block_idx: idx,
                            expected_idx: current_block_idx,
                        });
                    }

                    current_block_idx += 1;
                    report.verified_blocks += 1;

                    if verbose {
                        println!(
                            "  DPN {:<6} | File: {:<24} | Block: {:<4} [OK]",
                            dpn, file_name, idx
                        );
                    }
                }
            }
        }

        // -------------------------------------------------------------
        // Tier 5: Free Page Bitmap Consistency
        // -------------------------------------------------------------
        if let Some(free_pages_entry) = entries.iter().find(|e| e.name_str() == "FREE-PAGES") {
            let total_bytes = free_pages_entry.length_in_bytes() as usize;
            let mut bitmap_bytes = Vec::with_capacity(total_bytes);

            for ext in free_pages_entry.extents() {
                for dpn in ext.start_dpn..ext.start_dpn + ext.n_blocks {
                    let mut blk = [0u8; BLOCK_SIZE];
                    device.seek(SeekFrom::Start((dpn as u64) * (BLOCK_SIZE as u64)))?;
                    device.read_exact(&mut blk)?;
                    let remaining = total_bytes.saturating_sub(bitmap_bytes.len());
                    let take = std::cmp::min(FEP_BLOCK_DATA_SIZE, remaining);
                    bitmap_bytes.extend_from_slice(&blk[20..20 + take]);
                }
            }

            let bitmap = FreePagesBitmap::from_bytes(label.total_pages, &bitmap_bytes);
            for dpn in 0..label.total_pages {
                let is_alloc = alloc_map[dpn as usize].is_some();
                let bit_used = bitmap.is_allocated(dpn);
                if is_alloc != bit_used {
                    report.errors.push(VerificationError::BitmapInconsistency {
                        dpn,
                        allocated: is_alloc,
                        bitmap_used: bit_used,
                    });
                }
            }
        } else {
            report.warnings.push("Missing >FREE-PAGES system file".to_string());
        }

        // -------------------------------------------------------------
        // Tier 6: Kernel Bootability
        // -------------------------------------------------------------
        let boot_path = label.kernel_path_str();
        if let Some(kernel_entry) = entries.iter().find(|e| e.matches_path(&boot_path)) {
            if (kernel_entry.length_in_bytes() as usize) < IFEP_KERNEL_PAYLOAD_BYTES {
                report.errors.push(VerificationError::KernelInvalid(format!(
                    "Kernel file '{}' length {} < expected {}",
                    boot_path,
                    kernel_entry.length_in_bytes(),
                    IFEP_KERNEL_PAYLOAD_BYTES
                )));
            } else {
                let first_dpn = kernel_entry.extents()[0].start_dpn;
                let mut first_blk = [0u8; BLOCK_SIZE];
                device.seek(SeekFrom::Start((first_dpn as u64) * (BLOCK_SIZE as u64)))?;
                device.read_exact(&mut first_blk)?;

                if &first_blk[20..30] == b"IFEP promH" {
                    // Check entry vector at word 36,443
                    let entry_byte_offset = KERNEL_COLD_BOOT_WORD_INDEX * 5;
                    let target_blk_idx = (entry_byte_offset / FEP_BLOCK_DATA_SIZE) as u32;
                    let offset_in_blk = entry_byte_offset % FEP_BLOCK_DATA_SIZE;

                    if let Ok(target_dpn) = kernel_entry.block_index_to_dpn(target_blk_idx) {
                        let mut entry_blk = [0u8; BLOCK_SIZE];
                        device.seek(SeekFrom::Start((target_dpn as u64) * (BLOCK_SIZE as u64)))?;
                        device.read_exact(&mut entry_blk)?;

                        let b0 = entry_blk[20 + offset_in_blk];
                        let b1 = entry_blk[20 + offset_in_blk + 1];
                        let tag = entry_blk[20 + offset_in_blk + 2];
                        let b3 = entry_blk[20 + offset_in_blk + 3];
                        let b4 = entry_blk[20 + offset_in_blk + 4];
                        let word_data = ((b0 as u32) << 24)
                            | ((b1 as u32) << 16)
                            | ((b3 as u32) << 8)
                            | (b4 as u32);

                        if word_data != 0 || tag != 0 {
                            report.kernel_bootable = true;
                        } else {
                            report.errors.push(VerificationError::KernelInvalid(
                                "Cold boot entry vector contains all zeroes".to_string(),
                            ));
                        }
                    } else {
                        report.errors.push(VerificationError::KernelInvalid(
                            "Cannot resolve block index for cold boot entry vector".to_string(),
                        ));
                    }
                } else {
                    report.errors.push(VerificationError::KernelInvalid(
                        "Kernel first block does not contain \"IFEP promH\" header".to_string(),
                    ));
                }
            }
        } else {
            report.warnings.push(format!(
                "Boot kernel path '{}' not present in root directory",
                boot_path
            ));
        }

        // -------------------------------------------------------------
        // Tier 7: Stream Readability
        // -------------------------------------------------------------
        for entry in &entries {
            if entry.type_str() == "BOOT" {
                let mut data = Vec::with_capacity(entry.length_in_bytes() as usize);
                for ext in entry.extents() {
                    for dpn in ext.start_dpn..ext.start_dpn + ext.n_blocks {
                        let mut blk = [0u8; BLOCK_SIZE];
                        device.seek(SeekFrom::Start((dpn as u64) * (BLOCK_SIZE as u64)))?;
                        device.read_exact(&mut blk)?;
                        let remaining = (entry.length_in_bytes() as usize).saturating_sub(data.len());
                        let take = std::cmp::min(FEP_BLOCK_DATA_SIZE, remaining);
                        data.extend_from_slice(&blk[20..20 + take]);
                    }
                }
                if std::str::from_utf8(&data).is_err() {
                    report.warnings.push(format!(
                        "Boot script '{}' contains non-UTF-8 bytes",
                        entry.pathname()
                    ));
                }
            }
        }

        Ok(report)
    }
}

//! Physical and logical disk geometry calculations for Symbolics Ivory disks.

use thiserror::Error;

/// Fundamental Ivory Page and Sector dimensions.
pub const IVORY_PAGE_WORDS_40: usize = 256;
pub const IVORY_PAGE_WORDS_32: usize = 320;
pub const SECTOR_SIZE_1280: u32 = 1280;
pub const SECTOR_SIZE_512: u32 = 512;
pub const SECTOR_SIZE_DEFAULT: u32 = SECTOR_SIZE_1280;
pub const BYTES_PER_IVORY_WORD: usize = 5;
pub const BITS_PER_IVORY_PAGE: usize = 10_240;

/// Errors arising from geometry translations and boundary checks.
#[derive(Error, Debug, Clone, PartialEq, Eq)]
pub enum GeometryError {
    #[error("DPN {dpn} exceeds disk capacity (total pages: {total_pages})")]
    DpnOutOfBounds { dpn: u32, total_pages: u32 },

    #[error("Byte offset {offset} is not aligned to Ivory page boundary (1280 bytes)")]
    UnalignedByteOffset { offset: u64 },

    #[error("Invalid sector size {0}: must be 1280 (native) or 512 (mapped)")]
    InvalidSectorSize(u32),

    #[error("CHS ({cyl}, {head}, {sector}) exceeds limits ({max_cyl}, {max_head}, {max_sec})")]
    ChsOutOfBounds {
        cyl: u32,
        head: u32,
        sector: u32,
        max_cyl: u32,
        max_head: u32,
        max_sec: u32,
    },

    #[error("Invalid disk dimensions: {0}")]
    InvalidDimensions(String),
}

/// Disk geometry definition holding physical and logical dimensions.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DiskGeometry {
    pub cylinders: u32,
    pub heads: u32,
    pub sectors_per_track: u32,
    pub bytes_per_sector: u32,
}

impl DiskGeometry {
    /// Construct a new DiskGeometry with validation.
    pub fn new(
        cylinders: u32,
        heads: u32,
        sectors_per_track: u32,
        bytes_per_sector: u32,
    ) -> Result<Self, GeometryError> {
        if cylinders == 0 || heads == 0 || sectors_per_track == 0 {
            return Err(GeometryError::InvalidDimensions(
                "Cylinders, heads, and sectors_per_track must be non-zero".to_string(),
            ));
        }
        if bytes_per_sector != SECTOR_SIZE_1280 && bytes_per_sector != SECTOR_SIZE_512 {
            return Err(GeometryError::InvalidSectorSize(bytes_per_sector));
        }
        Ok(Self {
            cylinders,
            heads,
            sectors_per_track,
            bytes_per_sector,
        })
    }

    /// Construct standard 500 MB pack geometry (800 cyl, 16 heads, 32 spt, 1280 bps = 409,600 pages).
    pub fn preset_500mb() -> Self {
        Self {
            cylinders: 800,
            heads: 16,
            sectors_per_track: 32,
            bytes_per_sector: SECTOR_SIZE_1280,
        }
    }

    /// Construct standard 1 GB pack geometry (1600 cyl, 16 heads, 32 spt, 1280 bps = 819,200 pages).
    pub fn preset_1gb() -> Self {
        Self {
            cylinders: 1600,
            heads: 16,
            sectors_per_track: 32,
            bytes_per_sector: SECTOR_SIZE_1280,
        }
    }

    /// Construct standard 2 GB pack geometry (3200 cyl, 16 heads, 32 spt, 1280 bps = 1,638,400 pages).
    pub fn preset_2gb() -> Self {
        Self {
            cylinders: 3200,
            heads: 16,
            sectors_per_track: 32,
            bytes_per_sector: SECTOR_SIZE_1280,
        }
    }

    /// Compute geometry for an arbitrary disk size in megabytes.
    pub fn from_size_mb(size_mb: u64, bytes_per_sector: u32) -> Result<Self, GeometryError> {
        if size_mb == 0 {
            return Err(GeometryError::InvalidDimensions("Disk size must be > 0 MB".to_string()));
        }
        if bytes_per_sector != SECTOR_SIZE_1280 && bytes_per_sector != SECTOR_SIZE_512 {
            return Err(GeometryError::InvalidSectorSize(bytes_per_sector));
        }

        let total_bytes = size_mb * 1024 * 1024;
        let total_pages = (total_bytes / (SECTOR_SIZE_1280 as u64)) as u32;

        let heads = 16;
        let sectors_per_track = 32;
        let sectors_per_cyl = heads * sectors_per_track; // 512
        let cylinders = total_pages.div_ceil(sectors_per_cyl);

        Ok(Self {
            cylinders,
            heads,
            sectors_per_track,
            bytes_per_sector,
        })
    }

    /// Number of sectors per cylinder.
    #[inline]
    pub fn sectors_per_cylinder(&self) -> u32 {
        self.heads * self.sectors_per_track
    }

    /// Total Ivory pages (DPNs) represented by this geometry.
    #[inline]
    pub fn total_pages(&self) -> u32 {
        self.cylinders * self.sectors_per_cylinder()
    }

    /// Total storage size of the disk image in raw bytes.
    #[inline]
    pub fn total_bytes(&self) -> u64 {
        (self.total_pages() as u64) * (self.bytes_per_sector as u64)
    }

    /// Translate DPN into byte offset within the disk image.
    pub fn dpn_to_byte_offset(&self, dpn: u32) -> Result<u64, GeometryError> {
        let total = self.total_pages();
        if dpn >= total {
            return Err(GeometryError::DpnOutOfBounds {
                dpn,
                total_pages: total,
            });
        }
        // In both native (1280) and mapped (512) modes, logical Ivory pages span 1280 bytes.
        Ok((dpn as u64) * (SECTOR_SIZE_1280 as u64))
    }

    /// Translate raw byte offset back to DPN.
    pub fn byte_offset_to_dpn(&self, offset: u64) -> Result<u32, GeometryError> {
        if !offset.is_multiple_of(SECTOR_SIZE_1280 as u64) {
            return Err(GeometryError::UnalignedByteOffset { offset });
        }
        let dpn = (offset / (SECTOR_SIZE_1280 as u64)) as u32;
        let total = self.total_pages();
        if dpn >= total {
            return Err(GeometryError::DpnOutOfBounds {
                dpn,
                total_pages: total,
            });
        }
        Ok(dpn)
    }

    /// Translate DPN to physical controller LBA.
    pub fn dpn_to_lba(&self, dpn: u32) -> Result<u64, GeometryError> {
        let total = self.total_pages();
        if dpn >= total {
            return Err(GeometryError::DpnOutOfBounds {
                dpn,
                total_pages: total,
            });
        }
        if self.bytes_per_sector == SECTOR_SIZE_1280 {
            Ok(dpn as u64)
        } else {
            // 512-byte sectors: 2 pages = 5 sectors.
            Ok(((dpn as u64) * 5) / 2)
        }
    }

    /// Translate controller LBA to DPN.
    pub fn lba_to_dpn(&self, lba: u64) -> Result<u32, GeometryError> {
        if self.bytes_per_sector == SECTOR_SIZE_1280 {
            let dpn = lba as u32;
            let total = self.total_pages();
            if dpn >= total {
                return Err(GeometryError::DpnOutOfBounds {
                    dpn,
                    total_pages: total,
                });
            }
            Ok(dpn)
        } else {
            let dpn = ((lba * 2) / 5) as u32;
            let total = self.total_pages();
            if dpn >= total {
                return Err(GeometryError::DpnOutOfBounds {
                    dpn,
                    total_pages: total,
                });
            }
            Ok(dpn)
        }
    }

    /// Translate DPN into Cylinder, Head, Sector tuple.
    pub fn dpn_to_chs(&self, dpn: u32) -> Result<(u32, u32, u32), GeometryError> {
        let total = self.total_pages();
        if dpn >= total {
            return Err(GeometryError::DpnOutOfBounds {
                dpn,
                total_pages: total,
            });
        }
        let spc = self.sectors_per_cylinder();
        let cyl = dpn / spc;
        let rem = dpn % spc;
        let head = rem / self.sectors_per_track;
        let sec = rem % self.sectors_per_track;
        Ok((cyl, head, sec))
    }

    /// Translate Cylinder, Head, Sector tuple to DPN.
    pub fn chs_to_dpn(&self, cyl: u32, head: u32, sec: u32) -> Result<u32, GeometryError> {
        if cyl >= self.cylinders || head >= self.heads || sec >= self.sectors_per_track {
            return Err(GeometryError::ChsOutOfBounds {
                cyl,
                head,
                sector: sec,
                max_cyl: self.cylinders,
                max_head: self.heads,
                max_sec: self.sectors_per_track,
            });
        }
        let dpn = (cyl * self.heads + head) * self.sectors_per_track + sec;
        Ok(dpn)
    }

    /// Calculate total Ivory pages required to store N 40-bit words.
    #[inline]
    pub fn words_to_pages(words: usize) -> usize {
        words.div_ceil(IVORY_PAGE_WORDS_40)
    }

    /// Calculate total Ivory pages required to store N bytes.
    #[inline]
    pub fn bytes_to_pages(bytes: usize) -> usize {
        bytes.div_ceil(SECTOR_SIZE_1280 as usize)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_geometry_presets() {
        let g500 = DiskGeometry::preset_500mb();
        assert_eq!(g500.cylinders, 800);
        assert_eq!(g500.heads, 16);
        assert_eq!(g500.sectors_per_track, 32);
        assert_eq!(g500.bytes_per_sector, 1280);
        assert_eq!(g500.sectors_per_cylinder(), 512);
        assert_eq!(g500.total_pages(), 409_600);
        assert_eq!(g500.total_bytes(), 409_600 * 1280);

        let g1g = DiskGeometry::preset_1gb();
        assert_eq!(g1g.total_pages(), 819_200);

        let g2g = DiskGeometry::preset_2gb();
        assert_eq!(g2g.total_pages(), 1_638_400);
    }

    #[test]
    fn test_geometry_from_size_mb() {
        let g = DiskGeometry::from_size_mb(500, 1280).unwrap();
        assert_eq!(g.heads, 16);
        assert_eq!(g.sectors_per_track, 32);
        assert!(g.total_bytes() >= 500 * 1024 * 1024);

        assert!(DiskGeometry::from_size_mb(0, 1280).is_err());
        assert!(DiskGeometry::from_size_mb(100, 1024).is_err());
    }

    #[test]
    fn test_dpn_byte_offset_roundtrip() {
        let g = DiskGeometry::preset_500mb();
        let offset = g.dpn_to_byte_offset(100).unwrap();
        assert_eq!(offset, 100 * 1280);
        assert_eq!(g.byte_offset_to_dpn(offset).unwrap(), 100);

        // Out of bounds
        assert!(g.dpn_to_byte_offset(409_600).is_err());
        assert!(g.byte_offset_to_dpn(409_600 * 1280).is_err());

        // Unaligned offset
        assert!(g.byte_offset_to_dpn(1281).is_err());
    }

    #[test]
    fn test_lba_conversion() {
        let g1280 = DiskGeometry::preset_500mb();
        assert_eq!(g1280.dpn_to_lba(42).unwrap(), 42);
        assert_eq!(g1280.lba_to_dpn(42).unwrap(), 42);

        let g512 = DiskGeometry::new(800, 16, 32, 512).unwrap();
        // 2 pages = 5 sectors of 512
        assert_eq!(g512.dpn_to_lba(0).unwrap(), 0);
        assert_eq!(g512.dpn_to_lba(2).unwrap(), 5);
        assert_eq!(g512.lba_to_dpn(5).unwrap(), 2);
    }

    #[test]
    fn test_chs_roundtrip() {
        let g = DiskGeometry::preset_500mb();
        let dpn = 12345;
        let (cyl, head, sec) = g.dpn_to_chs(dpn).unwrap();
        let reconstructed = g.chs_to_dpn(cyl, head, sec).unwrap();
        assert_eq!(dpn, reconstructed);

        assert!(g.chs_to_dpn(800, 0, 0).is_err());
        assert!(g.chs_to_dpn(0, 16, 0).is_err());
        assert!(g.chs_to_dpn(0, 0, 32).is_err());
    }

    #[test]
    fn test_words_and_bytes_to_pages() {
        assert_eq!(DiskGeometry::words_to_pages(0), 0);
        assert_eq!(DiskGeometry::words_to_pages(256), 1);
        assert_eq!(DiskGeometry::words_to_pages(257), 2);

        assert_eq!(DiskGeometry::bytes_to_pages(0), 0);
        assert_eq!(DiskGeometry::bytes_to_pages(1280), 1);
        assert_eq!(DiskGeometry::bytes_to_pages(1281), 2);
    }
}

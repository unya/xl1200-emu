//! `ivory-rom`: Symbolics Ivory boot ROM loading and format decoders.

pub mod image;
pub mod srec;

pub use image::{RomError, RomImage};
pub use srec::{SRecord, SRecordError};

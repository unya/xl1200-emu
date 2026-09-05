//! Unified error types for `ivory-disk`.

use crate::block::BlockError;
use crate::dir::DirError;
use crate::fs::FsError;
use crate::geometry::GeometryError;
use crate::kernel::KernelError;
use crate::label::LabelError;
use crate::verify::VerificationError;
use thiserror::Error;

/// Top-level unified error type across the `ivory-disk` crate.
#[derive(Error, Debug)]
pub enum DiskError {
    #[error("Geometry error: {0}")]
    Geometry(#[from] GeometryError),

    #[error("Label error: {0}")]
    Label(#[from] LabelError),

    #[error("Block error: {0}")]
    Block(#[from] BlockError),

    #[error("Directory error: {0}")]
    Dir(#[from] DirError),

    #[error("Filesystem error: {0}")]
    Fs(#[from] FsError),

    #[error("Kernel error: {0}")]
    Kernel(#[from] KernelError),

    #[error("Verification error: {0}")]
    Verify(#[from] VerificationError),

    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),
}

//! `ivory-disk` CLI tool for Symbolics Ivory virtual disk images.

use anyhow::{Context, Result};
use clap::{Parser, Subcommand};
use ivory_disk::fs::FepFilesystem;
use ivory_disk::kernel::KernelPackager;
use ivory_disk::verify::DiskVerifier;
use std::io::Write;
use std::path::PathBuf;
use std::process;

#[derive(Parser)]
#[command(name = "ivory-disk")]
#[command(author = "Symbolics Hardware Reverse Engineering Team")]
#[command(version = "0.1.0")]
#[command(about = "FEP filesystem formatting, kernel packaging, and verification tool for Symbolics Ivory")]
struct Cli {
    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// Format a new virtual disk image with FEP filesystem and system files
    Format {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Size of disk in megabytes
        #[arg(short, long, default_value_t = 500)]
        size_mb: u64,

        /// Pack name (max 32 characters)
        #[arg(short, long, default_value = "FEP0")]
        pack_name: String,

        /// Sector size in bytes (1280 or 512)
        #[arg(long, default_value_t = 1280)]
        sector_size: u32,
    },

    /// Install an authentic IFEP-Kernel into the virtual disk
    AddKernel {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Path to the IFEP-Kernel binary file
        #[arg(short, long)]
        kernel: PathBuf,

        /// Destination filename in FEP filesystem
        #[arg(short, long, default_value = "I330-KERNEL.FEP.1")]
        target_name: String,

        /// Set this kernel as the default boot kernel in DiskLabel
        #[arg(long, default_value_t = true)]
        set_default: bool,
    },

    /// Add an arbitrary file (e.g. boot script) to the virtual disk
    AddFile {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Path to local file to add
        #[arg(short, long)]
        local_file: PathBuf,

        /// Destination filename in FEP filesystem (e.g. HELLO.BOOT.1)
        #[arg(short, long)]
        target_name: String,

        /// File type extension (max 4 chars, e.g. BOOT)
        #[arg(short = 't', long)]
        r#type: Option<String>,
    },

    /// List directory contents of virtual disk
    Ls {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Verbose output showing extent lists
        #[arg(short, long)]
        verbose: bool,
    },

    /// Verify filesystem integrity, checkwords, extents, and kernel bootability
    Verify {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Verbose output for each verified block
        #[arg(short, long)]
        verbose: bool,
    },

    /// List directory contents of authentic FEPFS partition (Sun-UX compatible)
    FepfsLs {
        /// Path to the disk image or raw partition file
        #[arg(short, long)]
        image: PathBuf,

        /// Explicit partition base byte offset (auto-detected if omitted)
        #[arg(short, long)]
        offset: Option<u64>,

        /// Verbose output showing extent lists
        #[arg(short, long)]
        verbose: bool,
    },

    /// View or dump the contents of an authentic FEPFS file
    FepfsCat {
        /// Path to the disk image or raw partition file
        #[arg(short, long)]
        image: PathBuf,

        /// Filename to display (e.g. Boot.boot.1 or Hello.boot)
        #[arg(short, long)]
        file: String,

        /// Explicit partition base byte offset (auto-detected if omitted)
        #[arg(short, long)]
        offset: Option<u64>,

        /// Output raw bytes without Genera character translation
        #[arg(long)]
        raw: bool,
    },

    /// Extract a file from an authentic FEPFS partition to a local file
    FepfsExtract {
        /// Path to the disk image or raw partition file
        #[arg(short, long)]
        image: PathBuf,

        /// Filename to extract (e.g. I328-KERNEL.FEP.1)
        #[arg(short, long)]
        file: String,

        /// Destination local file path
        #[arg(short, long)]
        output: PathBuf,

        /// Explicit partition base byte offset (auto-detected if omitted)
        #[arg(short, long)]
        offset: Option<u64>,

        /// Extract raw bytes without Genera character translation
        #[arg(long)]
        raw: bool,
    },

    /// Install boot kernel into authentic FEPFS disk label
    FepfsInstallKernel {
        /// Path to the disk image or raw partition file
        #[arg(short, long)]
        image: PathBuf,

        /// Kernel filename to set as default (e.g. I328-KERNEL.FEP.1)
        #[arg(short, long)]
        file: String,

        /// Explicit partition base byte offset (auto-detected if omitted)
        #[arg(short, long)]
        offset: Option<u64>,
    },
}

fn main() {
    tracing_subscriber::fmt::init();
    let cli = Cli::parse();

    if let Err(err) = run_command(cli) {
        eprintln!("[!] ERROR: {err:#}");
        process::exit(1);
    }
}

fn run_command(cli: Cli) -> Result<()> {
    match cli.command {
        Commands::Format {
            image,
            size_mb,
            pack_name,
            sector_size,
        } => {
            println!("[*] Formatting virtual disk image: {}", image.display());
            println!("    Size: {size_mb} MB | Sector Size: {sector_size} bytes | Pack: {pack_name}");

            let fs = FepFilesystem::format_new_image(&image, size_mb, &pack_name, sector_size)
                .context("Failed to format disk image")?;

            println!("[+] Disk formatted successfully:");
            println!("    Total Pages: {}", fs.label().total_pages);
            println!("    Root Directory DPN: {}", fs.label().root_dir_start_dpn);
            println!("    Free Pages DPN: {}", fs.label().free_pages_start_dpn);
        }

        Commands::AddKernel {
            image,
            kernel,
            target_name,
            set_default,
        } => {
            println!("[*] Packaging kernel into: {}", image.display());
            println!("    Source: {} -> Target: {target_name}", kernel.display());

            let (kernel_bytes, info) =
                KernelPackager::load_and_validate(&kernel).context("Kernel validation failed")?;
            println!(
                "    Validated: {} words ({} bytes)",
                info.word_count, info.payload_bytes
            );
            println!(
                "    Entry Vector: {:#o} at word index {}",
                info.entry_address, info.entry_word_index
            );

            let mut fs =
                FepFilesystem::open(&image).context("Failed to open virtual disk image")?;

            KernelPackager::package_kernel(&mut fs, &kernel_bytes, &target_name, set_default)
                .context("Failed to write kernel to disk image")?;

            fs.flush().context("Failed to flush disk changes")?;
            println!("[+] Kernel packaged successfully into {target_name} (default={set_default})");
        }

        Commands::AddFile {
            image,
            local_file,
            target_name,
            r#type,
        } => {
            let data = std::fs::read(&local_file)
                .with_context(|| format!("Failed to read local file: {}", local_file.display()))?;

            let mut fs =
                FepFilesystem::open(&image).context("Failed to open virtual disk image")?;

            let clean = target_name.trim().trim_start_matches('>');
            let (file_name, default_type) = if let Some((n, t)) = clean.split_once('.') {
                let ext = t.split('.').next().unwrap_or("FILE");
                (n, ext)
            } else {
                (clean, "FILE")
            };

            let file_type = r#type.as_deref().unwrap_or(default_type);

            fs.create_file(file_name, file_type, &data, 0)
                .context("Failed to add file to disk")?;

            fs.flush().context("Failed to flush disk changes")?;
            println!("[+] Added file {target_name} ({} bytes)", data.len());
        }

        Commands::Ls { image, verbose } => {
            let fs =
                FepFilesystem::open(&image).context("Failed to open virtual disk image")?;

            println!(
                "Volume: {} | Pages: {} | Boot Kernel: {}",
                fs.label().pack_name_str(),
                fs.label().total_pages,
                fs.label().kernel_path_str(),
            );
            println!("{:-<78}", "");
            println!(
                "{:<32} {:<6} {:<5} {:<10} {:<8} {:<6}",
                "Name", "Type", "Ver", "Bytes", "Pages", "Seq"
            );
            println!("{:-<78}", "");

            for entry in fs.list_files()? {
                println!(
                    "{:<32} {:<6} {:<5} {:<10} {:<8} {:<6}",
                    entry.name_str(),
                    entry.type_str(),
                    entry.version(),
                    entry.length_in_bytes(),
                    entry.length_in_pages(),
                    entry.sequence_number(),
                );
                if verbose {
                    for (i, ext) in entry.extents().iter().enumerate() {
                        println!(
                            "    extent[{}]: DPN {}..{}",
                            i,
                            ext.start_dpn,
                            ext.start_dpn + ext.n_blocks
                        );
                    }
                }
            }
            println!("{:-<78}", "");
        }

        Commands::Verify { image, verbose } => {
            println!("[*] Verifying filesystem integrity on: {}", image.display());
            let report = DiskVerifier::verify_image(&image, verbose)
                .context("Verification process encountered an unhandled error")?;

            report.print_summary();
            if !report.is_ok() {
                process::exit(1);
            }
        }

        Commands::FepfsLs {
            image,
            offset,
            verbose,
        } => {
            let mut fepfs = ivory_disk::Fepfs::open_file(&image, offset)
                .context("Failed to open FEPFS partition")?;

            let label = fepfs.label();
            println!("Pack Name:   '{}'", label.pack_name);
            println!("Partition @: 0x{:x} ({} bytes)", fepfs.partition_offset(), fepfs.partition_offset());
            println!("Total Size:  {} blocks ({} MB)", fepfs.disk_size_blocks(), (fepfs.disk_size_blocks() as u64 * 1280) / (1024 * 1024));
            println!("Root Dir:    DPN {}", label.root_directory_dpn);
            println!("Boot Kernel: DPN {} (raw 0x{:08x})", label.kernel_dpn(), label.fep_dpn);
            println!("{:-<78}", "");
            println!(
                "{:<32} {:<6} {:<5} {:<10} {:<8} {:<8}",
                "Name", "Type", "Ver", "Bytes", "Blocks", "DPN"
            );
            println!("{:-<78}", "");

            for file in fepfs.list_files()? {
                println!(
                    "{:<32} {:<6} {:<5} {:<10} {:<8} {:<8}",
                    file.name,
                    file.ftype,
                    file.version,
                    file.byte_length,
                    file.block_length,
                    file.header_dpn,
                );
                if verbose {
                    for (i, ext) in file.extents.iter().enumerate() {
                        println!(
                            "    extent[{}]: DPN {}..{} ({} blocks, indirect={})",
                            i,
                            ext.dpn,
                            ext.dpn + ext.blocks,
                            ext.blocks,
                            ext.indirect,
                        );
                    }
                }
            }
            println!("{:-<78}", "");
        }

        Commands::FepfsCat {
            image,
            file,
            offset,
            raw,
        } => {
            let mut fepfs = ivory_disk::Fepfs::open_file(&image, offset)
                .context("Failed to open FEPFS partition")?;

            let data = fepfs.read_file(&file, !raw)
                .with_context(|| format!("Failed to read file '{file}' from FEPFS"))?;

            if raw {
                std::io::stdout().write_all(&data)?;
            } else {
                // Genera text in FEPFS raw files is little-endian 32-bit words
                let mut padded = data.clone();
                while padded.len() % 4 != 0 {
                    padded.push(0);
                }
                let mut text = String::new();
                for chunk in padded.chunks_exact(4) {
                    let w = u32::from_le_bytes(chunk.try_into().unwrap());
                    for b in w.to_be_bytes() {
                        let ch = (b & 0x7F) as char;
                        if ch >= ' ' || ch == '\n' || ch == '\r' || ch == '\t' {
                            text.push(ch);
                        }
                    }
                }
                print!("{text}");
                if !text.ends_with('\n') {
                    println!();
                }
            }
        }

        Commands::FepfsExtract {
            image,
            file,
            output,
            offset,
            raw,
        } => {
            let mut fepfs = ivory_disk::Fepfs::open_file(&image, offset)
                .context("Failed to open FEPFS partition")?;

            let n = fepfs.extract_file_to_disk(&file, &output, !raw)
                .with_context(|| format!("Failed to extract file '{file}' to {}", output.display()))?;

            println!("[+] Extracted '{file}' ({n} bytes) -> {}", output.display());
        }

        Commands::FepfsInstallKernel {
            image,
            file,
            offset,
        } => {
            let mut fepfs = ivory_disk::Fepfs::open_file(&image, offset)
                .context("Failed to open FEPFS partition")?;

            let dpn = fepfs.install_kernel(&file)
                .with_context(|| format!("Failed to install kernel '{file}'"))?;

            println!("[+] Installed boot kernel '{file}' at DPN {dpn} across all 64 LABL copies");
        }
    }

    Ok(())
}

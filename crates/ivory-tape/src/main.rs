use std::fs::File;
use std::io::{self, BufReader, Write};
use std::path::{Path, PathBuf};
use std::time::Instant;

use anyhow::{Context, Result};
use clap::{Parser, Subcommand};
use ivory_tape::{
    NamingStyle, TapeArchive, TapeFile, TextMode,
};

#[derive(Parser)]
#[command(name = "ivory-tape")]
#[command(about = "Unpack and inspect Symbolics Genera distribution tapes (.TAPE / .reel)")]
#[command(version)]
struct Cli {
    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// List files contained in a tape image
    #[command(alias = "ls")]
    List {
        /// Path to the tape file
        tape: PathBuf,

        /// Filter files by pathname pattern or substring
        #[arg(short, long)]
        filter: Option<String>,

        /// Display detailed file metadata
        #[arg(short, long)]
        long: bool,

        /// Output results as JSON
        #[arg(long)]
        json: bool,
    },

    /// Extract files from a tape image
    #[command(alias = "x")]
    #[command(alias = "unpack")]
    Extract {
        /// Path to the tape file
        tape: PathBuf,

        /// Destination directory for extracted files
        #[arg(short, long, default_value = "extracted")]
        out_dir: PathBuf,

        /// Filter files to extract by pathname pattern or substring
        #[arg(short, long)]
        filter: Option<String>,

        /// File naming style: sct (default, sys.sct/dir/name.ext.~ver~), unix (sys/...), clean (no version), vms (SYS/...)
        #[arg(short, long, default_value = "sct")]
        naming: NamingStyle,

        /// Character translation mode: auto (translate text files), translate (force translate), raw (keep 0x8D/0x89)
        #[arg(short, long, default_value = "auto")]
        text_mode: TextMode,

        /// Do not preserve file modification times from tape metadata
        #[arg(long)]
        no_mtime: bool,

        /// Print each extracted file
        #[arg(short, long)]
        verbose: bool,
    },

    /// Dump contents of a single file from the tape to stdout
    Cat {
        /// Path to the tape file
        tape: PathBuf,

        /// Pathname of the file to display (substring or exact match)
        pathname: String,

        /// Character translation mode
        #[arg(short, long, default_value = "auto")]
        text_mode: TextMode,
    },

    /// Display tape archive information and distribution banner
    Info {
        /// Path to the tape file
        tape: PathBuf,
    },
}

fn main() -> Result<()> {
    let cli = Cli::parse();

    match cli.command {
        Commands::List {
            tape,
            filter,
            long,
            json,
        } => cmd_list(&tape, filter.as_deref(), long, json),
        Commands::Extract {
            tape,
            out_dir,
            filter,
            naming,
            text_mode,
            no_mtime,
            verbose,
        } => cmd_extract(&tape, &out_dir, filter.as_deref(), naming, text_mode, !no_mtime, verbose),
        Commands::Cat {
            tape,
            pathname,
            text_mode,
        } => cmd_cat(&tape, &pathname, text_mode),
        Commands::Info { tape } => cmd_info(&tape),
    }
}

fn open_archive(tape_path: &Path) -> Result<TapeArchive> {
    let file = File::open(tape_path)
        .with_context(|| format!("Failed to open tape file: {}", tape_path.display()))?;
    let reader = BufReader::with_capacity(512 * 1024, file);
    TapeArchive::load(reader)
        .with_context(|| format!("Failed to parse tape stream from: {}", tape_path.display()))
}

fn matches_filter(pathname: &str, filter: Option<&str>) -> bool {
    match filter {
        None => true,
        Some(f) => {
            let f_lower = f.to_ascii_lowercase();
            let path_lower = pathname.to_ascii_lowercase();
            if f.contains('*') || f.contains('?') {
                glob_match(&f_lower, &path_lower)
            } else {
                path_lower.contains(&f_lower)
            }
        }
    }
}

fn glob_match(pattern: &str, text: &str) -> bool {
    let p_chars: Vec<char> = pattern.chars().collect();
    let t_chars: Vec<char> = text.chars().collect();
    let mut p = 0;
    let mut t = 0;
    let mut star_p = None;
    let mut star_t = 0;

    while t < t_chars.len() {
        if p < p_chars.len() && (p_chars[p] == '?' || p_chars[p] == t_chars[t]) {
            p += 1;
            t += 1;
        } else if p < p_chars.len() && p_chars[p] == '*' {
            star_p = Some(p);
            p += 1;
            star_t = t;
        } else if let Some(sp) = star_p {
            p = sp + 1;
            star_t += 1;
            t = star_t;
        } else {
            return false;
        }
    }

    while p < p_chars.len() && p_chars[p] == '*' {
        p += 1;
    }

    p == p_chars.len()
}

fn cmd_list(tape_path: &Path, filter: Option<&str>, long: bool, as_json: bool) -> Result<()> {
    let archive = open_archive(tape_path)?;
    let matching_files: Vec<&TapeFile> = archive
        .files
        .iter()
        .filter(|f| matches_filter(&f.pathname, filter))
        .collect();

    if as_json {
        let json_output = serde_json::to_string_pretty(&matching_files)?;
        println!("{json_output}");
        return Ok(());
    }

    if long {
        println!(
            "{:<50} | {:<10} | {:<10} | {:<8} | {:<10} | {}",
            "Pathname", "Uncomp", "Comp", "Type", "Author", "Date"
        );
        println!("{:-<105}", "");

        for f in &matching_files {
            let uncomp_str = f
                .uncompressed_size
                .map(|s| s.to_string())
                .unwrap_or_else(|| "-".into());
            let comp_str = f.compressed_size.to_string();
            let type_str = f
                .attributes
                .as_ref()
                .and_then(|a| a.element_type.as_deref())
                .unwrap_or(if f.is_compressed { "COMP" } else { "RAW" });
            let author_str = f
                .attributes
                .as_ref()
                .and_then(|a| a.author.as_deref())
                .unwrap_or("-");
            let date_str = f
                .attributes
                .as_ref()
                .and_then(|a| a.creation_system_time())
                .map(|t| {
                    let duration = t.duration_since(std::time::UNIX_EPOCH).unwrap_or_default();
                    let secs = duration.as_secs();
                    // simple YYYY-MM-DD
                    format_epoch_secs(secs)
                })
                .unwrap_or_else(|| "-".into());

            println!(
                "{:<50} | {:>10} | {:>10} | {:<8} | {:<10} | {}",
                f.pathname, uncomp_str, comp_str, truncate_str(type_str, 8), author_str, date_str
            );
        }
        println!("{:-<105}", "");
        println!("Total matching files: {}", matching_files.len());
    } else {
        for f in &matching_files {
            println!("{}", f.pathname);
        }
    }

    Ok(())
}

fn cmd_extract(
    tape_path: &Path,
    out_dir: &Path,
    filter: Option<&str>,
    naming: NamingStyle,
    text_mode: TextMode,
    preserve_mtime: bool,
    verbose: bool,
) -> Result<()> {
    let start_time = Instant::now();
    let archive = open_archive(tape_path)?;
    let matching: Vec<&TapeFile> = archive
        .files
        .iter()
        .filter(|f| matches_filter(&f.pathname, filter))
        .collect();

    println!(
        "Extracting {} files from '{}' to '{}' (naming: {:?}, text_mode: {:?})...",
        matching.len(),
        tape_path.display(),
        out_dir.display(),
        naming,
        text_mode,
    );

    let mut total_uncompressed_bytes: u64 = 0;
    let mut extracted_count: usize = 0;

    for (idx, f) in matching.iter().enumerate() {
        match f.extract_to(out_dir, naming, text_mode, preserve_mtime) {
            Ok(dest) => {
                extracted_count += 1;
                let size = dest.metadata().map(|m| m.len()).unwrap_or(0);
                total_uncompressed_bytes += size;

                if verbose {
                    println!("[{:>4}/{}] {} -> {}", idx + 1, matching.len(), f.pathname, dest.display());
                } else if (idx + 1) % 500 == 0 || idx + 1 == matching.len() {
                    print!("\rExtracted {}/{} files...", idx + 1, matching.len());
                    io::stdout().flush().ok();
                }
            }
            Err(e) => {
                eprintln!("\nError extracting {}: {}", f.pathname, e);
            }
        }
    }

    let elapsed = start_time.elapsed();
    println!(
        "\nExtracted {} files ({:.2} MB) in {:.2}s ({:.2} MB/s)",
        extracted_count,
        total_uncompressed_bytes as f64 / 1_048_576.0,
        elapsed.as_secs_f64(),
        (total_uncompressed_bytes as f64 / 1_048_576.0) / elapsed.as_secs_f64().max(0.001)
    );

    Ok(())
}

fn cmd_cat(tape_path: &Path, pathname: &str, text_mode: TextMode) -> Result<()> {
    let archive = open_archive(tape_path)?;
    let file = archive
        .files
        .iter()
        .find(|f| f.pathname == pathname || f.pathname.contains(pathname))
        .with_context(|| format!("File '{}' not found on tape", pathname))?;

    let data = file.decompress(text_mode)?;
    io::stdout().write_all(&data)?;
    Ok(())
}

fn cmd_info(tape_path: &Path) -> Result<()> {
    let archive = open_archive(tape_path)?;

    println!("Tape Image: {}", tape_path.display());
    println!("Total Files: {}", archive.files.len());

    let total_comp: usize = archive.files.iter().map(|f| f.compressed_size).sum();
    let total_uncomp: u64 = archive
        .files
        .iter()
        .filter_map(|f| f.uncompressed_size)
        .sum();

    println!("Total Compressed Size: {:.2} MB ({} bytes)", total_comp as f64 / 1_048_576.0, total_comp);
    if total_uncomp > 0 {
        println!("Reported Uncompressed Size: {:.2} MB ({} bytes)", total_uncomp as f64 / 1_048_576.0, total_uncomp);
        let ratio = (total_uncomp as f64) / (total_comp as f64);
        println!("Compression Ratio: {:.2}:1 ({:.1}% space saving)", ratio, (1.0 - 1.0 / ratio) * 100.0);
    }

    if let Some(banner) = &archive.toc_banner {
        println!("\nDistribution Banner / TOC Header:");
        println!("{:-<60}", "");
        for line in banner.lines().take(25) {
            println!("{}", line);
        }
        if banner.lines().count() > 25 {
            println!("... (truncated)");
        }
        println!("{:-<60}", "");
    }

    Ok(())
}

fn format_epoch_secs(secs: u64) -> String {
    // Basic day conversion:
    let days = secs / 86400;
    // 1970-01-01 was Thursday
    // Let's compute approximate year-month-day
    let mut y = 1970;
    let mut d = days;
    loop {
        let leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
        let days_in_year = if leap { 366 } else { 365 };
        if d < days_in_year {
            break;
        }
        d -= days_in_year;
        y += 1;
    }
    let leap = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
    let month_days = [
        31,
        if leap { 29 } else { 28 },
        31, 30, 31, 30, 31, 31, 30, 31, 30, 31,
    ];
    let mut m = 1;
    for &md in &month_days {
        if d < md {
            break;
        }
        d -= md;
        m += 1;
    }
    format!("{:04}-{:02}-{:02}", y, m, d + 1)
}

fn truncate_str(s: &str, max_len: usize) -> String {
    if s.len() > max_len {
        format!("{}...", &s[..max_len.saturating_sub(3)])
    } else {
        s.to_string()
    }
}

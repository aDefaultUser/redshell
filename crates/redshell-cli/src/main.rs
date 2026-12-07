//! `redshell`: inspect and extract Wii discs, and lift their code to C++20.

use anyhow::{bail, Context, Result};
use clap::{Parser, Subcommand};
use redshell_disc::{load_common_key, yaz0, Partition, WiiDisc};
use redshell_ppc::analysis::analyze;
use redshell_ppc::codegen::{generate, CodegenOptions, BANNER};
use redshell_ppc::dol::Dol;
use redshell_ppc::manifest::{HleOverride, Manifest};
use redshell_ppc::program::Program;
use redshell_ppc::rel::Rel;
use redshell_ppc::symbols::parse_u32;
use redshell_ppc::SectionKind;
use std::fs::File;
use std::io::{BufReader, Read, Seek, Write};
use std::path::{Path, PathBuf};
use std::time::Instant;

const STATICR_PATH: &str = "rel/StaticR.rel";

#[derive(Parser)]
#[command(name = "redshell", version, about = "Mario Kart Wii static recompilation toolkit")]
struct Cli {
    #[command(subcommand)]
    command: Command,
}

#[derive(Subcommand)]
enum Command {
    /// Print disc, partition, DOL, REL and FST information.
    Inspect {
        iso: PathBuf,
        /// Wii common key file (16 raw bytes or 32 hex characters).
        #[arg(long)]
        common_key: Option<PathBuf>,
    },
    /// Extract main.dol and StaticR.rel (decompressed), or the whole FST.
    Extract {
        iso: PathBuf,
        #[arg(long)]
        out: PathBuf,
        /// Only extract the system files, main.dol and StaticR.rel.
        #[arg(long)]
        code_only: bool,
        #[arg(long)]
        common_key: Option<PathBuf>,
    },
    /// Lift main.dol and StaticR.rel from an extracted directory to C++20.
    Lift {
        /// Directory produced by `redshell extract`.
        extracted: PathBuf,
        #[arg(long)]
        out: PathBuf,
        /// dtk symbols.txt for main.dol (optional).
        #[arg(long)]
        symbols: Option<PathBuf>,
        /// dtk symbols.txt for StaticR.rel (optional, absolute or section-relative).
        #[arg(long)]
        rel_symbols: Option<PathBuf>,
        /// Pinned load address of StaticR.rel.
        #[arg(long, value_parser = parse_address, default_value = "0x805102E0")]
        rel_base: u32,
        /// Pinned BSS address of StaticR.rel (default matches doldecomp/mkw RMCP01).
        #[arg(long, value_parser = parse_address, default_value = "0x809BD6E0")]
        rel_bss: u32,
        /// Functions per generated .cpp shard.
        #[arg(long, default_value_t = 300)]
        shard_size: usize,
        /// Use a JSON manifest instead of the default MKW layout (overrides the options above).
        #[arg(long)]
        manifest: Option<PathBuf>,
        /// Emit code even if unsupported instructions are found (they become runtime traps).
        #[arg(long)]
        allow_unsupported: bool,
        /// HLE override list (`Name` or `0xADDRESS Name` per line), added to the manifest's list.
        #[arg(long)]
        hle: Option<PathBuf>,
    },
}

fn parse_address(text: &str) -> Result<u32, String> {
    parse_u32(text).ok_or_else(|| format!("invalid address `{text}`"))
}

fn main() -> Result<()> {
    match Cli::parse().command {
        Command::Inspect { iso, common_key } => inspect(&iso, common_key.as_deref()),
        Command::Extract { iso, out, code_only, common_key } => extract(&iso, &out, code_only, common_key.as_deref()),
        Command::Lift {
            extracted,
            out,
            symbols,
            rel_symbols,
            rel_base,
            rel_bss,
            shard_size,
            manifest,
            allow_unsupported,
            hle,
        } => {
            let mut manifest = match manifest {
                Some(path) => Manifest::load(&path)?,
                None => {
                    let mut m = Manifest::for_extracted_dir(&extracted, rel_base);
                    m.dol.symbols = symbols.map(|p| absolute(&p));
                    m.rels[0].symbols = rel_symbols.map(|p| absolute(&p));
                    m.rels[0].bss = Some(rel_bss);
                    m
                }
            };
            if let Some(path) = hle {
                let text = std::fs::read_to_string(&path).with_context(|| format!("reading {}", path.display()))?;
                manifest.hle.extend(HleOverride::parse_list(&text)?);
            }
            lift(&manifest, &out, shard_size, allow_unsupported)
        }
    }
}

fn absolute(path: &Path) -> PathBuf {
    std::path::absolute(path).unwrap_or_else(|_| path.to_path_buf())
}

fn open_disc(iso: &Path) -> Result<WiiDisc<BufReader<File>>> {
    let file = File::open(iso).with_context(|| format!("opening {}", iso.display()))?;
    Ok(WiiDisc::open(BufReader::with_capacity(0x8000, file))?)
}

fn inspect(iso: &Path, key_file: Option<&Path>) -> Result<()> {
    let key = load_common_key(key_file)?;
    let mut disc = open_disc(iso)?;
    let header = disc.header.clone();
    println!("Game ID:     {}", header.game_id);
    println!("Title:       {}", header.title);
    println!("Disc:        {}", header.disc_number);
    println!("Revision:    {}", header.revision);
    println!("Partitions:  {}", disc.partitions.len());
    for p in &disc.partitions {
        println!("  group {} {:<8} @ {:#012x}", p.group, p.kind.to_string(), p.offset);
    }

    let mut part = disc.data_partition(&key)?;
    println!(
        "DATA:        title {:016X}, title version {}, IOS{}, {:.2} GiB encrypted",
        part.title_id,
        part.title_version,
        part.ios_version & 0xFFFF_FFFF,
        part.data_size as f64 / (1u64 << 30) as f64
    );

    let dol_offset = part.dol_offset()?;
    let dol_bytes = part.main_dol()?;
    let dol = Dol::parse(&dol_bytes)?;
    // Summed in u64: malformed headers may describe overlapping sections whose sizes overflow u32.
    let size_of = |kind| dol.sections.iter().filter(|s| s.kind == kind).map(|s| u64::from(s.size)).sum::<u64>();
    let (text_bytes, data_bytes) = (size_of(SectionKind::Code), size_of(SectionKind::Data));
    println!(
        "main.dol:    offset {:#x}, {} bytes, entry {:#010x}, text {:#x}, data {:#x}, bss {:#010x}+{:#x}",
        dol_offset,
        dol_bytes.len(),
        dol.entry,
        text_bytes,
        data_bytes,
        dol.bss_address,
        dol.bss_size
    );

    let fst = part.fst()?;
    let files = fst.files().count();
    println!(
        "FST:         {} entries ({} files, {} directories)",
        fst.entries.len() + 1,
        files,
        fst.entries.len() - files + 1
    );

    match fst.find(STATICR_PATH).cloned() {
        Some(entry) => {
            let raw = part.read_vec(entry.offset, entry.size)?;
            let compressed = yaz0::is_yaz0(&raw);
            let rel = Rel::parse(yaz0::decompress_if_needed(raw)?)?;
            let code: u64 = rel.sections.iter().filter(|s| s.executable).map(|s| u64::from(s.size)).sum();
            println!(
                "StaticR.rel: {} bytes{}, module {}, version {}, {} sections, code {:#x}, bss {:#x}, {} relocations",
                rel.file.len(),
                if compressed { " (Yaz0)" } else { "" },
                rel.id,
                rel.version,
                rel.sections.len(),
                code,
                rel.bss_size,
                rel.relocations.len()
            );
        }
        None => println!("StaticR.rel: not present"),
    }
    Ok(())
}

fn extract(iso: &Path, out: &Path, code_only: bool, key_file: Option<&Path>) -> Result<()> {
    let started = Instant::now();
    let key = load_common_key(key_file)?;
    let mut disc = open_disc(iso)?;
    let game_id = disc.header.game_id.clone();
    let mut part = disc.data_partition(&key)?;
    let sys = out.join("sys");
    std::fs::create_dir_all(&sys)?;
    write_file(&sys.join("boot.bin"), &part.boot_bin()?)?;
    write_file(&sys.join("bi2.bin"), &part.bi2_bin()?)?;
    write_file(&sys.join("apploader.img"), &part.apploader()?)?;
    write_file(&sys.join("fst.bin"), &part.fst_bin()?)?;
    let dol = part.main_dol()?;
    write_file(&sys.join("main.dol"), &dol)?;
    println!("{game_id}: wrote sys/ (main.dol {} bytes)", dol.len());

    let fst = part.fst()?;
    let files = out.join("files");
    let mut total = 0u64;
    let mut count = 0usize;
    for entry in fst.entries.iter() {
        let target = files.join(&entry.path);
        if entry.is_dir {
            if !code_only {
                std::fs::create_dir_all(&target)?;
            }
            continue;
        }
        let is_staticr = entry.path.eq_ignore_ascii_case(STATICR_PATH);
        if code_only && !is_staticr {
            continue;
        }
        if is_staticr {
            let raw = part.read_vec(entry.offset, entry.size)?;
            let was_compressed = yaz0::is_yaz0(&raw);
            let rel = yaz0::decompress_if_needed(raw)?;
            write_file(&target, &rel)?;
            println!(
                "{}: {} bytes{}",
                entry.path,
                rel.len(),
                if was_compressed { " (decompressed from Yaz0)" } else { " (stored uncompressed)" }
            );
            total += rel.len() as u64;
        } else {
            copy_out(&mut part, entry.offset, entry.size, &target)?;
            total += entry.size;
        }
        count += 1;
    }
    if count == 0 {
        bail!("{STATICR_PATH} was not found in the FST");
    }
    println!(
        "Extracted {count} file(s), {:.1} MiB to {} in {:.2?}",
        total as f64 / (1 << 20) as f64,
        out.display(),
        started.elapsed()
    );
    Ok(())
}

fn copy_out<R: Read + Seek>(part: &mut Partition<'_, R>, offset: u64, size: u64, target: &Path) -> Result<()> {
    if let Some(parent) = target.parent() {
        std::fs::create_dir_all(parent)?;
    }
    let mut file = std::io::BufWriter::new(File::create(target)?);
    let mut buf = vec![0u8; 1 << 20];
    let mut done = 0u64;
    while done < size {
        let take = (size - done).min(buf.len() as u64) as usize;
        part.read(offset + done, &mut buf[..take])?;
        file.write_all(&buf[..take])?;
        done += take as u64;
    }
    Ok(())
}

/// Plain-text listing of functions, jump tables and unreached code for debugging the lifter.
fn report(analysis: &redshell_ppc::analysis::Analysis) -> String {
    use std::fmt::Write as _;
    let mut out = String::new();
    let _ = writeln!(out, "# functions: start bound instructions name");
    for f in &analysis.functions {
        let _ = writeln!(
            out,
            "{:08X} {:08X} {} {}",
            f.start,
            f.bound,
            f.instructions.len(),
            f.name.as_deref().unwrap_or("-")
        );
    }
    let _ = writeln!(out, "\n# jump tables: bctr table targets");
    for (site, table) in &analysis.jump_tables {
        let _ = writeln!(out, "{site:08X} {:08X} {}", table.table, table.targets.len());
    }
    let _ = writeln!(out, "\n# unreached instruction ranges: start end");
    for (start, end) in &analysis.stats.unreached_ranges {
        let _ = writeln!(out, "{start:08X} {end:08X}");
    }
    let _ = writeln!(out, "\n# opcode counts");
    for (op, count) in &analysis.stats.opcode_counts {
        let _ = writeln!(out, "{:<12} {count}", op.mnemonic());
    }
    out
}

/// Writes only when the contents differ, so re-lifting keeps the timestamps of unchanged
/// shards and an incremental build recompiles just what changed.
fn write_if_changed(path: &Path, bytes: &[u8]) -> Result<bool> {
    if std::fs::read(path).is_ok_and(|existing| existing == bytes) {
        return Ok(false);
    }
    write_file(path, bytes)?;
    Ok(true)
}

fn write_file(path: &Path, bytes: &[u8]) -> Result<()> {
    if let Some(parent) = path.parent() {
        std::fs::create_dir_all(parent)?;
    }
    std::fs::write(path, bytes).with_context(|| format!("writing {}", path.display()))
}

/// Removes generated sources left by earlier runs (for example with more shards) that
/// are not part of `keep`. Only files this tool wrote, recognized by name and banner, are deleted.
fn remove_stale_sources(out: &Path, keep: &[&str]) -> Result<()> {
    for entry in std::fs::read_dir(out)? {
        let path = entry?.path();
        let name = path.file_name().and_then(|n| n.to_str()).unwrap_or_default();
        let generated_name = matches!(name, "functions.h" | "dispatch_table.cpp" | "guest_layout.cpp")
            || (name.starts_with("shard_") && name.ends_with(".cpp"));
        if generated_name && !keep.contains(&name) && path.is_file() && starts_with_banner(&path)? {
            std::fs::remove_file(&path).with_context(|| format!("removing {}", path.display()))?;
        }
    }
    Ok(())
}

fn starts_with_banner(path: &Path) -> Result<bool> {
    let mut prefix = vec![0u8; BANNER.len()];
    let mut file = File::open(path).with_context(|| format!("opening {}", path.display()))?;
    match file.read_exact(&mut prefix) {
        Ok(()) => Ok(prefix == BANNER.as_bytes()),
        Err(e) if e.kind() == std::io::ErrorKind::UnexpectedEof => Ok(false),
        Err(e) => Err(e).with_context(|| format!("reading {}", path.display())),
    }
}

fn lift(manifest: &Manifest, out: &Path, shard_size: usize, allow_unsupported: bool) -> Result<()> {
    let started = Instant::now();
    let program = Program::load(manifest)?;
    for m in &program.modules {
        let base = m.base.map(|b| format!(" @ {b:#010x}")).unwrap_or_default();
        println!(
            "Loaded {}{}: code {:#x}, data {:#x}, bss {:#010x}+{:#x}, {} relocations, {} symbols",
            m.name, base, m.code_bytes, m.data_bytes, m.bss.0, m.bss.1, m.relocations, m.symbols
        );
    }
    let analysis = analyze(&program);
    let s = &analysis.stats;
    println!("Analysis ({} passes, {:.2?}):", s.iterations, started.elapsed());
    println!("  code words:              {}", s.code_words);
    println!("  lifted instructions:     {}", s.lifted_instructions);
    println!("  functions:               {}", analysis.functions.len());
    println!("  jump tables:             {}", s.jump_tables);
    println!("  table-less bctr:         {} (dispatched at run time)", s.indirect_jumps);
    println!("  distinct opcodes used:   {}", s.opcode_counts.len());
    println!("  zero padding words:      {}", s.zero_words);
    println!("  unreached instructions:  {}", s.unreached_instructions);
    println!("  unreached invalid words: {}", s.unreached_invalid_words);
    println!("  bad branch targets:      {}", analysis.bad_targets.len());
    println!("  unsupported instructions: {}", analysis.unsupported.len());
    println!("  HLE overrides:           {}", program.hle.len());
    if !program.hle_unresolved.is_empty() {
        println!("  HLE names without a function symbol (skipped): {}", program.hle_unresolved.join(", "));
    }
    for u in analysis.unsupported.iter().take(50) {
        println!("    {:#010x}: {:#010x} (primary opcode {})", u.address, u.word, u.word >> 26);
    }
    for (from, to) in analysis.bad_targets.iter().take(20) {
        println!("    bad target {from:#010x} -> {to:#010x}");
    }
    if !analysis.unsupported.is_empty() && !allow_unsupported {
        bail!(
            "{} unsupported instruction(s); pass --allow-unsupported to emit traps instead",
            analysis.unsupported.len()
        );
    }

    let gen_started = Instant::now();
    let files = generate(&program, &analysis, &CodegenOptions { shard_size, ..CodegenOptions::default() })?;
    if out.exists() {
        let keep: Vec<&str> = files.iter().map(|f| f.name.as_str()).collect();
        remove_stale_sources(out, &keep)?;
    }
    std::fs::create_dir_all(out)?;
    let (mut bytes, mut changed) = (0, 0);
    for file in &files {
        bytes += file.contents.len();
        changed += usize::from(write_if_changed(&out.join(&file.name), file.contents.as_bytes())?);
    }
    for rel in &program.rels {
        write_if_changed(&out.join(rel.image_file_name()), &rel.image)?;
    }
    manifest.save(&out.join("manifest.json"))?;
    write_file(&out.join("lift_report.txt"), report(&analysis).as_bytes())?;
    let shards = files.iter().filter(|f| f.name.starts_with("shard_")).count();
    println!(
        "Generated {} files ({} shards, {:.1} MiB of C++, {} changed) in {:.2?}; total {:.2?}",
        files.len(),
        shards,
        bytes as f64 / (1 << 20) as f64,
        changed,
        gen_started.elapsed(),
        started.elapsed()
    );
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stale_source_cleanup_only_removes_generated_files() {
        let dir = std::env::temp_dir().join(format!("redshell-cli-cleanup-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let generated = format!("{BANNER}int x;\n");
        for name in ["shard_0007.cpp", "functions.h", "dispatch_table.cpp"] {
            std::fs::write(dir.join(name), &generated).unwrap();
        }
        std::fs::write(dir.join("shard_0008.cpp"), "// hand-written\n").unwrap();
        std::fs::write(dir.join("hooks.cpp"), &generated).unwrap();
        std::fs::write(dir.join("notes.h"), "").unwrap();

        remove_stale_sources(&dir, &["functions.h"]).unwrap();
        let mut left: Vec<_> =
            std::fs::read_dir(&dir).unwrap().map(|e| e.unwrap().file_name().into_string().unwrap()).collect();
        left.sort();
        assert_eq!(left, ["functions.h", "hooks.cpp", "notes.h", "shard_0008.cpp"]);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn unchanged_files_are_not_rewritten() {
        let dir = std::env::temp_dir().join(format!("redshell-cli-write-{}", std::process::id()));
        let path = dir.join("shard_0000.cpp");
        assert!(write_if_changed(&path, b"a").unwrap());
        assert!(!write_if_changed(&path, b"a").unwrap());
        assert!(write_if_changed(&path, b"b").unwrap());
        assert_eq!(std::fs::read(&path).unwrap(), b"b");
        std::fs::remove_dir_all(&dir).unwrap();
    }
}

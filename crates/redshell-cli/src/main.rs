//! `redshell`: inspect and extract Wii discs, and lift their code to C++20.

mod elf;
mod riivolution;

use anyhow::{anyhow, bail, Context, Result};
use clap::{Parser, Subcommand};
use redshell_disc::{load_common_key, yaz0, Partition, WiiDisc};
use redshell_ppc::analysis::analyze;
use redshell_ppc::codegen::{generate, CodegenOptions, BANNER};
use redshell_ppc::dol::Dol;
use redshell_ppc::kamek::DEFAULT_BASE as KAMEK_STATIC_BASE;
use redshell_ppc::manifest::{HleOverride, KamekModule, Manifest, WwfcModule};
use redshell_ppc::program::Program;
use redshell_ppc::region::Region;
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
    /// Export the relocated PowerPC program and function map for REA or Ghidra.
    ExportElf {
        /// Manifest produced by lift.
        manifest: PathBuf,
        #[arg(long)]
        out: PathBuf,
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
        /// Disc region: pal, usa, japan or korea (default: identified from sys/boot.bin,
        /// main.dol and StaticR.rel). Overrides a mismatch with a warning.
        #[arg(long, value_parser = parse_region)]
        region: Option<Region>,
        /// Pinned load address of StaticR.rel (default: where the region's game loads it,
        /// 0x805102E0 for RMCP01).
        #[arg(long, value_parser = parse_address)]
        rel_base: Option<u32>,
        /// Pinned BSS address of StaticR.rel (default: the region's, 0x809BD6E0 for RMCP01,
        /// as doldecomp/mkw uses).
        #[arg(long, value_parser = parse_address)]
        rel_bss: Option<u32>,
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
        #[command(flatten)]
        mods: Box<ModArgs>,
    },
}

/// Code mods layered on the image: a Riivolution XML's memory patches and its Kamek module.
#[derive(clap::Args)]
struct ModArgs {
    /// Riivolution XML whose selected options' memory patches (and Pulsar Code.pul) to lift.
    #[arg(long)]
    riivolution: Option<PathBuf>,
    /// SD card root the XML's paths are relative to (default: the parent of its directory).
    #[arg(long)]
    riivolution_root: Option<PathBuf>,
    /// `OPTION=CHOICE` selections (an empty CHOICE disables; default: Pack=Enabled when the
    /// XML has that option). Pass the same to redshell_boot/redshell_play.
    #[arg(long = "riivolution-choice", value_parser = riivolution::parse_choice)]
    riivolution_choices: Vec<(String, String)>,
    /// Kamek v2 binary or Pulsar Code.pul (default: the one next to the XML's loader).
    #[arg(long)]
    kamek: Option<PathBuf>,
    /// Pinned load address of the Kamek module (default: where Pulsar's loader puts it on a
    /// console, allocated from the system heap, known for RMCP01; otherwise 0x81600000,
    /// which reserves the top of MEM1).
    #[arg(long, value_parser = parse_address)]
    kamek_base: Option<u32>,
    /// Address of the EGG::Heap* to allocate the module from at boot (default: Pulsar's,
    /// with the default base on RMCP01).
    #[arg(long, value_parser = parse_address)]
    kamek_heap: Option<u32>,
    /// Region binary to take from a Pulsar container: pal, usa, japan or korea (default:
    /// the disc's region).
    #[arg(long, value_parser = parse_region)]
    kamek_region: Option<Region>,
    /// The `blr` replaced by the Kamek loader (default: the region's EGG::BaseSystem::initMemory end).
    #[arg(long, value_parser = parse_address)]
    kamek_hook: Option<u32>,
    /// Retro WFC / WiiLink WFC payload (e.g. rwfc-payload-RMCPD00.bin) to lift for online play.
    #[arg(long)]
    rwfc_payload: Option<PathBuf>,
    /// Pinned MEM1 address of the payload (32-byte aligned, default 0x81680000).
    #[arg(long, value_parser = parse_address, requires = "rwfc_payload")]
    rwfc_base: Option<u32>,
}

fn parse_region(text: &str) -> Result<Region, String> {
    Region::parse(text).ok_or_else(|| format!("unknown region `{text}` (pal, usa, japan or korea)"))
}

/// Adds the code mods to the manifest: Riivolution memory patches first (the disc loader
/// applies them before boot), then the Kamek module.
fn apply_mods(manifest: &mut Manifest, mods: &ModArgs) -> Result<()> {
    let mut kamek = mods.kamek.as_deref().map(absolute);
    let mut ctor_hook = mods.kamek_hook;
    let kamek_region = match (mods.kamek_region, manifest.region) {
        (Some(chosen), Some(disc)) if chosen != disc => {
            println!("warning: taking the {chosen:?} Kamek binary for a {disc} disc (--kamek-region)");
            Some(chosen)
        }
        (chosen, disc) => chosen.or(disc),
    };
    let kamek_region = || kamek_region.ok_or_else(|| anyhow!("the disc region is unknown; pass --kamek-region"));
    if let Some(xml) = &mods.riivolution {
        let text = std::fs::read_to_string(xml).with_context(|| format!("reading {}", xml.display()))?;
        let root = riivolution::parse_xml(&text).with_context(|| format!("parsing {}", xml.display()))?;
        // Absolute, so the Code.pul found below does not resolve against the manifest root.
        let sd_root =
            match &mods.riivolution_root {
                Some(root) => absolute(root),
                None => absolute(xml).parent().and_then(Path::parent).map(Path::to_path_buf).ok_or_else(|| {
                    anyhow!("cannot derive the SD root from {}; pass --riivolution-root", xml.display())
                })?,
            };
        let choices = match mods.riivolution_choices.as_slice() {
            [] => riivolution::default_choices(&root),
            choices => choices.to_vec(),
        };
        let code = riivolution::code_patches(&root, &sd_root, &choices)?;
        println!(
            "Riivolution {}: {} memory patches; skipped loaders {:?} and their bootstrap hooks {}",
            xml.display(),
            code.patches.len(),
            code.loaders.iter().map(|(at, file)| format!("{file} @ {at:#010x}")).collect::<Vec<_>>(),
            code.hooks.iter().map(|a| format!("{a:#010x}")).collect::<Vec<_>>().join(", ")
        );
        for item in &code.unsupported {
            println!("  warning: unsupported Riivolution memory patch skipped: {item}");
        }
        // The region's loader hook confirms where the module takes over at boot.
        if ctor_hook.is_none() && !code.hooks.is_empty() {
            let region = kamek_region()?;
            let region_hook = region.default_ctor_hook();
            if !code.hooks.contains(&region_hook) {
                bail!("no {region:?} bootstrap hook among {:#x?}; pass --kamek-hook", code.hooks);
            }
            ctor_hook = Some(region_hook);
        }
        manifest.patches.extend(code.patches);
        kamek = kamek.or(code.kamek);
        if kamek.is_none() && !code.loaders.is_empty() {
            bail!("the XML's loader has no Code.pul next to it; pass --kamek");
        }
    }
    if let Some(path) = kamek {
        let region = kamek_region()?;
        if mods.kamek_base.is_none() && mods.kamek_heap.is_none() && region.pulsar_placement().is_none() {
            println!(
                "notice: where Pulsar's loader allocates the module on a console is known for RMCP01 only, so \
                 the {region:?} module is reserved at {KAMEK_STATIC_BASE:#010x}. Mods that check their hook \
                 encodings (such as Retro Rewind) need the console address: lift with --kamek-heap {:#010x}, \
                 and the first boot reports the --kamek-base to lift with.",
                region.pulsar_heap()
            );
        }
        manifest.kamek = Some(KamekModule { path, region, base: mods.kamek_base, heap: mods.kamek_heap, ctor_hook });
    }
    if let Some(path) = &mods.rwfc_payload {
        manifest.wwfc = Some(WwfcModule { path: absolute(path), base: mods.rwfc_base });
    }
    Ok(())
}

fn parse_address(text: &str) -> Result<u32, String> {
    parse_u32(text).ok_or_else(|| format!("invalid address `{text}`"))
}

fn main() -> Result<()> {
    match Cli::parse().command {
        Command::Inspect { iso, common_key } => inspect(&iso, common_key.as_deref()),
        Command::Extract { iso, out, code_only, common_key } => extract(&iso, &out, code_only, common_key.as_deref()),
        Command::ExportElf { manifest, out } => elf::export(&manifest, &out),
        Command::Lift {
            extracted,
            out,
            symbols,
            rel_symbols,
            region,
            rel_base,
            rel_bss,
            shard_size,
            manifest,
            allow_unsupported,
            hle,
            mods,
        } => {
            let mut manifest = match manifest {
                Some(path) => {
                    let mut m = Manifest::load(&path)?;
                    // Manifests written before regions were recorded: identify their code.
                    if m.region.is_none() {
                        let staticr = m.rels.first().map(|r| m.resolve(&r.path));
                        m.region = identify_region(None, &m.resolve(&m.dol.path), staticr.as_deref()).ok();
                    }
                    m.region = region.or(m.region);
                    m
                }
                None => {
                    let explicit_layout = rel_base.is_some() && rel_bss.is_some();
                    let region = disc_region(&extracted, region, explicit_layout)?;
                    let (base, bss) = match region {
                        Some(r) => (rel_base.unwrap_or(r.staticr_base()), rel_bss.unwrap_or(r.staticr_bss())),
                        None => (rel_base.unwrap(), rel_bss.unwrap()),
                    };
                    let mut m = Manifest::for_extracted_dir(&extracted, base);
                    m.region = region;
                    m.dol.symbols = symbols.map(|p| absolute(&p));
                    m.rels[0].symbols = rel_symbols.map(|p| absolute(&p));
                    m.rels[0].bss = Some(bss);
                    println!(
                        "Disc {}: StaticR.rel at {base:#010x}, BSS {bss:#010x}",
                        region.map_or("of unknown region".to_string(), |r| r.to_string())
                    );
                    m
                }
            };
            if let Some(path) = hle {
                let text = std::fs::read_to_string(&path).with_context(|| format!("reading {}", path.display()))?;
                manifest.hle.extend(HleOverride::parse_list(&text)?);
            }
            apply_mods(&mut manifest, &mods)?;
            lift(&manifest, &out, shard_size, allow_unsupported)
        }
    }
}

/// Identifies the retail disc from its game ID (`boot_bin`, when present) and the layouts
/// of `main.dol` and `StaticR.rel`.
fn identify_region(boot_bin: Option<&Path>, dol: &Path, staticr: Option<&Path>) -> Result<Region> {
    let game_id = match boot_bin.map(std::fs::read) {
        Some(Ok(header)) if header.len() >= 6 => Some(String::from_utf8_lossy(&header[..6]).into_owned()),
        Some(Ok(_)) => bail!("{} is shorter than a disc header", boot_bin.unwrap().display()),
        Some(Err(e)) if e.kind() != std::io::ErrorKind::NotFound => {
            return Err(e).with_context(|| format!("reading {}", boot_bin.unwrap().display()))
        }
        _ => None,
    };
    let dol = Dol::parse(&std::fs::read(dol).with_context(|| format!("reading {}", dol.display()))?)?;
    let rel = match staticr.filter(|path| path.is_file()) {
        Some(path) => Some(Rel::parse(yaz0::decompress_if_needed(
            std::fs::read(path).with_context(|| format!("reading {}", path.display()))?,
        )?)?),
        None => None,
    };
    Region::identify(game_id.as_deref(), &dol, rel.as_ref()).map_err(|e| anyhow!(e))
}

/// The region an extracted disc is lifted for: the identified one, or `explicit` (which
/// wins over a mismatch, with a warning). An unidentified disc is lifted only with an
/// explicit StaticR layout, and then has no region.
fn disc_region(extracted: &Path, explicit: Option<Region>, explicit_layout: bool) -> Result<Option<Region>> {
    let identified = identify_region(
        Some(&extracted.join("sys/boot.bin")),
        &extracted.join("sys/main.dol"),
        Some(&extracted.join("files").join(STATICR_PATH)),
    );
    Ok(match (explicit, identified) {
        (Some(chosen), Ok(disc)) if chosen != disc => {
            println!("warning: lifting a {disc} disc as {chosen} (--region)");
            Some(chosen)
        }
        (Some(chosen), Err(e)) => {
            println!("warning: {e:#}; lifting as {chosen} (--region)");
            Some(chosen)
        }
        (_, Ok(disc)) => Some(disc),
        (None, Err(e)) if explicit_layout => {
            println!("warning: {e:#}; lifting with the given --rel-base and --rel-bss");
            None
        }
        (None, Err(e)) => {
            return Err(e.context(format!(
                "cannot tell which Mario Kart Wii disc {} is; pass --region, or --rel-base and --rel-bss",
                extracted.display()
            )))
        }
    })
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
            match Region::identify(Some(&header.game_id), &dol, Some(&rel)) {
                Ok(region) => println!("Lift layout: {region}"),
                Err(e) => println!("Lift layout: none ({e})"),
            }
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

/// `+0x14` or `-0x24`.
fn signed_hex(value: i32) -> String {
    let sign = if value < 0 { '-' } else { '+' };
    format!("{sign}{:#x}", value.unsigned_abs())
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
    let _ = writeln!(out, "\n# blr to a constant LR: blr target");
    for (site, target) in &analysis.return_jumps {
        let _ = writeln!(out, "{site:08X} {target:08X}");
    }
    let _ = writeln!(out, "\n# functions returning past their call site: entry deltas");
    for (entry, deltas) in &analysis.return_offsets {
        let deltas: Vec<String> = deltas.iter().map(|&d| signed_hex(d)).collect();
        let _ = writeln!(out, "{entry:08X} {}", deltas.join(" "));
    }
    let _ = writeln!(out, "\n# hooks entered with bl that branch back into their caller: b resume");
    for (site, target) in &analysis.branch_returns {
        let _ = writeln!(out, "{site:08X} {target:08X}");
    }
    let _ = writeln!(out, "\n# constant-target bctrl (direct calls): bctrl target");
    for (site, target) in &analysis.ctr_calls {
        let _ = writeln!(out, "{site:08X} {target:08X}");
    }
    let _ = writeln!(out, "\n# functions resuming their caller through CTR: entry deltas");
    for (entry, deltas) in &analysis.ctr_return_offsets {
        let deltas: Vec<String> = deltas.iter().map(|&d| signed_hex(d)).collect();
        let _ = writeln!(out, "{entry:08X} {}", deltas.join(" "));
    }
    let _ = writeln!(out, "\n# bctr = LR + delta sites: bctr deltas");
    for (site, deltas) in &analysis.ctr_return_sites {
        let deltas: Vec<String> = deltas.iter().map(|&d| signed_hex(d)).collect();
        let _ = writeln!(out, "{site:08X} {}", deltas.join(" "));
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
    println!("  patches:                 {} image, {} low memory", program.patches.len(), program.boot_patches.len());
    if !program.skipped_patches.is_empty() {
        let skipped: Vec<_> = program.skipped_patches.iter().map(|a| format!("{a:#010x}")).collect();
        println!("  conditional patches whose original bytes differ (skipped): {}", skipped.join(", "));
    }
    for (address, name) in &program.hle_dropped {
        println!(
            "  notice: a patch hooks {name} at {address:#010x}; its HLE override is dropped so the patched code runs"
        );
    }
    for (address, name) in &program.hle_shadowed {
        println!("  warning: patch at {address:#010x} is inside HLE-overridden {name} and never runs");
    }
    if let Some(kamek) = &program.kamek {
        let k = &kamek.linked;
        let sha1: String = k.sha1.iter().map(|b| format!("{b:02x}")).collect();
        let placement = match kamek.heap {
            Some(heap) => format!("allocated from the heap at *{heap:#010x}"),
            None => "reserved above the MEM1 arena".into(),
        };
        println!(
            "  Kamek {} ({:?}): {:#010x}..{:#010x} + BSS {:#x} ({placement}), {} constructors, loader at {:#010x}, SHA-1 {sha1}",
            kamek.name,
            kamek.region,
            k.base,
            k.end(),
            k.bss_size,
            k.ctors.len(),
            kamek.ctor_hook
        );
    }
    if program.kamek.is_some() || program.wwfc.is_some() {
        println!(
            "  LR-rewriting hooks:      {} constant returns, {} return-offset callees, {} branch returns, \
             {} CTR-return callees ({} bctr sites), {} constant bctrl calls",
            analysis.return_jumps.len(),
            analysis.return_offsets.len(),
            analysis.branch_returns.len(),
            analysis.ctr_return_offsets.len(),
            analysis.ctr_return_sites.len(),
            analysis.ctr_calls.len()
        );
    }
    if let Some(wwfc) = &program.wwfc {
        let p = &wwfc.payload;
        let sha256: String = p.body_sha256.iter().map(|b| format!("{b:02x}")).collect();
        println!(
            "  WWFC {} {} v{} ({}): {:#010x}..{:#010x}, code {:#010x}..{:#010x}, {} of {} patches applied, \
             StaticEntry {:#010x}, body SHA-256 {sha256}",
            wwfc.name,
            p.name,
            p.version_string(),
            p.build_timestamp,
            wwfc.base,
            wwfc.base + p.size(),
            wwfc.base + p.ctors_end,
            wwfc.base + p.executable_end,
            wwfc.applied,
            p.patches.len(),
            wwfc.base + p.static_entry
        );
        for (address, len) in &wwfc.overrides {
            println!(
                "  notice: WWFC patch at {address:#010x} (+{len:#x}) overrides an earlier Riivolution/Kamek patch"
            );
        }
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
    if let Some(kamek) = &program.kamek {
        write_if_changed(&out.join(kamek.image_file_name()), &kamek.linked.image)?;
    }
    if let Some(wwfc) = &program.wwfc {
        write_if_changed(&out.join(wwfc.image_file_name()), &wwfc.image)?;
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
    fn relative_riivolution_roots_give_an_absolute_kamek_path() {
        let sd = std::env::temp_dir().join(format!("redshell-cli-sd-{}", std::process::id()));
        std::fs::create_dir_all(sd.join("riivolution")).unwrap();
        std::fs::create_dir_all(sd.join("Mod/Bin")).unwrap();
        std::fs::write(sd.join("Mod/Bin/Code.pul"), b"").unwrap();
        let xml = sd.join("riivolution/mod.xml");
        std::fs::write(
            &xml,
            r#"<wiidisc><options><section name="M"><option name="Pack"><choice name="On"><patch id="p"/></choice>
               </option></section></options><patch id="p"><memory valuefile="/Mod/Bin/Loader.pul" offset="0x80004000"/>
               </patch></wiidisc>"#,
        )
        .unwrap();
        // The same SD root, spelled relative to the working directory.
        let cwd = std::env::current_dir().unwrap();
        let up: PathBuf = cwd.components().skip(1).map(|_| "..").collect();
        let relative = up.join(sd.strip_prefix("/").unwrap());
        assert!(relative.is_relative());

        let mods = ModArgs {
            riivolution: Some(xml),
            riivolution_root: Some(relative),
            riivolution_choices: Vec::new(),
            kamek: None,
            kamek_base: None,
            kamek_heap: None,
            kamek_region: Some(Region::Pal),
            kamek_hook: None,
            rwfc_payload: None,
            rwfc_base: None,
        };
        let mut manifest = Manifest::for_extracted_dir(Path::new("build/extracted"), 0x8051_02E0);
        apply_mods(&mut manifest, &mods).unwrap();
        let kamek = manifest.kamek.unwrap().path;
        assert!(kamek.is_absolute(), "{}", kamek.display());
        assert!(manifest.root.join(&kamek).is_file());
        std::fs::remove_dir_all(&sd).unwrap();
    }

    /// An extracted directory with a disc header and a `main.dol` whose main text section
    /// ends at `text_end`, like a retail disc's (no StaticR.rel).
    fn synthetic_disc(name: &str, game_id: &[u8], text_end: u32) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("redshell-cli-{name}-{}", std::process::id()));
        std::fs::create_dir_all(dir.join("sys")).unwrap();
        let mut boot = game_id.to_vec();
        boot.resize(0x440, 0);
        std::fs::write(dir.join("sys/boot.bin"), boot).unwrap();
        let text_size = text_end - 0x8000_72C0;
        let mut dol = vec![0u8; 0x100];
        dol[0..4].copy_from_slice(&0x100u32.to_be_bytes());
        dol[0x48..0x4C].copy_from_slice(&0x8000_72C0u32.to_be_bytes());
        dol[0x90..0x94].copy_from_slice(&text_size.to_be_bytes());
        dol.resize(0x100 + text_size as usize, 0);
        std::fs::write(dir.join("sys/main.dol"), dol).unwrap();
        dir
    }

    #[test]
    fn extracted_discs_are_identified_and_mismatches_need_an_override() {
        const USA_TEXT_END: u32 = 0x8024_4D40;
        // Each retail disc lifts with its own StaticR layout.
        for (id, text_end, region) in [
            ("RMCP01", 0x8024_4DE0, Region::Pal),
            ("RMCE01", USA_TEXT_END, Region::Usa),
            ("RMCJ01", 0x8024_4D00, Region::Japan),
            ("RMCK01", 0x8024_5160, Region::Korea),
        ] {
            let disc = synthetic_disc(&format!("retail-{id}"), id.as_bytes(), text_end);
            assert_eq!(disc_region(&disc, None, false).unwrap(), Some(region), "{id}");
            std::fs::remove_dir_all(disc).unwrap();
        }
        let usa = synthetic_disc("usa", b"RMCE01", USA_TEXT_END);
        assert_eq!(disc_region(&usa, None, false).unwrap(), Some(Region::Usa));
        assert_eq!(disc_region(&usa, Some(Region::Japan), false).unwrap(), Some(Region::Japan));

        // A USA DOL behind a PAL header: refused unless the region or layout is given.
        let mixed = synthetic_disc("mixed", b"RMCP01", USA_TEXT_END);
        let error = format!("{:#}", disc_region(&mixed, None, false).unwrap_err());
        assert!(error.contains("says RMCP01 but main.dol is RMCE01's"), "{error}");
        assert_eq!(disc_region(&mixed, None, true).unwrap(), None);
        assert_eq!(disc_region(&mixed, Some(Region::Pal), false).unwrap(), Some(Region::Pal));

        // Another game, or a missing DOL, is never guessed.
        let other = synthetic_disc("other", b"RSBE01", USA_TEXT_END);
        assert!(format!("{:#}", disc_region(&other, None, false).unwrap_err()).contains("not a supported"));
        std::fs::remove_file(other.join("sys/main.dol")).unwrap();
        assert!(disc_region(&other, None, false).is_err());
        for dir in [usa, mixed, other] {
            std::fs::remove_dir_all(dir).unwrap();
        }
    }

    #[test]
    fn kamek_modules_default_to_the_disc_region() {
        let dir = std::env::temp_dir().join(format!("redshell-cli-kamek-region-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let mods = |kamek_region| ModArgs {
            riivolution: None,
            riivolution_root: None,
            riivolution_choices: Vec::new(),
            kamek: Some(dir.join("Code.pul")),
            kamek_base: None,
            kamek_heap: None,
            kamek_region,
            kamek_hook: None,
            rwfc_payload: None,
            rwfc_base: None,
        };
        let mut manifest = Manifest::for_extracted_dir(&dir, Region::Korea.staticr_base());
        manifest.region = Some(Region::Korea);
        apply_mods(&mut manifest, &mods(None)).unwrap();
        let kamek = manifest.kamek.clone().unwrap();
        assert_eq!(kamek.region, Region::Korea);
        // No console placement is known outside PAL: the module is reserved statically.
        assert_eq!(kamek.placement(), (KAMEK_STATIC_BASE, None));
        // An explicit region is kept, even against the disc's.
        apply_mods(&mut manifest, &mods(Some(Region::Usa))).unwrap();
        assert_eq!(manifest.kamek.as_ref().unwrap().region, Region::Usa);
        // Without a known disc region, the module's region must be given.
        manifest.region = None;
        assert!(apply_mods(&mut manifest, &mods(None)).is_err());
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

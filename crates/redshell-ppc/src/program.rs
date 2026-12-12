//! The combined guest program: DOL plus pinned, relocated RELs, symbols and patches.

use crate::dol::Dol;
use crate::kamek::{GuestMemory, KamekBinary, LinkedKamek, Region};
use crate::manifest::{HleOverride, Manifest, Patch};
use crate::region_symbols::from_pal;
use crate::rel::{Rel, RelLayout};
use crate::symbols::{parse_symbols, SymbolKind};
use crate::wwfc::WwfcPayload;
use crate::{Error, Result, Section, SectionKind};
use std::collections::{BTreeMap, BTreeSet};
use std::path::Path;

#[derive(Debug, Clone)]
pub struct FunctionSymbol {
    pub name: String,
    pub size: Option<u32>,
}

#[derive(Debug, Clone)]
pub struct ModuleInfo {
    pub name: String,
    pub base: Option<u32>,
    pub code_bytes: u32,
    pub data_bytes: u32,
    pub bss: (u32, u32),
    pub relocations: usize,
    pub symbols: usize,
}

/// A DOL text or data section as the runtime loader copies it from the file.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DolSegment {
    pub file_offset: u32,
    pub address: u32,
    pub size: u32,
    pub code: bool,
}

/// A REL linked at its pinned address, with the metadata the runtime's `OSLink` needs.
#[derive(Debug, Clone)]
pub struct LoadedRel {
    pub name: String,
    pub id: u32,
    pub base: u32,
    pub bss: u32,
    pub bss_size: u32,
    pub prolog: Option<u32>,
    pub epilog: Option<u32>,
    pub unresolved: Option<u32>,
    /// The module file with every relocation applied, as it must be placed at `base`.
    pub image: Vec<u8>,
}

impl LoadedRel {
    /// File name of the relocated image written next to the generated code.
    pub fn image_file_name(&self) -> String {
        format!("{}.{:08X}.bin", self.name, self.base)
    }
}

/// A Kamek module linked at its pinned base, with what the runtime's loader needs.
#[derive(Debug, Clone)]
pub struct LoadedKamek {
    pub name: String,
    pub region: Region,
    /// The `blr` the runtime replaces with the module loader (`__RedShellKamekInit`).
    pub ctor_hook: u32,
    /// The `EGG::Heap*` the loader allocates the module from, if any.
    pub heap: Option<u32>,
    pub linked: LinkedKamek,
}

impl LoadedKamek {
    /// File name of the relocated image written next to the generated code.
    pub fn image_file_name(&self) -> String {
        format!("{}.{:08X}.bin", self.name, self.linked.base)
    }
}

/// Position-independent code whose `reg` holds `value` throughout `code` (GCC's
/// `-fPIC` keeps `.got2 + 0x8000` in r30); loads through it read the GOT in `got`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PicBase {
    pub code: std::ops::Range<u32>,
    pub reg: u32,
    pub value: u32,
    pub got: std::ops::Range<u32>,
}

/// A WWFC payload relocated at its pinned base, with its game patches applied to the image.
#[derive(Debug, Clone)]
pub struct LoadedWwfc {
    pub name: String,
    pub base: u32,
    pub payload: WwfcPayload,
    /// The relocated payload as the runtime places it at `base`.
    pub image: Vec<u8>,
    /// Patch records applied (the rest are disabled or have no address).
    pub applied: usize,
    /// Earlier (Riivolution or Kamek) patches a WWFC patch overwrote: (address, bytes).
    pub overrides: Vec<(u32, u32)>,
}

impl LoadedWwfc {
    /// File name of the relocated image written next to the generated code.
    pub fn image_file_name(&self) -> String {
        format!("{}.{:08X}.bin", self.name, self.base)
    }
}

/// Name of the HLE override the lifter adds at a Kamek module's constructor hook.
pub const KAMEK_INIT_HLE: &str = "__RedShellKamekInit";
/// Low memory (OS globals and loader scratch) ends where the DOL begins.
pub const LOW_MEMORY: std::ops::Range<u32> = 0x8000_0000..0x8000_4000;
const BLR: u32 = 0x4E80_0020;

#[derive(Debug, Clone, Default)]
pub struct Program {
    pub sections: Vec<Section>,
    pub entry: u32,
    /// Function symbols keyed by address.
    pub functions: BTreeMap<u32, FunctionSymbol>,
    /// Named data objects for source-level analysis of the linked image.
    pub objects: BTreeMap<u32, String>,
    /// Other known function entry points (REL prolog/epilog/unresolved).
    pub extra_entries: BTreeSet<u32>,
    /// `(site, target)` for relocated pointers into code (exact, from REL relocations).
    pub code_pointers: Vec<(u32, u32)>,
    /// `(site, target)` for unrelocated data words that look like code addresses (heuristic).
    pub scanned_code_pointers: Vec<(u32, u32)>,
    pub modules: Vec<ModuleInfo>,
    /// DOL sections with their file offsets, plus the DOL BSS range.
    pub dol_segments: Vec<DolSegment>,
    pub dol_bss: (u32, u32),
    /// Linked REL modules in manifest order.
    pub rels: Vec<LoadedRel>,
    /// Patches to loaded sections, in order, which the runtime re-applies after loading
    /// the unpatched DOL (REL and Kamek images already contain them).
    pub patches: Vec<(u32, Vec<u8>)>,
    /// Patches to low memory, which the runtime applies once the OS globals are set up.
    pub boot_patches: Vec<(u32, Vec<u8>)>,
    /// Conditional manifest patches whose `original` bytes did not match (address).
    pub skipped_patches: Vec<u32>,
    pub kamek: Option<LoadedKamek>,
    pub wwfc: Option<LoadedWwfc>,
    /// PIC registers of position-independent code (the WWFC payload), for jump tables.
    pub pic_bases: Vec<PicBase>,
    /// HLE overrides resolved to function addresses (address -> runtime handler name).
    pub hle: BTreeMap<u32, String>,
    /// HLE names from the manifest that matched no function symbol.
    pub hle_unresolved: Vec<String>,
    /// HLE overrides dropped because a patch rewrote their entry, so the patched guest
    /// code runs instead (address, name).
    pub hle_dropped: Vec<(u32, String)>,
    /// Patches inside the body of an HLE-overridden function, which never run (patch, name).
    pub hle_shadowed: Vec<(u32, String)>,
}

fn read(path: &Path) -> Result<Vec<u8>> {
    std::fs::read(path).map_err(|source| Error::Io { path: path.display().to_string(), source })
}

fn read_text(path: &Path) -> Result<String> {
    std::fs::read_to_string(path).map_err(|source| Error::Io { path: path.display().to_string(), source })
}

/// A function whose RMCP01 address identifies a module's PAL (decomp) symbol file.
struct PalMarker {
    name: &'static str,
    address: u32,
    /// RMCP01 address of the module's `.text`, which section-relative symbols count from.
    text: Option<u32>,
}

const DOL_MARKER: PalMarker = PalMarker { name: "IOS_Open", address: 0x8019_38F8, text: None };
/// StaticR's `.text` follows its 0xD4-byte header and section table.
const STATICR_MARKER: PalMarker =
    PalMarker { name: "_prolog", address: 0x8055_531C, text: Some(crate::manifest::STATICR_PAL_BASE + 0xD4) };

impl PalMarker {
    /// Where `symbol` is in RMCP01, if this were the module's PAL symbol file.
    fn pal_address(&self, symbol: &crate::symbols::Symbol) -> Option<u32> {
        if symbol.address >= 0x8000_0000 {
            return Some(symbol.address);
        }
        self.text.filter(|_| symbol.section == ".text").and_then(|text| text.checked_add(symbol.address))
    }
}

/// Conventional names decomp-toolkit gives the sections of a CodeWarrior REL.
fn rel_section_index(name: &str) -> Option<usize> {
    [".text", ".ctors", ".dtors", ".rodata", ".data", ".bss"].iter().position(|n| *n == name).map(|i| i + 1)
}

impl Program {
    pub fn load(manifest: &Manifest) -> Result<Self> {
        let dol_path = manifest.resolve(&manifest.dol.path);
        let dol = Dol::parse(&read(&dol_path)?)?;
        let mut program = Self::from_sections(dol.sections.clone(), dol.entry);
        program.dol_segments = dol
            .sections
            .iter()
            .zip(&dol.file_offsets)
            .map(|(s, &file_offset)| DolSegment {
                file_offset,
                address: s.address,
                size: s.size,
                code: s.kind == SectionKind::Code,
            })
            .collect();
        program.dol_bss = (dol.bss_address, dol.bss_size);
        if dol.bss_size != 0 {
            program.sections.push(Section {
                name: "bss".into(),
                kind: SectionKind::Bss,
                address: dol.bss_address,
                size: dol.bss_size,
                data: Vec::new(),
            });
        }
        let mut dol_info = ModuleInfo {
            name: file_name(&dol_path),
            base: None,
            code_bytes: dol.text_size(),
            data_bytes: dol.sections.iter().filter(|s| s.kind == SectionKind::Data).map(|s| s.size).sum(),
            bss: (dol.bss_address, dol.bss_size),
            relocations: 0,
            symbols: 0,
        };
        if let Some(symbols) = &manifest.dol.symbols {
            dol_info.symbols = program.add_symbols(
                &read_text(&manifest.resolve(symbols))?,
                manifest.region,
                &DOL_MARKER,
                |_, addr| Some(addr),
            )?;
        }
        program.modules.push(dol_info);
        let dol_sections = program.sections.len();

        for spec in &manifest.rels {
            let path = manifest.resolve(&spec.path);
            let rel = Rel::parse(redshell_disc::yaz0::decompress_if_needed(read(&path)?)?)?;
            let bss = match spec.bss {
                Some(bss) => bss,
                None => rel.default_bss_address(spec.base)?,
            };
            let layout = RelLayout { base: spec.base, bss };
            let linked = rel.link(layout)?;
            let mut info = ModuleInfo {
                name: file_name(&path),
                base: Some(spec.base),
                code_bytes: 0,
                data_bytes: 0,
                bss: (layout.bss, 0),
                relocations: linked.relocations_applied,
                symbols: 0,
            };
            for section in &linked.sections {
                match section.kind {
                    SectionKind::Code => info.code_bytes += section.size,
                    SectionKind::Data => info.data_bytes += section.size,
                    SectionKind::Bss => info.bss.1 += section.size,
                }
            }
            program.sections.extend(linked.sections.iter().cloned());
            program.extra_entries.extend([linked.prolog, linked.epilog, linked.unresolved].into_iter().flatten());
            let code_targets: Vec<_> =
                linked.pointers.iter().copied().filter(|&(_, target)| program.is_code(target)).collect();
            program.code_pointers.extend(code_targets);
            if let Some(symbols) = &spec.symbols {
                let text = read_text(&manifest.resolve(symbols))?;
                info.symbols = program.add_symbols(&text, manifest.region, &STATICR_MARKER, |section, addr| {
                    if addr >= 0x8000_0000 {
                        return Some(addr);
                    }
                    rel_section_index(section).and_then(|i| rel.section_address(layout, i)).map(|base| base + addr)
                })?;
            }
            program.rels.push(LoadedRel {
                name: info.name.clone(),
                id: rel.id,
                base: spec.base,
                bss: layout.bss,
                bss_size: info.bss.1,
                prolog: linked.prolog,
                epilog: linked.epilog,
                unresolved: linked.unresolved,
                image: linked.image,
            });
            program.modules.push(info);
        }

        // Patches go in before anything reads section contents, and into the REL images
        // too, so the runtime loads exactly the bytes that were lifted.
        for patch in &manifest.patches {
            program.apply_manifest_patch(patch)?;
        }
        let mut overrides = manifest.hle.clone();
        if let Some(spec) = &manifest.kamek {
            let path = manifest.resolve(&spec.path);
            let binary = KamekBinary::parse(crate::kamek::select_region(&read(&path)?, spec.region)?)?;
            let ctor_hook = spec.ctor_hook.unwrap_or(spec.region.default_ctor_hook());
            if program.word(ctor_hook) != Some(BLR) {
                return Err(Error::Manifest(format!(
                    "Kamek constructor hook {ctor_hook:#010x} is not a `blr` (wrong region or game?)"
                )));
            }
            let (base, heap) = spec.placement();
            let linked = program.add_kamek(&binary, base)?;
            program.modules.push(ModuleInfo {
                name: file_name(&path),
                base: Some(base),
                code_bytes: linked.ctor_start,
                data_bytes: linked.code_size - linked.ctor_start,
                bss: (linked.end(), linked.bss_size),
                relocations: binary.commands.len(),
                symbols: 0,
            });
            overrides.push(HleOverride { name: KAMEK_INIT_HLE.into(), address: Some(ctor_hook) });
            program.kamek = Some(LoadedKamek { name: file_name(&path), region: spec.region, ctor_hook, heap, linked });
        }
        // WWFC patches go last: on a console the payload applies them once online, over
        // whatever Riivolution and Kamek patched at boot.
        if let Some(spec) = &manifest.wwfc {
            let path = manifest.resolve(&spec.path);
            let payload = WwfcPayload::parse(&read(&path)?)?;
            // The payload patches the game build it was made for, named by its game code.
            if let Some(region) = manifest.region.filter(|r| !payload.name.starts_with(r.game_code())) {
                return Err(Error::Manifest(format!(
                    "WWFC payload {} is for {:?}, not {region}; use the payload the server sends {region}",
                    path.display(),
                    payload.name
                )));
            }
            program.add_wwfc(file_name(&path), payload, spec.base())?;
        }
        program.resolve_hle(&overrides)?;
        program.yield_patched_hle();
        // Data words in the DOL have no relocation info, so scan them for DOL code addresses.
        let payload_pointers = std::mem::take(&mut program.scanned_code_pointers);
        program.scanned_code_pointers = scan_data_for_code_pointers(&program.sections[..dol_sections]);
        program.scanned_code_pointers.extend(payload_pointers);
        Ok(program)
    }

    pub fn from_sections(sections: Vec<Section>, entry: u32) -> Self {
        Self { sections, entry, ..Self::default() }
    }

    /// Maps HLE overrides to function entry points, which become analysis entries.
    /// Names without a matching function symbol are recorded in `hle_unresolved`.
    pub fn resolve_hle(&mut self, overrides: &[HleOverride]) -> Result<()> {
        let mut by_name: BTreeMap<&str, Vec<u32>> = BTreeMap::new();
        for (&address, symbol) in &self.functions {
            by_name.entry(symbol.name.as_str()).or_default().push(address);
        }
        let mut resolved = BTreeMap::new();
        for entry in overrides {
            HleOverride::validate_name(&entry.name)?;
            // Pulsar also calls IOS_Open after its stack frame has been pushed.
            let second = entry.name == "IOS_Open_2ndInst";
            let name = if second { "IOS_Open" } else { entry.name.as_str() };
            let address = match (entry.address, by_name.get(name).map(Vec::as_slice)) {
                (None, Some([address])) if second => {
                    address.checked_add(4).ok_or_else(|| Error::Manifest("IOS_Open offset overflows".into()))?
                }
                (Some(address), _) => address,
                (None, Some([address])) => *address,
                (None, Some(addresses)) => {
                    return Err(Error::Manifest(format!(
                        "HLE name `{}` matches {} functions; give its address explicitly",
                        entry.name,
                        addresses.len()
                    )))
                }
                (None, None) => {
                    if !self.hle_unresolved.contains(&entry.name) {
                        self.hle_unresolved.push(entry.name.clone());
                    }
                    continue;
                }
            };
            if !self.is_code(address) || address % 4 != 0 {
                return Err(Error::Manifest(format!("HLE `{}` at {address:#010x} is not code", entry.name)));
            }
            if let Some(previous) = resolved.insert(address, entry.name.clone()) {
                if previous != entry.name {
                    return Err(Error::Manifest(format!(
                        "HLE names `{previous}` and `{}` both resolve to {address:#010x}",
                        entry.name
                    )));
                }
            }
        }
        self.extra_entries.extend(resolved.keys().copied());
        self.hle = resolved;
        Ok(())
    }

    fn add_symbols(
        &mut self,
        text: &str,
        region: Option<Region>,
        marker: &PalMarker,
        resolve: impl Fn(&str, u32) -> Option<u32>,
    ) -> Result<usize> {
        let symbols = parse_symbols(text)?;
        // Recognize the public RMCP01 files by the marker's PAL address, absolute or
        // section-relative. Symbols for the disc's own build need no translation.
        let mut translate = None;
        if let (Some(target), Some(found)) =
            (region, symbols.iter().find(|s| s.name == marker.name && s.kind == SymbolKind::Function))
        {
            if marker.pal_address(found) == Some(marker.address) {
                translate = Some(target).filter(|&r| r != Region::Pal);
            } else if found.address >= 0x8000_0000
                && Region::ALL
                    .into_iter()
                    .any(|r| r != target && from_pal(r, marker.address, None) == Some(found.address))
            {
                return Err(Error::Manifest(format!(
                    "{} at {:#010x} belongs to another disc region, expected {target} or PAL symbols",
                    found.name, found.address
                )));
            }
        }
        let mut count = 0;
        for symbol in symbols {
            // PAL symbols outside the ranges known to match the target build are dropped.
            let address = match translate {
                Some(region) => marker.pal_address(&symbol).and_then(|a| from_pal(region, a, symbol.size)),
                None => resolve(&symbol.section, symbol.address),
            };
            let Some(address) = address else { continue };
            match symbol.kind {
                SymbolKind::Function if self.is_code(address) => {
                    self.functions.insert(address, FunctionSymbol { name: symbol.name, size: symbol.size });
                    count += 1;
                }
                SymbolKind::Object if !symbol.name.starts_with("lbl_") && !self.is_code(address) => {
                    self.objects.insert(address, symbol.name);
                }
                _ => {}
            }
        }
        Ok(count)
    }

    fn apply_manifest_patch(&mut self, patch: &Patch) -> Result<()> {
        let data = patch.data()?;
        if !patch.original.is_empty() {
            let mut current = vec![0; patch.original.len()];
            // Original bytes can only be checked against loaded sections, not low memory.
            if self.read(patch.address, &mut current).is_err() || current != patch.original {
                self.skipped_patches.push(patch.address);
                return Ok(());
            }
        }
        self.write(patch.address, &data)
    }

    /// The loaded section holding all of `[address, address + len)`, except BSS.
    fn data_section(&self, address: u32, len: usize) -> Option<usize> {
        let last = address.checked_add(u32::try_from(len.max(1) - 1).ok()?)?;
        self.sections.iter().position(|s| s.kind != SectionKind::Bss && s.contains(address) && s.contains(last))
    }

    /// Links a Kamek module at `base`: its game patches go through `write`, and its code,
    /// data and BSS become sections whose entry points and pointers seed the analysis.
    fn add_kamek(&mut self, binary: &KamekBinary, base: u32) -> Result<LinkedKamek> {
        let end = u64::from(base) + u64::from(binary.code_size) + u64::from(binary.bss_size);
        if let Some(other) = self.sections.iter().find(|s| u64::from(s.address) < end && s.end() > base) {
            return Err(Error::Manifest(format!("Kamek module at {base:#010x} overlaps section {}", other.name)));
        }
        let linked = binary.link(base, self)?;
        let ctors = linked.ctor_start as usize;
        let parts =
            [("kamek.text", SectionKind::Code, 0, ctors), ("kamek.data", SectionKind::Data, ctors, linked.image.len())];
        for (name, kind, start, stop) in parts.into_iter().filter(|p| p.2 < p.3) {
            self.sections.push(Section {
                name: name.into(),
                kind,
                address: base + start as u32,
                size: (stop - start) as u32,
                data: linked.image[start..stop].to_vec(),
            });
        }
        if linked.bss_size != 0 {
            self.sections.push(Section {
                name: "kamek.bss".into(),
                kind: SectionKind::Bss,
                address: linked.end(),
                size: linked.bss_size,
                data: Vec::new(),
            });
        }
        let code_targets: Vec<u32> =
            linked.ctors.iter().chain(&linked.targets).copied().filter(|&t| self.is_code(t)).collect();
        self.extra_entries.extend(code_targets);
        let pointers: Vec<_> = linked.pointers.iter().copied().filter(|&(_, t)| self.is_code(t)).collect();
        self.code_pointers.extend(pointers);
        Ok(linked)
    }

    /// Places a WWFC payload at `base`: relocates it, adds its header and tables, code
    /// and data as sections, applies its game patches and seeds the analysis with its
    /// entry points, constructors, relocated pointers and patch destinations.
    fn add_wwfc(&mut self, name: String, payload: WwfcPayload, base: u32) -> Result<()> {
        let size = payload.size();
        let end = u64::from(base) + u64::from(size);
        if !base.is_multiple_of(32) || base < LOW_MEMORY.end || end > 0x8180_0000 {
            return Err(Error::Manifest(format!("WWFC payload base {base:#010x} is not 32-byte aligned in MEM1")));
        }
        if let Some(other) = self.sections.iter().find(|s| u64::from(s.address) < end && s.end() > base) {
            return Err(Error::Manifest(format!("WWFC payload at {base:#010x} overlaps section {}", other.name)));
        }
        let image = payload.relocate(base)?;
        let pointers: Vec<(u32, u32)> =
            payload.pointer_sites().into_iter().map(|site| (base + site, crate::be32(&image, site as usize))).collect();
        let records: Vec<_> = payload.patches.iter().filter(|p| !p.skipped()).copied().collect();
        let entries = [payload.static_entry, payload.entry_point, payload.entry_point_no_got, payload.function_exec]
            .into_iter()
            .chain(payload.ctors())
            .map(|offset| base + offset)
            .chain(records.iter().filter_map(|r| r.destination(base)));
        let entries: Vec<u32> = entries.collect();
        for (offset, symbol) in [
            (payload.static_entry, "wwfc_static_entry"),
            (payload.entry_point, "wwfc_payload_entry"),
            (payload.entry_point_no_got, "wwfc_payload_entry_no_got"),
            (payload.function_exec, "wwfc_function_exec"),
        ] {
            self.functions.entry(base + offset).or_insert(FunctionSymbol { name: symbol.into(), size: None });
        }
        let parts = [
            ("wwfc.header", SectionKind::Data, 0, payload.ctors_end),
            ("wwfc.text", SectionKind::Code, payload.ctors_end, payload.executable_end),
            ("wwfc.data", SectionKind::Data, payload.executable_end, size),
        ];
        for (section, kind, start, stop) in parts.into_iter().filter(|p| p.2 < p.3) {
            self.sections.push(Section {
                name: section.into(),
                kind,
                address: base + start,
                size: stop - start,
                data: image[start as usize..stop as usize].to_vec(),
            });
        }
        // The payload is built with GCC -fPIC: r30 holds .got2 + 0x8000 in its functions.
        self.pic_bases.push(PicBase {
            code: base + payload.ctors_end..base + payload.executable_end,
            reg: 30,
            value: base + payload.got.0 + 0x8000,
            got: base + payload.got.0..base + payload.got.1,
        });
        self.wwfc = Some(LoadedWwfc { name, base, payload, image, applied: records.len(), overrides: Vec::new() });

        let earlier = self.patches.len();
        let mut overrides = Vec::new();
        for record in &records {
            let writes = record.writes(base, |at, len| {
                let mut bytes = vec![0; len];
                self.read(at, &mut bytes).map(|()| bytes)
            })?;
            for (at, bytes) in writes {
                let len = bytes.len() as u32;
                if self.patches[..earlier].iter().any(|(p, b)| *p < at + len && at < p + b.len() as u32) {
                    overrides.push((at, len));
                }
                self.write(at, &bytes)?;
            }
        }
        self.wwfc.as_mut().unwrap().overrides = overrides;
        let entries: Vec<u32> = entries.into_iter().filter(|&t| self.is_code(t)).collect();
        self.extra_entries.extend(entries);
        // GOT entries and fixups also point at data inside text (PIC offset words, data
        // the game keeps in its text sections), so they are only candidate entry points.
        let pointers: Vec<_> = pointers.into_iter().filter(|&(_, t)| t.is_multiple_of(4) && self.is_code(t)).collect();
        self.scanned_code_pointers.extend(pointers);
        Ok(())
    }

    /// Drops HLE overrides whose entry instruction a patch rewrote (a hook installed at
    /// the function start must run instead of the handler), and records patches that
    /// land inside other overridden bodies, which never run.
    fn yield_patched_hle(&mut self) {
        let patched = |start: u32, end: u32| {
            self.patches.iter().any(|(at, bytes)| *at < end && start < at.saturating_add(bytes.len() as u32))
        };
        let dropped: Vec<u32> = self
            .hle
            .iter()
            .filter(|&(&address, name)| name != KAMEK_INIT_HLE && patched(address, address + 4))
            .map(|(&address, _)| address)
            .collect();
        for address in dropped {
            let name = self.hle.remove(&address).unwrap();
            self.hle_dropped.push((address, name));
        }
        for (at, _) in &self.patches {
            let Some((&start, symbol)) = self.functions.range(..=*at).next_back() else { continue };
            let inside = symbol.size.is_some_and(|size| *at < start.saturating_add(size));
            if let Some(name) = self.hle.get(&start).filter(|_| inside && *at >= start + 4) {
                self.hle_shadowed.push((*at, name.clone()));
            }
        }
    }

    pub fn code_sections(&self) -> impl Iterator<Item = &Section> {
        self.sections.iter().filter(|s| s.kind == SectionKind::Code)
    }

    pub fn code_section(&self, address: u32) -> Option<&Section> {
        self.code_sections().find(|s| s.contains(address))
    }

    pub fn is_code(&self, address: u32) -> bool {
        self.code_section(address).is_some()
    }

    pub fn word(&self, address: u32) -> Option<u32> {
        self.sections.iter().find(|s| s.contains(address)).and_then(|s| s.word(address))
    }
}

impl GuestMemory for Program {
    fn read(&self, address: u32, out: &mut [u8]) -> Result<()> {
        let section = self.data_section(address, out.len()).ok_or_else(|| {
            Error::Manifest(format!("cannot read {} bytes at {address:#010x}: not in a loaded section", out.len()))
        })?;
        let section = &self.sections[section];
        let offset = (address - section.address) as usize;
        out.copy_from_slice(&section.data[offset..offset + out.len()]);
        Ok(())
    }

    /// Patches a loaded section (and the REL image it belongs to) or records a low-memory patch.
    fn write(&mut self, address: u32, bytes: &[u8]) -> Result<()> {
        if bytes.is_empty() {
            return Ok(());
        }
        let Some(index) = self.data_section(address, bytes.len()) else {
            let end = u64::from(address) + bytes.len() as u64;
            if LOW_MEMORY.contains(&address) && end <= u64::from(LOW_MEMORY.end) {
                self.boot_patches.push((address, bytes.to_vec()));
                return Ok(());
            }
            return Err(Error::Manifest(format!(
                "patch of {} bytes at {address:#010x} is not inside a loaded section or low memory",
                bytes.len()
            )));
        };
        let section = &mut self.sections[index];
        let offset = (address - section.address) as usize;
        section.data[offset..offset + bytes.len()].copy_from_slice(bytes);
        // Keep the images the runtime loads in step with the lifted sections.
        let images = self
            .rels
            .iter_mut()
            .map(|rel| (rel.base, &mut rel.image))
            .chain(self.kamek.as_mut().map(|k| (k.linked.base, &mut k.linked.image)))
            .chain(self.wwfc.as_mut().map(|w| (w.base, &mut w.image)));
        for (base, image) in images {
            let Some(offset) = address.checked_sub(base).map(|o| o as usize) else { continue };
            if let Some(image) = image.get_mut(offset..offset + bytes.len()) {
                image.copy_from_slice(bytes);
            }
        }
        self.patches.push((address, bytes.to_vec()));
        Ok(())
    }
}

fn scan_data_for_code_pointers(sections: &[Section]) -> Vec<(u32, u32)> {
    let is_code = |address: u32| sections.iter().any(|s| s.kind == SectionKind::Code && s.contains(address));
    let mut pointers = Vec::new();
    for section in sections.iter().filter(|s| s.kind == SectionKind::Data) {
        for (site, value) in section.words() {
            if value.is_multiple_of(4) && is_code(value) {
                pointers.push((site, value));
            }
        }
    }
    pointers
}

fn file_name(path: &Path) -> String {
    path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::dol::build_dol_for_tests;
    use crate::manifest::{ModuleFile, Patch};
    use crate::rel::{build_rel_for_tests, R_PPC_ADDR32, R_PPC_REL24};

    const REL_BASE: u32 = 0x8050_0000;

    /// Writes a DOL, a REL with symbols, and returns a manifest loading them from `dir`.
    fn write_test_modules(dir: &Path) -> Manifest {
        std::fs::create_dir_all(dir).unwrap();
        let text = [0x4E, 0x80, 0x00, 0x20, 0x4E, 0x80, 0x00, 0x20];
        let data = 0x8000_4004u32.to_be_bytes();
        std::fs::write(dir.join("main.dol"), build_dol_for_tests(0x8000_4000, &text, 0x8000_5000, &data)).unwrap();
        let rel_code = [0x48, 0, 0, 1, 0x4E, 0x80, 0x00, 0x20];
        let rel = build_rel_for_tests(
            &rel_code,
            &[0; 4],
            &[(0, 1, 0, R_PPC_REL24, 0, 0x8000_4004), (7, 2, 0, R_PPC_ADDR32, 1, 4)],
        );
        std::fs::write(dir.join("mod.rel"), &rel).unwrap();
        std::fs::write(dir.join("dol.txt"), "f = .text:0x80004000; // type:function size:0x4\n").unwrap();
        std::fs::write(dir.join("rel.txt"), "g = .text:0x4; // type:function size:0x4\n").unwrap();
        Manifest {
            root: dir.to_path_buf(),
            region: None,
            dol: ModuleFile { path: "main.dol".into(), symbols: Some("dol.txt".into()) },
            rels: vec![crate::manifest::RelModule {
                path: "mod.rel".into(),
                base: REL_BASE,
                bss: None,
                symbols: Some("rel.txt".into()),
            }],
            patches: Vec::new(),
            hle: Vec::new(),
            kamek: None,
            wwfc: None,
        }
    }

    fn test_dir(name: &str) -> std::path::PathBuf {
        std::env::temp_dir().join(format!("redshell-program-{name}-{}", std::process::id()))
    }

    #[test]
    fn pal_boot_symbols_follow_the_disc_and_ios_second_entry() {
        let dol = "IOS_Open = .text:0x801938F8; // type:function size:0x120\n\
                   __AXGetPBs = .text:0x80127AB8; // type:function size:0x8";
        let rel = "_prolog = .text:0x8055531C; // type:function size:0x4C";
        let handlers = HleOverride::parse_list("IOS_Open\nIOS_Open_2ndInst\n_prolog").unwrap();
        for (region, ios, ax, prolog) in [
            (Region::Pal, 0x801938F8, 0x80127AB8, 0x8055531C),
            (Region::Usa, 0x80193858, 0x80127A18, 0x8054F2FC),
            (Region::Japan, 0x80193818, 0x801279D8, 0x80554C9C),
            (Region::Korea, 0x80193C54, 0x80127B30, 0x80543374),
        ] {
            let code = Section {
                name: ".text".into(),
                kind: SectionKind::Code,
                address: 0x80004000,
                size: 0x900000,
                data: vec![],
            };
            let mut program = Program::from_sections(vec![code], ios);
            let direct = |_: &str, addr| Some(addr);
            program.add_symbols(dol, Some(region), &DOL_MARKER, direct).unwrap();
            program.add_symbols(rel, Some(region), &STATICR_MARKER, direct).unwrap();
            program.resolve_hle(&handlers).unwrap();
            assert_eq!(program.functions[&ax].name, "__AXGetPBs");
            assert_eq!(program.hle[&ios], "IOS_Open");
            assert_eq!(program.hle[&(ios + 4)], "IOS_Open_2ndInst");
            assert_eq!(program.hle[&prolog], "_prolog");
            // Section-relative PAL symbols count from RMCP01's StaticR text, not this disc's.
            let relative = "_prolog = .text:0x44F68; // type:function size:0x4C\n\
                            lbl = .data:0x10; // type:function size:0x4";
            let disc_text =
                |section: &str, offset| (section == ".text").then_some(region.staticr_base() + 0xD4 + offset);
            let mut from_relative = Program::from_sections(program.sections.clone(), ios);
            assert_eq!(from_relative.add_symbols(relative, Some(region), &STATICR_MARKER, disc_text).unwrap(), 1);
            assert_eq!(from_relative.functions[&prolog].name, "_prolog");
            let native = format!("IOS_Open = .text:{ios:#x}; // type:function");
            assert_eq!(program.add_symbols(&native, Some(region), &DOL_MARKER, direct).unwrap(), 1);
            assert_eq!(program.functions.len(), 3);
            if region != Region::Pal {
                assert!(program.add_symbols(&native, Some(Region::Pal), &DOL_MARKER, direct).is_err());
            }
        }
    }

    #[test]
    fn loads_dol_rel_symbols_and_patches_from_a_manifest() {
        let dir = test_dir("load");
        let mut manifest = write_test_modules(&dir);
        manifest.patches.push(Patch::words(0x8000_4000, vec![0x6000_0000]));
        // A Riivolution-style conditional patch for another region: its original bytes differ.
        manifest.patches.push(Patch { original: vec![0x4E, 0x80, 0, 0x21], ..Patch::words(0x8000_4004, vec![0]) });
        let program = Program::load(&manifest).unwrap();
        let rel_text = program.sections.iter().find(|s| s.name == "rel7.s1").unwrap().address;
        assert_eq!(program.word(0x8000_4000), Some(0x6000_0000));
        assert_eq!(program.word(0x8000_4004), Some(0x4E80_0020));
        assert_eq!(program.skipped_patches, vec![0x8000_4004]);
        assert_eq!(program.functions[&0x8000_4000].name, "f");
        assert_eq!(program.functions[&(rel_text + 4)].name, "g");
        assert!(program.scanned_code_pointers.contains(&(0x8000_5000, 0x8000_4004)));
        assert!(program.code_pointers.iter().any(|&(_, t)| t == rel_text + 4));
        assert_eq!(program.modules.len(), 2);
        let rel = &program.rels[0];
        assert_eq!((rel.base, rel.id, rel.bss_size), (REL_BASE, 7, 0x40));
        assert_eq!(rel.image_file_name(), format!("mod.rel.{REL_BASE:08X}.bin"));
        assert_eq!(program.dol_segments.len(), 2);
        assert_eq!(
            program.dol_segments[0],
            DolSegment { file_offset: 0x100, address: 0x8000_4000, size: 8, code: true }
        );
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn patches_reach_rel_images_and_the_pointer_scan() {
        let dir = test_dir("patch");
        let mut manifest = write_test_modules(&dir);
        let unpatched = Program::load(&manifest).unwrap();
        let rel_text = unpatched.sections.iter().find(|s| s.name == "rel7.s1").unwrap().address;
        manifest.patches = vec![
            Patch::words(rel_text + 4, vec![0x6000_0000]),
            Patch::words(0x8000_5000, vec![0x8000_4000]),
            Patch::bytes(0x8000_5002, vec![0x40]),
            Patch::bytes(0x8000_1200, vec![1]),
        ];
        let program = Program::load(&manifest).unwrap();
        assert_eq!(program.word(rel_text + 4), Some(0x6000_0000));
        let (base, image) = (program.rels[0].base, &program.rels[0].image);
        let at = (rel_text + 4 - base) as usize;
        assert_eq!(image[at..at + 4], 0x6000_0000u32.to_be_bytes());
        // The relocated branch before the patch is unchanged in both copies.
        let first = (rel_text - base) as usize;
        assert_eq!(image[first..first + 4], unpatched.rels[0].image[first..first + 4]);
        assert_eq!(program.scanned_code_pointers, vec![(0x8000_5000, 0x8000_4000)]);
        assert_eq!(
            program.patches,
            vec![(rel_text + 4, vec![0x60, 0, 0, 0]), (0x8000_5000, vec![0x80, 0, 0x40, 0]), (0x8000_5002, vec![0x40])]
        );
        // Low memory is not part of the image: the runtime writes it at boot.
        assert_eq!(program.boot_patches, vec![(0x8000_1200, vec![1])]);

        for bad in [Patch::words(0x8000_6000, vec![0]), Patch::bytes(0x8000_3FFF, vec![0, 0])] {
            manifest.patches = vec![bad];
            assert!(Program::load(&manifest).is_err());
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn resolves_hle_overrides_by_name_or_address() {
        let dir = test_dir("hle");
        let mut manifest = write_test_modules(&dir);
        manifest.hle = vec![
            HleOverride { name: "f".into(), address: None },
            HleOverride { name: "Explicit".into(), address: Some(0x8000_4004) },
            HleOverride { name: "Missing".into(), address: None },
            HleOverride { name: "Missing".into(), address: None },
        ];
        let program = Program::load(&manifest).unwrap();
        assert_eq!(program.hle, BTreeMap::from([(0x8000_4000, "f".into()), (0x8000_4004, "Explicit".into())]));
        assert_eq!(program.hle_unresolved, vec!["Missing".to_string()]);
        assert!(program.extra_entries.contains(&0x8000_4004));

        // Names end up in generated C++, so a manifest cannot smuggle in a line break.
        manifest.hle = vec![HleOverride { name: "f\nint injected;".into(), address: Some(0x8000_4004) }];
        assert!(Program::load(&manifest).is_err());

        manifest.hle = vec![HleOverride { name: "Data".into(), address: Some(0x8000_5000) }];
        assert!(Program::load(&manifest).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn links_kamek_modules_and_yields_hooked_hle_functions() {
        use crate::kamek::tests::build;
        const BASE: u32 = 0x8010_0000;
        let dir = test_dir("kamek");
        let mut manifest = write_test_modules(&dir);
        // Module: [0] bl f+4; [4] blr | .ctors: [8] -> module+0 | [C] data.
        let commands: &[(u8, Option<u32>, u32, &[u32])] = &[
            (10, None, 0, &[0x8000_4004]),
            (1, None, 8, &[0]),
            (64, Some(0x8000_4000), 0, &[0]), // hooks f's first instruction
            (32, Some(0x8000_1614), 0, &[0xDEAD_BEEF]),
            (34, Some(0x8000_5001), 0, &[0x77]),
        ];
        std::fs::write(dir.join("Code.pul"), build(&[0x4800_0001, 0x4E80_0020, 0, 0x1234], (8, 0xC), 0x10, commands))
            .unwrap();
        manifest.kamek = Some(crate::manifest::KamekModule {
            path: "Code.pul".into(),
            region: Region::Pal,
            base: Some(BASE),
            heap: Some(0x8000_5000),
            ctor_hook: Some(0x8000_4004),
        });
        manifest.hle = vec![HleOverride { name: "f".into(), address: None }];
        let program = Program::load(&manifest).unwrap();

        let kamek = program.kamek.as_ref().unwrap();
        assert_eq!((kamek.ctor_hook, kamek.linked.ctors.as_slice()), (0x8000_4004, &[BASE][..]));
        assert_eq!(kamek.heap, Some(0x8000_5000));
        assert_eq!(kamek.image_file_name(), format!("Code.pul.{BASE:08X}.bin"));
        assert_eq!(program.word(BASE), Some(0x4800_0001 | (0x8000_4004u32.wrapping_sub(BASE) & 0x03FF_FFFC)));
        assert_eq!(program.word(0x8000_4000), Some(0x4800_0000 | (BASE - 0x8000_4000)));
        assert_eq!(program.boot_patches, vec![(0x8000_1614, 0xDEAD_BEEFu32.to_be_bytes().to_vec())]);
        assert!(program.patches.contains(&(0x8000_5001, vec![0x77])));
        let kinds: Vec<_> = program
            .sections
            .iter()
            .filter(|s| s.name.starts_with("kamek"))
            .map(|s| (s.kind, s.address, s.size))
            .collect();
        assert_eq!(
            kinds,
            vec![(SectionKind::Code, BASE, 8), (SectionKind::Data, BASE + 8, 8), (SectionKind::Bss, BASE + 0x10, 0x10)]
        );
        assert!(program.extra_entries.contains(&BASE));
        assert!(program.code_pointers.contains(&(BASE + 8, BASE)));
        // The hook replaces f's entry, so its HLE handler yields to the patched code; the
        // module loader takes the constructor hook.
        assert_eq!(program.hle_dropped, vec![(0x8000_4000, "f".to_string())]);
        assert_eq!(program.hle, BTreeMap::from([(0x8000_4004, KAMEK_INIT_HLE.to_string())]));
        let analysis = crate::analysis::analyze(&program);
        assert!(analysis.function_starts().contains(&BASE));
        assert!(analysis.bad_targets.is_empty(), "{:?}", analysis.bad_targets);

        // The constructor hook must be the `blr` the loader replaces.
        manifest.kamek.as_mut().unwrap().ctor_hook = Some(0x8000_4000);
        assert!(Program::load(&manifest).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn lifts_wwfc_payloads_at_a_pinned_base() {
        use crate::wwfc::tests::{build, CODE, CTORS, DATA, SIZE};
        const BASE: u32 = crate::wwfc::DEFAULT_BASE;
        let dir = test_dir("wwfc");
        let mut manifest = write_test_modules(&dir);
        // The payload hooks f (0x80004000) with `bl hook` and writes a word over DOL data.
        std::fs::write(dir.join("payload.bin"), build(0x8000_4000, 0x8000_5000)).unwrap();
        manifest.wwfc = Some(crate::manifest::WwfcModule { path: "payload.bin".into(), base: None });
        // Riivolution patched that word first; WWFC takes precedence, as on a console.
        manifest.patches.push(Patch::words(0x8000_5000, vec![0x3860_0001]));
        manifest.hle = vec![HleOverride { name: "f".into(), address: None }];
        let program = Program::load(&manifest).unwrap();

        let wwfc = program.wwfc.as_ref().unwrap();
        assert_eq!((wwfc.base, wwfc.applied, wwfc.image_file_name()), (BASE, 2, "payload.bin.81680000.bin".into()));
        assert_eq!(wwfc.overrides, vec![(0x8000_5000, 4)]);
        let hook = BASE + CODE + 0x10;
        assert_eq!(program.word(0x8000_4000), Some(0x4800_0001 | (hook - 0x8000_4000)));
        assert_eq!(program.word(0x8000_5000), Some(0x6000_0000));
        assert_eq!(program.patches.last(), Some(&(0x8000_5000, vec![0x60, 0, 0, 0])));
        // The relocated image and the sections agree.
        assert_eq!(program.word(BASE + DATA + 4), Some(hook));
        assert_eq!(crate::be32(&wwfc.image, (DATA + 4) as usize), hook);
        let kinds: Vec<_> = program
            .sections
            .iter()
            .filter(|s| s.name.starts_with("wwfc"))
            .map(|s| (s.kind, s.address, s.size))
            .collect();
        assert_eq!(
            kinds,
            vec![
                (SectionKind::Data, BASE, CTORS + 8),
                (SectionKind::Code, BASE + CTORS + 8, DATA - CTORS - 8),
                (SectionKind::Data, BASE + DATA, SIZE - DATA)
            ]
        );
        for entry in [BASE + CODE, BASE + CODE + 8, hook] {
            assert!(program.extra_entries.contains(&entry), "{entry:#x}");
        }
        assert!(program.scanned_code_pointers.contains(&(BASE + DATA + 4, hook)));
        assert_eq!(program.functions[&(BASE + CODE + 8)].name, "wwfc_static_entry");
        assert_eq!(program.pic_bases[0].value, BASE + crate::wwfc::tests::GOT + 0x8000);
        // The hook replaces f's entry, so its HLE handler yields to the patched code.
        assert_eq!(program.hle_dropped, vec![(0x8000_4000, "f".to_string())]);

        let analysis = crate::analysis::analyze(&program);
        assert!(analysis.function_starts().is_superset(&BTreeSet::from([BASE + CODE, BASE + CODE + 8, hook])));
        assert!(analysis.unsupported.is_empty(), "{:x?}", analysis.unsupported);
        assert!(analysis.bad_targets.is_empty(), "{:x?}", analysis.bad_targets);
        let files = crate::codegen::generate(&program, &analysis, &Default::default()).unwrap();
        let layout = &files.iter().find(|f| f.name == "guest_layout.cpp").unwrap().contents;
        let bytes = |digest: &[u8]| digest.iter().map(|b| format!("0x{b:02X}")).collect::<Vec<_>>().join(", ");
        let expected = format!(
            "constexpr GuestWwfc kWwfc{{\"payload.bin.81680000.bin\", 0x81680000u, 0x{SIZE:08X}u, 0x{CODE:08X}u, \
             0x{:08X}u, 0x00001001u, {{{}}}, {{{}}}}};",
            CODE + 8,
            bytes(&wwfc.payload.body_sha256),
            bytes(&crate::wwfc::sha256(&wwfc.image))
        );
        assert!(layout.contains(&expected), "{layout}");
        assert!(layout.contains("kBootPatches, nullptr, &kWwfc};"), "{layout}");

        // A payload is refused for a disc of another region: the test payload is RMCPD00.
        manifest.region = Some(crate::region::Region::Pal);
        assert!(Program::load(&manifest).is_ok());
        manifest.region = Some(crate::region::Region::Usa);
        let error = Program::load(&manifest).unwrap_err().to_string();
        assert!(error.contains("\"RMCPD00\", not RMCE01"), "{error}");
        manifest.region = None;

        // The base must be aligned, in MEM1 and clear of the image.
        for base in [BASE + 4, 0x8000_4000, 0x817F_FFE0] {
            manifest.wwfc.as_mut().unwrap().base = Some(base);
            assert!(Program::load(&manifest).is_err(), "{base:#x}");
        }
        std::fs::remove_dir_all(&dir).unwrap();
    }
}

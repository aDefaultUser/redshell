//! The combined guest program: DOL plus pinned, relocated RELs, symbols and patches.

use crate::dol::Dol;
use crate::manifest::{HleOverride, Manifest};
use crate::rel::{Rel, RelLayout};
use crate::symbols::{parse_symbols, SymbolKind};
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

#[derive(Debug, Clone, Default)]
pub struct Program {
    pub sections: Vec<Section>,
    pub entry: u32,
    /// Function symbols keyed by address.
    pub functions: BTreeMap<u32, FunctionSymbol>,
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
    /// Manifest patches, which the runtime re-applies after loading the unpatched DOL.
    pub patches: Vec<(u32, u32)>,
    /// HLE overrides resolved to function addresses (address -> runtime handler name).
    pub hle: BTreeMap<u32, String>,
    /// HLE names from the manifest that matched no function symbol.
    pub hle_unresolved: Vec<String>,
}

fn read(path: &Path) -> Result<Vec<u8>> {
    std::fs::read(path).map_err(|source| Error::Io { path: path.display().to_string(), source })
}

fn read_text(path: &Path) -> Result<String> {
    std::fs::read_to_string(path).map_err(|source| Error::Io { path: path.display().to_string(), source })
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
            dol_info.symbols = program.add_symbols(&read_text(&manifest.resolve(symbols))?, |_, addr| Some(addr))?;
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
                info.symbols = program.add_symbols(&text, |section, addr| {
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
            program.apply_patch(patch.address, &patch.words)?;
            program.patches.extend((0u32..).zip(&patch.words).map(|(i, &word)| (patch.address + i * 4, word)));
        }
        program.resolve_hle(&manifest.hle)?;
        // Data words in the DOL have no relocation info, so scan them for DOL code addresses.
        program.scanned_code_pointers = scan_data_for_code_pointers(&program.sections[..dol_sections]);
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
            let address = match (entry.address, by_name.get(entry.name.as_str()).map(Vec::as_slice)) {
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

    fn add_symbols(&mut self, text: &str, resolve: impl Fn(&str, u32) -> Option<u32>) -> Result<usize> {
        let mut count = 0;
        for symbol in parse_symbols(text)? {
            let Some(address) = resolve(&symbol.section, symbol.address) else { continue };
            match symbol.kind {
                SymbolKind::Function if self.is_code(address) => {
                    self.functions.insert(address, FunctionSymbol { name: symbol.name, size: symbol.size });
                    count += 1;
                }
                _ => {}
            }
        }
        Ok(count)
    }

    fn apply_patch(&mut self, address: u32, words: &[u32]) -> Result<()> {
        for (i, word) in words.iter().enumerate() {
            let outside = || Error::Manifest(format!("patch word {i} at {address:#x} is not inside a loaded section"));
            let at = u32::try_from(i).ok().and_then(|i| address.checked_add(i.checked_mul(4)?)).ok_or_else(outside)?;
            let last = at.checked_add(3).ok_or_else(outside)?;
            let section = self
                .sections
                .iter_mut()
                .find(|s| s.kind != SectionKind::Bss && s.contains(at) && s.contains(last))
                .ok_or_else(outside)?;
            let offset = (at - section.address) as usize;
            section.data[offset..offset + 4].copy_from_slice(&word.to_be_bytes());
            for rel in &mut self.rels {
                let Some(offset) = at.checked_sub(rel.base).map(|o| o as usize) else { continue };
                if let Some(bytes) = rel.image.get_mut(offset..offset + 4) {
                    bytes.copy_from_slice(&word.to_be_bytes());
                }
            }
        }
        Ok(())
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
            dol: ModuleFile { path: "main.dol".into(), symbols: Some("dol.txt".into()) },
            rels: vec![crate::manifest::RelModule {
                path: "mod.rel".into(),
                base: REL_BASE,
                bss: None,
                symbols: Some("rel.txt".into()),
            }],
            patches: Vec::new(),
            hle: Vec::new(),
        }
    }

    fn test_dir(name: &str) -> std::path::PathBuf {
        std::env::temp_dir().join(format!("redshell-program-{name}-{}", std::process::id()))
    }

    #[test]
    fn loads_dol_rel_symbols_and_patches_from_a_manifest() {
        let dir = test_dir("load");
        let mut manifest = write_test_modules(&dir);
        manifest.patches.push(Patch { address: 0x8000_4000, words: vec![0x6000_0000], comment: None });
        let program = Program::load(&manifest).unwrap();
        let rel_text = program.sections.iter().find(|s| s.name == "rel7.s1").unwrap().address;
        assert_eq!(program.word(0x8000_4000), Some(0x6000_0000));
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
            Patch { address: rel_text + 4, words: vec![0x6000_0000], comment: None },
            Patch { address: 0x8000_5000, words: vec![0x8000_4000], comment: None },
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
        assert_eq!(program.patches, vec![(rel_text + 4, 0x6000_0000), (0x8000_5000, 0x8000_4000)]);

        manifest.patches = vec![Patch { address: 0x8000_6000, words: vec![0], comment: None }];
        assert!(Program::load(&manifest).is_err());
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
}

//! The combined guest program: DOL plus pinned, relocated RELs, symbols and patches.

use crate::dol::Dol;
use crate::manifest::Manifest;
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
    /// Relocated REL images as they must be placed in guest memory: (file name, base, bytes).
    pub relocated_images: Vec<(String, u32, Vec<u8>)>,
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
            program.relocated_images.push((info.name.clone(), spec.base, linked.image));
            program.modules.push(info);
        }

        // Patches go in before anything reads section contents, and into the REL images
        // too, so the runtime loads exactly the bytes that were lifted.
        for patch in &manifest.patches {
            program.apply_patch(patch.address, &patch.words)?;
        }
        // Data words in the DOL have no relocation info, so scan them for DOL code addresses.
        program.scanned_code_pointers = scan_data_for_code_pointers(&program.sections[..dol_sections]);
        Ok(program)
    }

    pub fn from_sections(sections: Vec<Section>, entry: u32) -> Self {
        Self { sections, entry, ..Self::default() }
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
            for (_, base, image) in &mut self.relocated_images {
                let Some(offset) = at.checked_sub(*base).map(|o| o as usize) else { continue };
                if let Some(bytes) = image.get_mut(offset..offset + 4) {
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
        assert_eq!(program.relocated_images[0].1, REL_BASE);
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
        let (_, base, image) = &program.relocated_images[0];
        let at = (rel_text + 4 - base) as usize;
        assert_eq!(image[at..at + 4], 0x6000_0000u32.to_be_bytes());
        // The relocated branch before the patch is unchanged in both copies.
        let first = (rel_text - base) as usize;
        assert_eq!(image[first..first + 4], unpatched.relocated_images[0].2[first..first + 4]);
        assert_eq!(program.scanned_code_pointers, vec![(0x8000_5000, 0x8000_4000)]);

        manifest.patches = vec![Patch { address: 0x8000_6000, words: vec![0], comment: None }];
        assert!(Program::load(&manifest).is_err());
        std::fs::remove_dir_all(&dir).unwrap();
    }
}

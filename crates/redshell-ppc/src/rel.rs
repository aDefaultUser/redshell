//! REL (relocatable module) parsing and static linking at a pinned address.

use crate::{be32, Error, Result, Section, SectionKind};

pub const R_PPC_NONE: u8 = 0;
pub const R_PPC_ADDR32: u8 = 1;
pub const R_PPC_ADDR24: u8 = 2;
pub const R_PPC_ADDR16: u8 = 3;
pub const R_PPC_ADDR16_LO: u8 = 4;
pub const R_PPC_ADDR16_HI: u8 = 5;
pub const R_PPC_ADDR16_HA: u8 = 6;
pub const R_PPC_ADDR14: u8 = 7;
pub const R_PPC_ADDR14_BRTAKEN: u8 = 8;
pub const R_PPC_ADDR14_BRNTAKEN: u8 = 9;
pub const R_PPC_REL24: u8 = 10;
pub const R_PPC_REL14: u8 = 11;
pub const R_PPC_REL14_BRTAKEN: u8 = 12;
pub const R_PPC_REL14_BRNTAKEN: u8 = 13;
pub const R_DOLPHIN_NOP: u8 = 201;
pub const R_DOLPHIN_SECTION: u8 = 202;
pub const R_DOLPHIN_END: u8 = 203;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RelSectionInfo {
    /// File offset of the section data; zero for BSS-like sections.
    pub offset: u32,
    pub size: u32,
    pub executable: bool,
}

/// One relocation, with offsets already resolved to (patched section, offset).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Relocation {
    pub module: u32,
    pub section: u8,
    pub offset: u32,
    pub kind: u8,
    /// Section inside `module` that the symbol lives in (ignored for module 0).
    pub target_section: u8,
    pub addend: u32,
}

#[derive(Debug, Clone)]
pub struct Rel {
    pub id: u32,
    pub version: u32,
    pub sections: Vec<RelSectionInfo>,
    pub bss_size: u32,
    pub bss_align: u32,
    pub fix_size: u32,
    pub prolog: (u8, u32),
    pub epilog: (u8, u32),
    pub unresolved: (u8, u32),
    pub relocations: Vec<Relocation>,
    pub file: Vec<u8>,
}

/// Where the module image and its BSS live in guest memory.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RelLayout {
    pub base: u32,
    pub bss: u32,
}

#[derive(Debug, Clone)]
pub struct LinkedRel {
    pub layout: RelLayout,
    /// The module file with every relocation applied, as it would sit at `layout.base`.
    pub image: Vec<u8>,
    /// Loaded sections (index preserved in `name`), including the BSS section.
    pub sections: Vec<Section>,
    /// `(site, value)` for every absolute 32-bit pointer written by a relocation.
    pub pointers: Vec<(u32, u32)>,
    pub prolog: Option<u32>,
    pub epilog: Option<u32>,
    pub unresolved: Option<u32>,
    pub relocations_applied: usize,
}

impl Rel {
    pub fn parse(file: Vec<u8>) -> Result<Self> {
        if file.len() < 0x40 {
            return Err(Error::Format("REL is shorter than its header".into()));
        }
        let version = be32(&file, 0x1C);
        // Version 2 adds align/bssAlign (0x40..0x48); version 3 adds fixSize (0x48..0x4C).
        let header_size = match version {
            0 | 1 => 0x40,
            2 => 0x48,
            _ => 0x4C,
        };
        if file.len() < header_size {
            return Err(Error::Format(format!("REL version {version} header needs {header_size:#x} bytes")));
        }
        let section_count = be32(&file, 0x0C) as usize;
        let section_table = be32(&file, 0x10) as usize;
        section_count
            .checked_mul(8)
            .and_then(|len| section_table.checked_add(len))
            .filter(|&end| end <= file.len())
            .ok_or_else(|| Error::Format("REL section table lies outside the file".into()))?;
        let mut sections = Vec::with_capacity(section_count);
        for i in 0..section_count {
            let at = section_table + i * 8;
            let raw_offset = be32(&file, at);
            let info =
                RelSectionInfo { offset: raw_offset & !1, size: be32(&file, at + 4), executable: raw_offset & 1 != 0 };
            if info.offset != 0 && (info.offset as u64 + info.size as u64) > file.len() as u64 {
                return Err(Error::Format(format!("REL section {i} lies outside the file")));
            }
            sections.push(info);
        }

        let import_table = be32(&file, 0x28) as usize;
        let import_size = be32(&file, 0x2C) as usize;
        let mut relocations = Vec::new();
        for import in (import_table..import_table + import_size).step_by(8) {
            if import + 8 > file.len() {
                return Err(Error::Format("REL import table lies outside the file".into()));
            }
            let module = be32(&file, import);
            let mut at = be32(&file, import + 4) as usize;
            let mut section = 0u8;
            let mut offset = 0u32;
            loop {
                let entry = file
                    .get(at..at + 8)
                    .ok_or_else(|| Error::Format("REL relocation list runs past end of file".into()))?;
                at += 8;
                offset = offset
                    .checked_add(u16::from_be_bytes([entry[0], entry[1]]) as u32)
                    .ok_or_else(|| Error::Format("REL relocation offset overflows".into()))?;
                let kind = entry[2];
                match kind {
                    R_DOLPHIN_END => break,
                    R_DOLPHIN_NOP => continue,
                    R_DOLPHIN_SECTION => {
                        section = entry[3];
                        offset = 0;
                    }
                    _ => relocations.push(Relocation {
                        module,
                        section,
                        offset,
                        kind,
                        target_section: entry[3],
                        addend: be32(entry, 4),
                    }),
                }
            }
        }

        let header_byte = |at: usize| file[at];
        Ok(Self {
            id: be32(&file, 0),
            version,
            bss_size: be32(&file, 0x20),
            bss_align: if version >= 2 { be32(&file, 0x44) } else { 32 },
            fix_size: if version >= 3 { be32(&file, 0x48) } else { 0 },
            prolog: (header_byte(0x30), be32(&file, 0x34)),
            epilog: (header_byte(0x31), be32(&file, 0x38)),
            unresolved: (header_byte(0x32), be32(&file, 0x3C)),
            sections,
            relocations,
            file,
        })
    }

    /// Default BSS placement: directly after the module image, aligned.
    pub fn default_bss_address(&self, base: u32) -> Result<u32> {
        let align = self.bss_align.max(8);
        u32::try_from(self.file.len())
            .ok()
            .and_then(|len| base.checked_add(len))
            .and_then(|end| end.checked_next_multiple_of(align))
            .ok_or_else(|| Error::Format("REL BSS placement overflows the address space".into()))
    }

    pub fn section_address(&self, layout: RelLayout, index: usize) -> Option<u32> {
        let info = self.sections.get(index)?;
        match (info.offset, info.size) {
            (_, 0) => None,
            (0, _) => Some(layout.bss),
            (offset, _) => Some(layout.base.wrapping_add(offset)),
        }
    }

    /// Applies every relocation against this module and the DOL (module 0).
    pub fn link(&self, layout: RelLayout) -> Result<LinkedRel> {
        let mut image = self.file.clone();
        let mut pointers = Vec::new();
        for reloc in &self.relocations {
            if reloc.kind == R_PPC_NONE {
                continue;
            }
            let symbol = if reloc.module == 0 {
                reloc.addend
            } else if reloc.module == self.id {
                let base = self.section_address(layout, reloc.target_section as usize).ok_or_else(|| {
                    Error::Format(format!("relocation targets empty section {}", reloc.target_section))
                })?;
                base.wrapping_add(reloc.addend)
            } else {
                return Err(Error::Format(format!(
                    "relocation imports module {} which is not linked (only the DOL and self are supported)",
                    reloc.module
                )));
            };
            let info = self.sections.get(reloc.section as usize).copied().unwrap_or(RelSectionInfo {
                offset: 0,
                size: 0,
                executable: false,
            });
            let width = if matches!(reloc.kind, R_PPC_ADDR16 | R_PPC_ADDR16_LO | R_PPC_ADDR16_HI | R_PPC_ADDR16_HA) {
                2
            } else {
                4
            };
            if info.offset == 0 || reloc.offset.checked_add(width).is_none_or(|end| end > info.size) {
                return Err(Error::Format(format!(
                    "relocation patches section {} offset {:#x} which has no file data",
                    reloc.section, reloc.offset
                )));
            }
            let file_at = (info.offset + reloc.offset) as usize;
            let site = layout.base.wrapping_add(info.offset).wrapping_add(reloc.offset);
            apply_relocation(&mut image, file_at, site, reloc.kind, symbol)?;
            if reloc.kind == R_PPC_ADDR32 {
                pointers.push((site, symbol));
            }
        }

        let mut sections = Vec::new();
        for (index, info) in self.sections.iter().enumerate() {
            let Some(address) = self.section_address(layout, index) else { continue };
            let (kind, data) = if info.offset == 0 {
                (SectionKind::Bss, Vec::new())
            } else {
                let bytes = image[info.offset as usize..(info.offset + info.size) as usize].to_vec();
                (if info.executable { SectionKind::Code } else { SectionKind::Data }, bytes)
            };
            sections.push(Section { name: format!("rel{}.s{index}", self.id), kind, address, size: info.size, data });
        }

        let entry = |(section, offset): (u8, u32)| -> Result<Option<u32>> {
            let Some(address) = (section != 0).then(|| self.section_address(layout, section as usize)).flatten() else {
                return Ok(None);
            };
            address
                .checked_add(offset)
                .map(Some)
                .ok_or_else(|| Error::Format("REL entry point overflows the address space".into()))
        };
        Ok(LinkedRel {
            layout,
            image,
            sections,
            pointers,
            prolog: entry(self.prolog)?,
            epilog: entry(self.epilog)?,
            unresolved: entry(self.unresolved)?,
            relocations_applied: self.relocations.iter().filter(|r| r.kind != R_PPC_NONE).count(),
        })
    }
}

fn apply_relocation(image: &mut [u8], at: usize, site: u32, kind: u8, symbol: u32) -> Result<()> {
    let word = |image: &[u8]| be32(image, at);
    let put32 = |image: &mut [u8], value: u32| image[at..at + 4].copy_from_slice(&value.to_be_bytes());
    let put16 = |image: &mut [u8], value: u32| image[at..at + 2].copy_from_slice(&(value as u16).to_be_bytes());
    let relative = symbol.wrapping_sub(site) as i32;
    match kind {
        R_PPC_ADDR32 => put32(image, symbol),
        R_PPC_ADDR24 => put32(image, (word(image) & 0xFC00_0003) | (symbol & 0x03FF_FFFC)),
        R_PPC_ADDR16 | R_PPC_ADDR16_LO => put16(image, symbol),
        R_PPC_ADDR16_HI => put16(image, symbol >> 16),
        R_PPC_ADDR16_HA => put16(image, symbol.wrapping_add(0x8000) >> 16),
        R_PPC_ADDR14 | R_PPC_ADDR14_BRTAKEN | R_PPC_ADDR14_BRNTAKEN => {
            put32(image, (word(image) & 0xFFFF_0003) | (symbol & 0xFFFC))
        }
        R_PPC_REL24 => {
            if !(-0x0200_0000..0x0200_0000).contains(&relative) {
                return Err(Error::Format(format!("REL24 relocation at {site:#010x} out of range")));
            }
            put32(image, (word(image) & 0xFC00_0003) | (relative as u32 & 0x03FF_FFFC))
        }
        R_PPC_REL14 | R_PPC_REL14_BRTAKEN | R_PPC_REL14_BRNTAKEN => {
            if !(-0x8000..0x8000).contains(&relative) {
                return Err(Error::Format(format!("REL14 relocation at {site:#010x} out of range")));
            }
            put32(image, (word(image) & 0xFFFF_0003) | (relative as u32 & 0xFFFC))
        }
        other => return Err(Error::Format(format!("unsupported relocation type {other} at {site:#010x}"))),
    }
    Ok(())
}

/// Builds a small REL for tests: section 1 = code, section 2 = data, section 3 = bss.
#[cfg(test)]
pub(crate) fn build_rel_for_tests(code: &[u8], data: &[u8], relocs: &[(u32, u8, u32, u8, u8, u32)]) -> Vec<u8> {
    // relocs: (module, patched section, offset, type, target section, addend), sorted per module/section.
    let mut file = vec![0u8; 0x4C];
    let put = |file: &mut Vec<u8>, at: usize, value: u32| file[at..at + 4].copy_from_slice(&value.to_be_bytes());
    put(&mut file, 0x00, 7); // module id
    put(&mut file, 0x0C, 4); // section count
    put(&mut file, 0x10, 0x4C); // section table offset
    put(&mut file, 0x1C, 3); // version
    put(&mut file, 0x20, 0x40); // bss size
    put(&mut file, 0x44, 0x20); // bss align
    file.resize(0x4C + 4 * 8, 0);
    let code_at = file.len() as u32;
    file.extend_from_slice(code);
    let data_at = file.len() as u32;
    file.extend_from_slice(data);
    put(&mut file, 0x4C + 8, code_at | 1);
    put(&mut file, 0x4C + 12, code.len() as u32);
    put(&mut file, 0x4C + 16, data_at);
    put(&mut file, 0x4C + 20, data.len() as u32);
    put(&mut file, 0x4C + 28, 0x40); // bss: offset 0, size 0x40

    let mut modules: Vec<u32> = relocs.iter().map(|r| r.0).collect();
    modules.dedup();
    let mut lists = Vec::new();
    for &module in &modules {
        let mut list = Vec::new();
        let mut current: Option<(u8, u32)> = None;
        for &(m, section, offset, kind, target, addend) in relocs.iter().filter(|r| r.0 == module) {
            let previous = match current {
                Some((s, prev)) if s == section => prev,
                _ => {
                    list.extend_from_slice(&[0, 0, R_DOLPHIN_SECTION, section, 0, 0, 0, 0]);
                    0
                }
            };
            let _ = m;
            list.extend_from_slice(&((offset - previous) as u16).to_be_bytes());
            list.extend_from_slice(&[kind, target]);
            list.extend_from_slice(&addend.to_be_bytes());
            current = Some((section, offset));
        }
        list.extend_from_slice(&[0, 0, R_DOLPHIN_END, 0, 0, 0, 0, 0]);
        lists.push(list);
    }
    let import_table = file.len() as u32;
    file.resize(file.len() + modules.len() * 8, 0);
    put(&mut file, 0x28, import_table);
    put(&mut file, 0x2C, modules.len() as u32 * 8);
    for (i, (module, list)) in modules.iter().zip(&lists).enumerate() {
        let list_at = file.len() as u32;
        file.extend_from_slice(list);
        put(&mut file, import_table as usize + i * 8, *module);
        put(&mut file, import_table as usize + i * 8 + 4, list_at);
    }
    file
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn links_self_and_dol_relocations() {
        let code = [
            0x48, 0x00, 0x00, 0x01, // bl <dol function>        (REL24 -> module 0)
            0x3C, 0x60, 0x00, 0x00, // lis r3, data@ha          (ADDR16_HA -> self .data)
            0x38, 0x63, 0x00, 0x00, // addi r3, r3, data@l      (ADDR16_LO -> self .data)
            0x4E, 0x80, 0x00, 0x20, // blr
        ];
        let data = [0u8; 8]; // two pointers: one to code, one to bss
        let relocs = [
            (0, 1, 0x0, R_PPC_REL24, 0, 0x8000_4000),
            (7, 1, 0x6, R_PPC_ADDR16_HA, 2, 4),
            (7, 1, 0xA, R_PPC_ADDR16_LO, 2, 4),
            (7, 2, 0x0, R_PPC_ADDR32, 1, 0xC),
            (7, 2, 0x4, R_PPC_ADDR32, 3, 0x10),
        ];
        let rel = Rel::parse(build_rel_for_tests(&code, &data, &relocs)).unwrap();
        assert_eq!(rel.id, 7);
        assert_eq!(rel.relocations.len(), 5);
        let base = 0x8050_0000;
        let layout = RelLayout { base, bss: 0x8060_0000 };
        let linked = rel.link(layout).unwrap();
        let code_addr = base + rel.sections[1].offset;
        let data_addr = base + rel.sections[2].offset;
        let text = &linked.sections[0];
        assert_eq!(text.address, code_addr);
        assert_eq!(text.kind, SectionKind::Code);

        let bl = be32(&text.data, 0);
        let disp = (((bl & 0x03FF_FFFC) << 6) as i32 >> 6) as u32;
        assert_eq!(code_addr.wrapping_add(disp), 0x8000_4000);
        let target = data_addr + 4;
        let hi = u16::from_be_bytes([text.data[6], text.data[7]]) as u32;
        let lo = u16::from_be_bytes([text.data[10], text.data[11]]) as i16 as i32;
        assert_eq!((hi << 16).wrapping_add(lo as u32), target);

        let data_section = &linked.sections[1];
        assert_eq!(be32(&data_section.data, 0), code_addr + 0xC);
        assert_eq!(be32(&data_section.data, 4), 0x8060_0010);
        assert_eq!(linked.sections[2].kind, SectionKind::Bss);
        assert_eq!(linked.pointers, vec![(data_addr, code_addr + 0xC), (data_addr + 4, 0x8060_0010)]);
        assert_eq!(linked.relocations_applied, 5);
    }

    #[test]
    fn rejects_unknown_modules_and_out_of_range_branches() {
        let code = [0x48, 0, 0, 0];
        let rel = Rel::parse(build_rel_for_tests(&code, &[], &[(9, 1, 0, R_PPC_ADDR32, 1, 0)])).unwrap();
        assert!(rel.link(RelLayout { base: 0x8050_0000, bss: 0x8060_0000 }).is_err());
        let rel = Rel::parse(build_rel_for_tests(&code, &[], &[(0, 1, 0, R_PPC_REL24, 0, 0x9000_0000)])).unwrap();
        assert!(rel.link(RelLayout { base: 0x8050_0000, bss: 0x8060_0000 }).is_err());
    }

    #[test]
    fn rejects_headers_too_short_for_their_version() {
        let mut header = vec![0u8; 0x40];
        header[0x1C..0x20].copy_from_slice(&1u32.to_be_bytes());
        assert!(Rel::parse(header.clone()).is_ok());
        for (version, needed) in [(2u32, 0x48), (3, 0x4C)] {
            let mut file = header.clone();
            file.resize(needed - 4, 0);
            file[0x1C..0x20].copy_from_slice(&version.to_be_bytes());
            assert!(Rel::parse(file.clone()).is_err(), "version {version}");
            file.resize(needed, 0);
            assert!(Rel::parse(file).is_ok(), "version {version}");
        }
    }

    #[test]
    fn rejects_bogus_section_counts_and_relocation_offsets() {
        let file = build_rel_for_tests(&[0; 4], &[], &[]);
        let mut huge = file.clone();
        huge[0x0C..0x10].copy_from_slice(&u32::MAX.to_be_bytes());
        assert!(Rel::parse(huge).is_err());
        let mut past_end = file.clone();
        past_end[0x0C..0x10].copy_from_slice(&5u32.to_be_bytes()); // one entry more than the table holds
        past_end.truncate(0x4C + 5 * 8 - 1);
        assert!(Rel::parse(past_end).is_err());

        let mut rel = Rel::parse(build_rel_for_tests(&[0; 8], &[], &[(7, 1, 0, R_PPC_ADDR32, 1, 0)])).unwrap();
        rel.relocations[0].offset = u32::MAX - 1;
        assert!(rel.link(RelLayout { base: 0x8050_0000, bss: 0x8060_0000 }).is_err());
    }

    #[test]
    fn default_bss_follows_image() {
        let rel = Rel::parse(build_rel_for_tests(&[0; 4], &[], &[])).unwrap();
        let bss = rel.default_bss_address(0x8050_0001).unwrap();
        assert_eq!(bss % 0x20, 0);
        assert!(bss >= 0x8050_0001 + rel.file.len() as u32);
    }

    #[test]
    fn rejects_bss_placement_and_entry_points_past_the_address_space() {
        let mut rel = Rel::parse(build_rel_for_tests(&[0; 4], &[], &[])).unwrap();
        assert!(rel.default_bss_address(u32::MAX - 2).is_err());
        rel.bss_align = 0x8000_0001;
        assert!(rel.default_bss_address(0x8050_0000).is_err());

        let rel = Rel { prolog: (1, u32::MAX), ..Rel::parse(build_rel_for_tests(&[0; 4], &[], &[])).unwrap() };
        assert!(rel.link(RelLayout { base: 0x8050_0000, bss: 0x8060_0000 }).is_err());
    }

    #[test]
    fn rejects_relocation_offsets_that_overflow() {
        let mut file = build_rel_for_tests(&[0; 4], &[], &[(7, 1, 0, R_PPC_ADDR32, 1, 0)]);
        // Repoint the only import at a list of NOPs whose deltas sum past u32::MAX
        // (0x10001 * 0xFFFF is exactly u32::MAX, so one more entry overflows).
        let list_at = file.len() as u32;
        for _ in 0..0x1_0002 {
            file.extend_from_slice(&[0xFF, 0xFF, R_DOLPHIN_NOP, 0, 0, 0, 0, 0]);
        }
        file.extend_from_slice(&[0, 0, R_DOLPHIN_END, 0, 0, 0, 0, 0]);
        let import_table = be32(&file, 0x28) as usize;
        file[import_table + 4..import_table + 8].copy_from_slice(&list_at.to_be_bytes());
        assert!(Rel::parse(file).is_err());
    }
}

//! DOL executable parsing.

use crate::{be32, Error, Result, Section, SectionKind};

const TEXT_SECTIONS: usize = 7;
const DATA_SECTIONS: usize = 11;

#[derive(Debug, Clone)]
pub struct Dol {
    pub entry: u32,
    pub bss_address: u32,
    pub bss_size: u32,
    /// Non-empty text and data sections in header order.
    pub sections: Vec<Section>,
    /// File offset of each entry of `sections`.
    pub file_offsets: Vec<u32>,
}

impl Dol {
    pub fn parse(file: &[u8]) -> Result<Self> {
        if file.len() < 0x100 {
            return Err(Error::Format("DOL is shorter than its 0x100-byte header".into()));
        }
        let mut sections = Vec::new();
        let mut file_offsets = Vec::new();
        for i in 0..TEXT_SECTIONS + DATA_SECTIONS {
            let offset = be32(file, i * 4) as usize;
            let address = be32(file, 0x48 + i * 4);
            let size = be32(file, 0x90 + i * 4) as usize;
            if size == 0 {
                continue;
            }
            let bytes = file.get(offset..offset + size).ok_or_else(|| {
                Error::Format(format!("DOL section {i} ({offset:#x}+{size:#x}) lies outside the file"))
            })?;
            let (kind, name) = if i < TEXT_SECTIONS {
                (SectionKind::Code, format!("text{i}"))
            } else {
                (SectionKind::Data, format!("data{}", i - TEXT_SECTIONS))
            };
            sections.push(Section { name, kind, address, size: size as u32, data: bytes.to_vec() });
            file_offsets.push(offset as u32);
        }
        Ok(Self {
            entry: be32(file, 0xE0),
            bss_address: be32(file, 0xD8),
            bss_size: be32(file, 0xDC),
            sections,
            file_offsets,
        })
    }

    pub fn text_size(&self) -> u32 {
        self.sections.iter().filter(|s| s.kind == SectionKind::Code).map(|s| s.size).sum()
    }
}

#[cfg(test)]
pub(crate) fn build_dol_for_tests(text_address: u32, text: &[u8], data_address: u32, data: &[u8]) -> Vec<u8> {
    let mut file = vec![0u8; 0x100];
    let put = |file: &mut Vec<u8>, at: usize, value: u32| file[at..at + 4].copy_from_slice(&value.to_be_bytes());
    put(&mut file, 0x00, 0x100);
    put(&mut file, 0x48, text_address);
    put(&mut file, 0x90, text.len() as u32);
    put(&mut file, TEXT_SECTIONS * 4, 0x100 + text.len() as u32);
    put(&mut file, 0x48 + TEXT_SECTIONS * 4, data_address);
    put(&mut file, 0x90 + TEXT_SECTIONS * 4, data.len() as u32);
    put(&mut file, 0xD8, data_address + data.len() as u32);
    put(&mut file, 0xDC, 0x40);
    put(&mut file, 0xE0, text_address);
    file.extend_from_slice(text);
    file.extend_from_slice(data);
    file
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_sections_entry_and_bss() {
        let file = build_dol_for_tests(0x8000_4000, &[0x4E, 0x80, 0x00, 0x20], 0x8000_5000, &[1, 2, 3, 4]);
        let dol = Dol::parse(&file).unwrap();
        assert_eq!(dol.entry, 0x8000_4000);
        assert_eq!((dol.bss_address, dol.bss_size), (0x8000_5004, 0x40));
        assert_eq!(dol.sections.len(), 2);
        assert_eq!(dol.sections[0].kind, SectionKind::Code);
        assert_eq!(dol.sections[1].data, vec![1, 2, 3, 4]);
        assert_eq!(dol.file_offsets, vec![0x100, 0x104]);
        assert_eq!(dol.text_size(), 4);
    }

    #[test]
    fn rejects_sections_outside_the_file() {
        let mut file = build_dol_for_tests(0x8000_4000, &[0; 4], 0x8000_5000, &[0; 4]);
        file[0x90..0x94].copy_from_slice(&0x1000u32.to_be_bytes());
        assert!(Dol::parse(&file).is_err());
    }
}

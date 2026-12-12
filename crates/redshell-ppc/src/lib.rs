//! RedShell PowerPC tooling: DOL/REL loading, Broadway decoding, analysis and C++ lifting.

pub mod analysis;
pub mod codegen;
pub mod decode;
pub mod disasm;
pub mod dol;
pub mod kamek;
pub mod manifest;
pub mod program;
pub mod region;
mod region_symbols;
pub mod rel;
pub mod symbols;
pub mod wwfc;

pub use decode::{Ins, Opcode};

#[derive(Debug, thiserror::Error)]
pub enum Error {
    #[error("I/O error on {path}: {source}")]
    Io { path: String, source: std::io::Error },
    #[error("invalid format: {0}")]
    Format(String),
    #[error("{0}")]
    Disc(#[from] redshell_disc::Error),
    #[error("manifest error: {0}")]
    Manifest(String),
    #[error("lift error: {0}")]
    Lift(String),
}

pub type Result<T> = std::result::Result<T, Error>;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SectionKind {
    Code,
    Data,
    Bss,
}

/// A section loaded at its final guest address. BSS sections carry no data.
#[derive(Debug, Clone)]
pub struct Section {
    pub name: String,
    pub kind: SectionKind,
    pub address: u32,
    pub size: u32,
    pub data: Vec<u8>,
}

impl Section {
    pub fn contains(&self, address: u32) -> bool {
        address >= self.address && address - self.address < self.size
    }

    pub fn end(&self) -> u32 {
        self.address.saturating_add(self.size)
    }

    /// `(address, word)` for every aligned big-endian word of the section data.
    pub fn words(&self) -> impl Iterator<Item = (u32, u32)> + '_ {
        let (chunks, _) = self.data.as_chunks::<4>();
        chunks.iter().enumerate().map(|(i, c)| (self.address + i as u32 * 4, u32::from_be_bytes(*c)))
    }

    pub fn word(&self, address: u32) -> Option<u32> {
        let at = address.checked_sub(self.address)? as usize;
        self.data.get(at..at + 4).map(|b| u32::from_be_bytes(b.try_into().unwrap()))
    }
}

pub(crate) fn be32(bytes: &[u8], offset: usize) -> u32 {
    u32::from_be_bytes(bytes[offset..offset + 4].try_into().unwrap())
}

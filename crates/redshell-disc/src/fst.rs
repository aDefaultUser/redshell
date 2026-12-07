//! Wii FST (file system table) parsing.

use crate::{be32, Error, Result};

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FstEntry {
    /// Full path from the root, using '/' separators and no leading slash.
    pub path: String,
    pub is_dir: bool,
    /// Byte offset inside the decrypted partition data (files only).
    pub offset: u64,
    /// File size in bytes (files only).
    pub size: u64,
}

#[derive(Debug, Clone)]
pub struct Fst {
    /// Every entry except the root, in FST order.
    pub entries: Vec<FstEntry>,
}

impl Fst {
    /// Parses a Wii FST. `offset_shift` is 2 for Wii partitions (offsets stored >> 2).
    pub fn parse(data: &[u8], offset_shift: u32) -> Result<Self> {
        if data.len() < 12 || data[0] != 1 {
            return Err(Error::Format("FST root entry is not a directory".into()));
        }
        let count = be32(data, 8) as usize;
        let strings_start = count
            .checked_mul(12)
            .filter(|&len| len <= data.len())
            .ok_or_else(|| Error::Format(format!("FST claims {count} entries but is {} bytes", data.len())))?;
        let name_at = |offset: usize| -> Result<String> {
            let start = strings_start + offset;
            let tail = data.get(start..).ok_or_else(|| Error::Format("FST name offset out of range".into()))?;
            let end = tail.iter().position(|&b| b == 0).unwrap_or(tail.len());
            Ok(String::from_utf8_lossy(&tail[..end]).into_owned())
        };

        let mut entries = Vec::with_capacity(count.saturating_sub(1));
        // Stack of (directory path, index one past its last child).
        let mut dirs: Vec<(String, usize)> = vec![(String::new(), count)];
        for index in 1..count {
            while dirs.len() > 1 && index >= dirs.last().unwrap().1 {
                dirs.pop();
            }
            let raw = &data[index * 12..index * 12 + 12];
            let is_dir = raw[0] != 0;
            let name = name_at((be32(raw, 0) & 0x00FF_FFFF) as usize)?;
            // Names become host path components on extraction, so they must stay inside their parent.
            if matches!(name.as_str(), "" | "." | "..") || name.contains(['/', '\\']) {
                return Err(Error::Format(format!("FST entry {index} has unsafe name {name:?}")));
            }
            let (parent, parent_end) = dirs.last().unwrap();
            let path = if parent.is_empty() { name } else { format!("{parent}/{name}") };
            if is_dir {
                let end = be32(raw, 8) as usize;
                // A child directory must close within its parent.
                if end <= index || end > *parent_end {
                    return Err(Error::Format(format!("FST directory {path} has invalid end index {end}")));
                }
                dirs.push((path.clone(), end));
                entries.push(FstEntry { path, is_dir, offset: 0, size: 0 });
            } else {
                let offset = (be32(raw, 4) as u64) << offset_shift;
                entries.push(FstEntry { path, is_dir, offset, size: be32(raw, 8) as u64 });
            }
        }
        Ok(Self { entries })
    }

    pub fn files(&self) -> impl Iterator<Item = &FstEntry> {
        self.entries.iter().filter(|e| !e.is_dir)
    }

    /// Case-insensitive lookup, matching how the Wii DVD library resolves paths.
    pub fn find(&self, path: &str) -> Option<&FstEntry> {
        let wanted = path.trim_start_matches('/');
        self.entries.iter().find(|e| e.path.eq_ignore_ascii_case(wanted))
    }
}

#[cfg(test)]
pub(crate) fn build_fst_for_tests(files: &[(&str, u64, u64)]) -> Vec<u8> {
    // Builds a flat FST: one directory "rel" holding the given files.
    let names: Vec<&str> = std::iter::once("rel").chain(files.iter().map(|f| f.0)).collect();
    let count = names.len() + 1;
    let mut table = Vec::new();
    let mut strings = Vec::new();
    let mut push = |is_dir: bool, name: &str, word1: u32, word2: u32, table: &mut Vec<u8>| {
        let name_offset = strings.len() as u32;
        strings.extend_from_slice(name.as_bytes());
        strings.push(0);
        table.extend_from_slice(&((u32::from(is_dir) << 24) | name_offset).to_be_bytes());
        table.extend_from_slice(&word1.to_be_bytes());
        table.extend_from_slice(&word2.to_be_bytes());
    };
    table.extend_from_slice(&[1, 0, 0, 0, 0, 0, 0, 0]);
    table.extend_from_slice(&(count as u32).to_be_bytes());
    push(true, names[0], 0, count as u32, &mut table);
    for (name, offset, size) in files {
        push(false, name, (*offset >> 2) as u32, *size as u32, &mut table);
    }
    table.extend_from_slice(&strings);
    table
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_nested_paths_and_shifted_offsets() {
        let fst = build_fst_for_tests(&[("StaticR.rel", 0x1000, 0x20), ("Other.bin", 0x2000, 4)]);
        let parsed = Fst::parse(&fst, 2).unwrap();
        assert_eq!(parsed.entries.len(), 3);
        let rel = parsed.find("/REL/staticr.rel").unwrap();
        assert_eq!(rel.path, "rel/StaticR.rel");
        assert_eq!((rel.offset, rel.size), (0x1000, 0x20));
        assert_eq!(parsed.files().count(), 2);
    }

    #[test]
    fn rejects_bad_tables() {
        assert!(Fst::parse(&[0; 12], 2).is_err());
        let mut fst = build_fst_for_tests(&[]);
        fst[8..12].copy_from_slice(&1000u32.to_be_bytes());
        assert!(Fst::parse(&fst, 2).is_err());
    }

    #[test]
    fn rejects_child_directories_that_outlive_their_parent() {
        // root(4) -> "a" spans [1, 3) -> "b" claims [2, 4), which escapes "a".
        let mut fst = vec![1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4];
        for (name_offset, end) in [(0u32, 3u32), (2, 4)] {
            fst.extend_from_slice(&(0x0100_0000 | name_offset).to_be_bytes());
            fst.extend_from_slice(&0u32.to_be_bytes());
            fst.extend_from_slice(&end.to_be_bytes());
        }
        fst.extend_from_slice(&[0; 12]); // a file entry with name offset 0
        fst.extend_from_slice(b"a\0b\0");
        assert!(Fst::parse(&fst, 2).is_err());
        // The same table is valid once "a" spans "b".
        fst[12 + 8..12 + 12].copy_from_slice(&4u32.to_be_bytes());
        let parsed = Fst::parse(&fst, 2).unwrap();
        assert_eq!(parsed.entries[2].path, "a/b/a");
    }

    #[test]
    fn rejects_unsafe_names() {
        for name in ["", ".", "..", "../escape", "a/b", "a\\b"] {
            let fst = build_fst_for_tests(&[(name, 0, 4)]);
            assert!(Fst::parse(&fst, 2).is_err(), "accepted {name:?}");
        }
    }
}

//! Clean-room Wii disc support: ISO layout, partition decryption, FST and Yaz0.

mod disc;
mod error;
mod fst;
mod key;
pub mod yaz0;

pub use disc::{DiscHeader, Partition, PartitionInfo, PartitionKind, WiiDisc, CLUSTER_DATA_SIZE, CLUSTER_SIZE};
pub use error::{Error, Result};
pub use fst::{Fst, FstEntry};
pub use key::{load_common_key, CommonKey, COMMON_KEY_ENV};

/// Big-endian u32 at `offset`; callers guarantee the slice is long enough.
pub(crate) fn be32(bytes: &[u8], offset: usize) -> u32 {
    u32::from_be_bytes(bytes[offset..offset + 4].try_into().unwrap())
}

/// Size of a DOL file computed from its section table (offset + size maximum).
pub fn dol_file_size(header: &[u8]) -> Result<u64> {
    if header.len() < 0x100 {
        return Err(Error::Format("DOL header is shorter than 0x100 bytes".into()));
    }
    let end = (0..18).map(|i| be32(header, i * 4) as u64 + be32(header, 0x90 + i * 4) as u64).max().unwrap_or(0);
    Ok(end.max(0x100))
}

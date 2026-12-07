//! Wii disc image layout and encrypted partition access.

use crate::{be32, dol_file_size, CommonKey, Error, Fst, Result};
use aes::Aes128;
use cbc::cipher::{block_padding::NoPadding, BlockDecryptMut, KeyIvInit};
use sha1::{Digest, Sha1};
use std::io::{Read, Seek, SeekFrom};

/// Encrypted cluster size: 0x400 bytes of hashes followed by 0x7C00 bytes of data.
pub const CLUSTER_SIZE: u64 = 0x8000;
pub const CLUSTER_DATA_SIZE: u64 = 0x7C00;
const CLUSTER_HASH_SIZE: usize = 0x400;
const WII_MAGIC: u32 = 0x5D1C_9EA3;
const PARTITION_TABLE: u64 = 0x40000;

type Aes128CbcDec = cbc::Decryptor<Aes128>;

#[derive(Debug, Clone)]
pub struct DiscHeader {
    pub game_id: String,
    pub disc_number: u8,
    pub revision: u8,
    pub title: String,
}

impl DiscHeader {
    fn parse(raw: &[u8]) -> Self {
        Self { game_id: ascii(&raw[0..6]), disc_number: raw[6], revision: raw[7], title: ascii(&raw[0x20..0x60]) }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PartitionKind {
    Data,
    Update,
    Channel,
    Other(u32),
}

impl std::fmt::Display for PartitionKind {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Data => f.write_str("DATA"),
            Self::Update => f.write_str("UPDATE"),
            Self::Channel => f.write_str("CHANNEL"),
            Self::Other(raw) => write!(f, "OTHER({raw:#010x})"),
        }
    }
}

#[derive(Debug, Clone, Copy)]
pub struct PartitionInfo {
    pub group: u32,
    pub offset: u64,
    pub kind: PartitionKind,
}

pub struct WiiDisc<R> {
    reader: R,
    pub header: DiscHeader,
    pub partitions: Vec<PartitionInfo>,
}

impl<R: Read + Seek> WiiDisc<R> {
    pub fn open(mut reader: R) -> Result<Self> {
        let raw = read_at(&mut reader, 0, 0x100)?;
        if be32(&raw, 0x18) != WII_MAGIC {
            return Err(Error::Format("not a Wii disc image (missing 0x5D1C9EA3 magic)".into()));
        }
        let header = DiscHeader::parse(&raw);
        let table = read_at(&mut reader, PARTITION_TABLE, 32)?;
        let mut partitions = Vec::new();
        for group in 0..4u32 {
            let count = be32(&table, group as usize * 8);
            let entries_at = (be32(&table, group as usize * 8 + 4) as u64) << 2;
            if count == 0 {
                continue;
            }
            if count > 64 {
                return Err(Error::Format(format!("partition group {group} claims {count} partitions")));
            }
            let entries = read_at(&mut reader, entries_at, count as usize * 8)?;
            for i in 0..count as usize {
                let kind = match be32(&entries, i * 8 + 4) {
                    0 => PartitionKind::Data,
                    1 => PartitionKind::Update,
                    2 => PartitionKind::Channel,
                    other => PartitionKind::Other(other),
                };
                let offset = (be32(&entries, i * 8) as u64) << 2;
                partitions.push(PartitionInfo { group, offset, kind });
            }
        }
        Ok(Self { reader, header, partitions })
    }

    pub fn data_partition(&mut self, common_key: &CommonKey) -> Result<Partition<'_, R>> {
        let info = *self
            .partitions
            .iter()
            .find(|p| p.kind == PartitionKind::Data)
            .ok_or_else(|| Error::NotFound("disc has no DATA partition".into()))?;
        self.open_partition(info, common_key)
    }

    pub fn open_partition(&mut self, info: PartitionInfo, common_key: &CommonKey) -> Result<Partition<'_, R>> {
        Partition::open(&mut self.reader, info, common_key)
    }
}

/// A decrypted view over one partition's data area.
pub struct Partition<'a, R> {
    reader: &'a mut R,
    pub info: PartitionInfo,
    pub title_id: u64,
    pub title_version: u16,
    pub ios_version: u64,
    data_offset: u64,
    pub data_size: u64,
    title_key: [u8; 16],
    cached_cluster: Option<u64>,
    cluster: Vec<u8>,
}

impl<'a, R: Read + Seek> Partition<'a, R> {
    fn open(reader: &'a mut R, info: PartitionInfo, common_key: &CommonKey) -> Result<Self> {
        let header = read_at(reader, info.offset, 0x2C0)?;
        let mut title_key: [u8; 16] = header[0x1BF..0x1CF].try_into().unwrap();
        let title_id_bytes: [u8; 8] = header[0x1DC..0x1E4].try_into().unwrap();
        let key_index = header[0x1F1];
        if key_index != 0 {
            return Err(Error::Key(format!(
                "partition uses common key index {key_index}; only the standard (index 0) key is supported"
            )));
        }
        let mut iv = [0u8; 16];
        iv[..8].copy_from_slice(&title_id_bytes);
        Aes128CbcDec::new(common_key.into(), &iv.into())
            .decrypt_padded_mut::<NoPadding>(&mut title_key)
            .map_err(|_| Error::Crypto("title key decryption failed".into()))?;

        let tmd_size = be32(&header, 0x2A4) as usize;
        let tmd_offset = (be32(&header, 0x2A8) as u64) << 2;
        let (title_version, ios_version) = if tmd_size >= 0x1E0 {
            let tmd = read_at(reader, info.offset + tmd_offset, 0x1E0)?;
            (u16::from_be_bytes([tmd[0x1DC], tmd[0x1DD]]), u64::from_be_bytes(tmd[0x184..0x18C].try_into().unwrap()))
        } else {
            (0, 0)
        };

        let mut partition = Self {
            reader,
            info,
            title_id: u64::from_be_bytes(title_id_bytes),
            title_version,
            ios_version,
            data_offset: info.offset + ((be32(&header, 0x2B8) as u64) << 2),
            data_size: (be32(&header, 0x2BC) as u64) << 2,
            title_key,
            cached_cluster: None,
            cluster: vec![0; CLUSTER_SIZE as usize],
        };
        partition.verify_first_cluster()?;
        Ok(partition)
    }

    /// Checks H0 of the first data block. A mismatch almost always means a wrong common key.
    fn verify_first_cluster(&mut self) -> Result<()> {
        let mut encrypted = read_at(self.reader, self.data_offset, CLUSTER_SIZE as usize)?;
        let (hashes, data) = encrypted.split_at_mut(CLUSTER_HASH_SIZE);
        let data_iv: [u8; 16] = hashes[0x3D0..0x3E0].try_into().unwrap();
        Aes128CbcDec::new(&self.title_key.into(), &[0u8; 16].into())
            .decrypt_padded_mut::<NoPadding>(hashes)
            .map_err(|_| Error::Crypto("hash block decryption failed".into()))?;
        Aes128CbcDec::new(&self.title_key.into(), &data_iv.into())
            .decrypt_padded_mut::<NoPadding>(data)
            .map_err(|_| Error::Crypto("data decryption failed".into()))?;
        if Sha1::digest(&data[..0x400]).as_slice() != &hashes[..20] {
            return Err(Error::Crypto("first cluster H0 hash mismatch; the common key is probably wrong".into()));
        }
        Ok(())
    }

    fn load_cluster(&mut self, index: u64) -> Result<()> {
        if self.cached_cluster == Some(index) {
            return Ok(());
        }
        // The buffer is about to change; a failed read must not leave it marked valid.
        self.cached_cluster = None;
        self.reader.seek(SeekFrom::Start(self.data_offset + index * CLUSTER_SIZE))?;
        self.reader.read_exact(&mut self.cluster)?;
        let data_iv: [u8; 16] = self.cluster[0x3D0..0x3E0].try_into().unwrap();
        Aes128CbcDec::new(&self.title_key.into(), &data_iv.into())
            .decrypt_padded_mut::<NoPadding>(&mut self.cluster[CLUSTER_HASH_SIZE..])
            .map_err(|_| Error::Crypto("cluster decryption failed".into()))?;
        self.cached_cluster = Some(index);
        Ok(())
    }

    fn check_range(&self, offset: u64, len: u64) -> Result<()> {
        let limit = self.data_size / CLUSTER_SIZE * CLUSTER_DATA_SIZE;
        if offset.checked_add(len).is_none_or(|end| end > limit) {
            return Err(Error::Format(format!("read {offset:#x}+{len:#x} past end of partition data")));
        }
        Ok(())
    }

    /// Reads decrypted bytes at a data-area offset (hash blocks removed).
    pub fn read(&mut self, offset: u64, buf: &mut [u8]) -> Result<()> {
        self.check_range(offset, buf.len() as u64)?;
        let mut done = 0;
        while done < buf.len() {
            let pos = offset + done as u64;
            self.load_cluster(pos / CLUSTER_DATA_SIZE)?;
            let within = (pos % CLUSTER_DATA_SIZE) as usize;
            let take = (CLUSTER_DATA_SIZE as usize - within).min(buf.len() - done);
            let src = CLUSTER_HASH_SIZE + within;
            buf[done..done + take].copy_from_slice(&self.cluster[src..src + take]);
            done += take;
        }
        Ok(())
    }

    pub fn read_vec(&mut self, offset: u64, len: u64) -> Result<Vec<u8>> {
        // Validate before allocating: sizes come from untrusted headers.
        self.check_range(offset, len)?;
        let mut buf = vec![0; len as usize];
        self.read(offset, &mut buf)?;
        Ok(buf)
    }

    pub fn boot_bin(&mut self) -> Result<Vec<u8>> {
        self.read_vec(0, 0x440)
    }

    pub fn bi2_bin(&mut self) -> Result<Vec<u8>> {
        self.read_vec(0x440, 0x2000)
    }

    pub fn apploader(&mut self) -> Result<Vec<u8>> {
        let header = self.read_vec(0x2440, 0x20)?;
        let size = 0x20 + be32(&header, 0x14) as u64 + be32(&header, 0x18) as u64;
        self.read_vec(0x2440, size)
    }

    pub fn dol_offset(&mut self) -> Result<u64> {
        Ok((be32(&self.boot_bin()?, 0x420) as u64) << 2)
    }

    pub fn main_dol(&mut self) -> Result<Vec<u8>> {
        let offset = self.dol_offset()?;
        let header = self.read_vec(offset, 0x100)?;
        let size = dol_file_size(&header)?;
        self.read_vec(offset, size)
    }

    pub fn fst_bin(&mut self) -> Result<Vec<u8>> {
        let boot = self.boot_bin()?;
        let offset = (be32(&boot, 0x424) as u64) << 2;
        let size = (be32(&boot, 0x428) as u64) << 2;
        self.read_vec(offset, size)
    }

    pub fn fst(&mut self) -> Result<Fst> {
        Fst::parse(&self.fst_bin()?, 2)
    }
}

fn read_at<R: Read + Seek>(reader: &mut R, offset: u64, len: usize) -> Result<Vec<u8>> {
    let mut buf = vec![0; len];
    reader.seek(SeekFrom::Start(offset))?;
    reader.read_exact(&mut buf)?;
    Ok(buf)
}

fn ascii(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    String::from_utf8_lossy(&bytes[..end]).trim().to_string()
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fst::build_fst_for_tests;
    use cbc::cipher::BlockEncryptMut;
    use std::io::Cursor;

    const TEST_COMMON_KEY: CommonKey = *b"redshell-testkey";
    const TEST_TITLE_KEY: [u8; 16] = *b"title-key-123456";
    const PARTITION: u64 = 0x50000;
    const DATA: u64 = 0x20000;

    fn encrypt(key: &[u8; 16], iv: &[u8; 16], buf: &mut [u8]) {
        let len = buf.len();
        cbc::Encryptor::<Aes128>::new(key.into(), iv.into()).encrypt_padded_mut::<NoPadding>(buf, len).unwrap();
    }

    /// Builds a disc whose data partition holds `plain` (split into clusters).
    fn build_disc(plain: &[u8]) -> Vec<u8> {
        let clusters = plain.len().div_ceil(CLUSTER_DATA_SIZE as usize);
        let mut disc = vec![0u8; (PARTITION + DATA) as usize + clusters * CLUSTER_SIZE as usize];
        disc[..6].copy_from_slice(b"RTST01");
        disc[0x18..0x1C].copy_from_slice(&WII_MAGIC.to_be_bytes());
        disc[0x20..0x2D].copy_from_slice(b"RedShell Test");
        let table = PARTITION_TABLE as usize;
        disc[table..table + 4].copy_from_slice(&1u32.to_be_bytes());
        disc[table + 4..table + 8].copy_from_slice(&(((PARTITION_TABLE + 0x20) >> 2) as u32).to_be_bytes());
        disc[table + 0x20..table + 0x24].copy_from_slice(&((PARTITION >> 2) as u32).to_be_bytes());

        let p = PARTITION as usize;
        let title_id = 0x0001_0000_5254_5354u64.to_be_bytes();
        let mut iv = [0u8; 16];
        iv[..8].copy_from_slice(&title_id);
        let mut encrypted_title_key = TEST_TITLE_KEY;
        encrypt(&TEST_COMMON_KEY, &iv, &mut encrypted_title_key);
        disc[p + 0x1BF..p + 0x1CF].copy_from_slice(&encrypted_title_key);
        disc[p + 0x1DC..p + 0x1E4].copy_from_slice(&title_id);
        disc[p + 0x2B8..p + 0x2BC].copy_from_slice(&((DATA >> 2) as u32).to_be_bytes());
        disc[p + 0x2BC..p + 0x2C0].copy_from_slice(&(((clusters as u64 * CLUSTER_SIZE) >> 2) as u32).to_be_bytes());

        for c in 0..clusters {
            let mut cluster = vec![0u8; CLUSTER_SIZE as usize];
            let start = c * CLUSTER_DATA_SIZE as usize;
            let chunk = &plain[start..plain.len().min(start + CLUSTER_DATA_SIZE as usize)];
            cluster[CLUSTER_HASH_SIZE..CLUSTER_HASH_SIZE + chunk.len()].copy_from_slice(chunk);
            for block in 0..31 {
                let at = CLUSTER_HASH_SIZE + block * 0x400;
                let digest = Sha1::digest(&cluster[at..at + 0x400]);
                cluster[block * 20..block * 20 + 20].copy_from_slice(&digest);
            }
            let (hashes, data) = cluster.split_at_mut(CLUSTER_HASH_SIZE);
            encrypt(&TEST_TITLE_KEY, &[0; 16], hashes);
            let data_iv: [u8; 16] = hashes[0x3D0..0x3E0].try_into().unwrap();
            encrypt(&TEST_TITLE_KEY, &data_iv, data);
            let at = (PARTITION + DATA) as usize + c * CLUSTER_SIZE as usize;
            disc[at..at + CLUSTER_SIZE as usize].copy_from_slice(&cluster);
        }
        disc
    }

    fn sample_partition_data() -> Vec<u8> {
        let mut plain = vec![0u8; 0xC000];
        plain[..6].copy_from_slice(b"RTST01");
        // Minimal DOL at 0x3000 with one text section of 0x20 bytes at file offset 0x100.
        let dol = 0x3000usize;
        plain[0x420..0x424].copy_from_slice(&((dol >> 2) as u32).to_be_bytes());
        plain[dol..dol + 4].copy_from_slice(&0x100u32.to_be_bytes());
        plain[dol + 0x90..dol + 0x94].copy_from_slice(&0x20u32.to_be_bytes());
        // FST at 0x4000 describing a file that straddles the first cluster boundary.
        let file_offset = 0x7B00u64;
        let fst = build_fst_for_tests(&[("StaticR.rel", file_offset, 0x200)]);
        plain[0x424..0x428].copy_from_slice(&((0x4000 >> 2) as u32).to_be_bytes());
        plain[0x428..0x42C].copy_from_slice(&((fst.len().div_ceil(4)) as u32).to_be_bytes());
        plain[0x4000..0x4000 + fst.len()].copy_from_slice(&fst);
        for i in 0..0x200 {
            plain[file_offset as usize + i] = i as u8;
        }
        plain
    }

    #[test]
    fn decrypts_partition_and_reads_across_clusters() {
        let image = build_disc(&sample_partition_data());
        let mut disc = WiiDisc::open(Cursor::new(image)).unwrap();
        assert_eq!(disc.header.game_id, "RTST01");
        assert_eq!(disc.header.title, "RedShell Test");
        assert_eq!(disc.partitions.len(), 1);
        let mut part = disc.data_partition(&TEST_COMMON_KEY).unwrap();
        assert_eq!(part.main_dol().unwrap().len(), 0x120);
        let fst = part.fst().unwrap();
        let rel = fst.find("rel/StaticR.rel").unwrap().clone();
        let bytes = part.read_vec(rel.offset, rel.size).unwrap();
        assert!(bytes.iter().enumerate().all(|(i, &b)| b == i as u8));
    }

    #[test]
    fn wrong_common_key_is_detected() {
        let image = build_disc(&sample_partition_data());
        let mut disc = WiiDisc::open(Cursor::new(image)).unwrap();
        let err = disc.data_partition(b"0123456789abcdef").err().unwrap();
        assert!(matches!(err, Error::Crypto(_)));
    }

    #[test]
    fn oversized_reads_fail_before_allocating() {
        let image = build_disc(&sample_partition_data());
        let mut disc = WiiDisc::open(Cursor::new(image)).unwrap();
        let mut part = disc.data_partition(&TEST_COMMON_KEY).unwrap();
        assert!(matches!(part.read_vec(0, u64::MAX), Err(Error::Format(_))));
        assert!(matches!(part.read_vec(u64::MAX, 2), Err(Error::Format(_))));
        assert!(part.read_vec(0, 0x10).is_ok());
    }

    #[test]
    fn failed_cluster_reads_do_not_leave_a_stale_cache() {
        let image = build_disc(&sample_partition_data());
        let mut disc = WiiDisc::open(Cursor::new(image)).unwrap();
        let mut part = disc.data_partition(&TEST_COMMON_KEY).unwrap();
        part.read_vec(0, 4).unwrap();
        assert_eq!(part.cached_cluster, Some(0));
        // Claim more clusters than the image holds, so loading cluster 1 hits end of file.
        part.data_size = 3 * CLUSTER_SIZE;
        assert!(part.read_vec(CLUSTER_DATA_SIZE * 2, 4).is_err());
        assert_eq!(part.cached_cluster, None);
    }

    #[test]
    fn rejects_non_wii_images() {
        assert!(WiiDisc::open(Cursor::new(vec![0u8; 0x50000])).is_err());
    }
}

//! WiiLink WFC (WWFC) payloads, such as Retro WFC's `rwfc-payload-RMCPD00.bin`.
//!
//! On a console the game downloads the payload, verifies its RSA signature and calls its
//! entry point, which relocates the payload where it was downloaded (GOT and fixups) and
//! patches the game. Lifting needs the code ahead of time, so the payload is relocated
//! offline at a pinned MEM1 address and its game patches are applied to the lifted image.
//! At run time the runtime checks that the server sent this exact payload (SHA-256 of the
//! body) and enters it through `StaticEntry`, which skips the patching.

use crate::{be32, Error, Result};

/// Default pinned base: above the MEM1 arena, clear of Code.pul's download buffer.
pub const DEFAULT_BASE: u32 = 0x8168_0000;
pub const MAGIC: &[u8; 12] = b"WWFC/Payload";
/// The body the runtime hashes: everything after the header (magic, size, signature) and salt.
pub const BODY_OFFSET: u32 = 0x130;
/// Offset of `total_size` in the header.
pub const TOTAL_SIZE_OFFSET: u32 = 0xC;
/// Offset of `info.version`.
pub const VERSION_OFFSET: u32 = 0x144;

const FORMAT_VERSION: u32 = 3;
const STATIC_FORMAT_VERSION: u32 = 1;
/// End of `wwfc_payload_info` (format 3), whose last word locates `StaticConsumerInfo`.
const INFO_END: u32 = 0x1A4;
const STATIC_INFO_SIZE: u32 = 0x10;
const PATCH_SIZE: u32 = 0x10;
/// `WWFC_PATCH_LEVEL_DISABLED`: the payload skips the record (and sets it once applied).
const LEVEL_DISABLED: u8 = 0x10;
/// Values with this bit set are absolute addresses, not payload offsets.
const ABSOLUTE: u32 = 0x8000_0000;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PatchKind {
    /// Copies `arg1` bytes from `arg0` to `address`.
    Write,
    /// `b arg0` at `address`.
    Branch,
    /// `b arg0` at `address`, and `b address + 4` at `arg1`.
    BranchHook,
    /// `bl arg0` at `address`.
    Call,
    /// `lis rN, arg0@h; ori rN, rN, arg0@l; mtctr rN; bctr` with N = `arg1`.
    BranchCtr,
    /// As `BranchCtr`, ending in `bctrl`.
    BranchCtrLink,
    /// The word `arg0` at `address`.
    WritePointer,
}

impl PatchKind {
    fn from_type(value: u8) -> Option<Self> {
        use PatchKind::*;
        [Write, Branch, BranchHook, Call, BranchCtr, BranchCtrLink, WritePointer].get(usize::from(value)).copied()
    }
}

/// A `wwfc_patch` record. `arg0` (and `arg1` of a branch hook) are payload offsets unless
/// they have the high bit set.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PatchRecord {
    /// Offset of the record in the payload.
    pub offset: u32,
    pub level: u8,
    pub kind: PatchKind,
    pub address: u32,
    pub arg0: u32,
    pub arg1: u32,
}

impl PatchRecord {
    /// Disabled records and those without an address are skipped, as the payload does.
    pub fn skipped(&self) -> bool {
        self.level & LEVEL_DISABLED != 0 || self.address == 0
    }

    /// The writes this record makes with the payload at `base`. `read` provides the
    /// source bytes of a `Write` (in the payload or the game).
    pub fn writes(&self, base: u32, read: impl Fn(u32, usize) -> Result<Vec<u8>>) -> Result<Vec<(u32, Vec<u8>)>> {
        let resolve = |arg: u32| if arg & ABSOLUTE != 0 { arg } else { base.wrapping_add(arg) };
        let (address, arg0) = (self.address, resolve(self.arg0));
        let bad = |what: String| Error::Manifest(format!("WWFC patch at payload {:#x}: {what}", self.offset));
        let aligned = |at: u32, what: &str| {
            if at.is_multiple_of(4) {
                Ok(())
            } else {
                Err(bad(format!("{what} {at:#010x} is not word aligned")))
            }
        };
        let branch = |from: u32, to: u32, link: u32| -> Result<Vec<u8>> {
            aligned(from, "branch")?;
            aligned(to, "branch target")?;
            let displacement = to.wrapping_sub(from) as i32;
            if !(-0x0200_0000..0x0200_0000).contains(&displacement) {
                return Err(bad(format!("{to:#010x} is out of branch range from {from:#010x}")));
            }
            Ok((0x4800_0000 | (displacement as u32 & 0x03FF_FFFC) | link).to_be_bytes().to_vec())
        };
        let ctr = |link: u32| -> Result<Vec<u8>> {
            aligned(address, "CTR branch")?;
            let reg = self.arg1;
            if reg > 31 {
                return Err(bad(format!("register {reg} does not exist")));
            }
            let words = [
                0x3C00_0000 | (reg << 21) | (arg0 >> 16),
                0x6000_0000 | (reg << 21) | (reg << 16) | (arg0 & 0xFFFF),
                0x7C09_03A6 | (reg << 21),
                0x4E80_0420 | link,
            ];
            Ok(words.iter().flat_map(|w| w.to_be_bytes()).collect())
        };
        Ok(match self.kind {
            PatchKind::Write if self.arg1 == 0 => Vec::new(),
            PatchKind::Write => vec![(address, read(arg0, self.arg1 as usize)?)],
            PatchKind::Branch => vec![(address, branch(address, arg0, 0)?)],
            PatchKind::BranchHook => {
                let back = resolve(self.arg1);
                vec![(address, branch(address, arg0, 0)?), (back, branch(back, address.wrapping_add(4), 0)?)]
            }
            PatchKind::Call => vec![(address, branch(address, arg0, 1)?)],
            PatchKind::BranchCtr => vec![(address, ctr(0)?)],
            PatchKind::BranchCtrLink => vec![(address, ctr(1)?)],
            PatchKind::WritePointer => {
                aligned(address, "pointer")?;
                vec![(address, arg0.to_be_bytes().to_vec())]
            }
        })
    }

    /// The code address this record makes the game branch or point to, if any.
    pub fn destination(&self, base: u32) -> Option<u32> {
        let resolve = |arg: u32| if arg & ABSOLUTE != 0 { arg } else { base.wrapping_add(arg) };
        match self.kind {
            PatchKind::Write => None,
            _ => Some(resolve(self.arg0)),
        }
    }
}

/// A parsed payload. Offsets are relative to the start of the payload.
#[derive(Debug, Clone)]
pub struct WwfcPayload {
    /// The payload as downloaded (`total_size` bytes).
    pub bytes: Vec<u8>,
    pub name: String,
    pub version: u32,
    pub build_timestamp: String,
    pub got: (u32, u32),
    pub fixups: (u32, u32),
    pub patch_list: (u32, u32),
    pub entry_point: u32,
    pub entry_point_no_got: u32,
    pub function_exec: u32,
    /// `StaticConsumerInfo.patch_free_entry_point`: the entry point that skips patching.
    pub static_entry: u32,
    /// Header, tables and constructors end here; code follows up to `executable_end`.
    pub ctors_end: u32,
    pub executable_end: u32,
    pub patches: Vec<PatchRecord>,
    /// SHA-256 of `bytes[BODY_OFFSET..]`.
    pub body_sha256: [u8; 32],
}

impl WwfcPayload {
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        let bad = |what: String| Error::Format(format!("WWFC payload: {what}"));
        if bytes.len() < INFO_END as usize || !bytes.starts_with(MAGIC) {
            return Err(bad("missing the WWFC/Payload header".into()));
        }
        let total_size = be32(bytes, TOTAL_SIZE_OFFSET as usize);
        if total_size < INFO_END || !total_size.is_multiple_of(4) || total_size as usize > bytes.len() {
            return Err(bad(format!("total size {total_size:#x} does not fit the {:#x}-byte file", bytes.len())));
        }
        let bytes = bytes[..total_size as usize].to_vec();
        let word = |offset: u32| be32(&bytes, offset as usize);
        let format = word(0x130);
        if format != FORMAT_VERSION {
            return Err(bad(format!("format version {format} is not {FORMAT_VERSION}")));
        }
        // Every offset must name a whole word inside the payload; ranges may end at its end.
        let offset = |value: u32, what: &str| {
            if value.is_multiple_of(4) && value < total_size {
                Ok(value)
            } else {
                Err(bad(format!("{what} {value:#x} is outside the payload or unaligned")))
            }
        };
        let range = |start: u32, end: u32, what: &str| {
            if start.is_multiple_of(4) && end.is_multiple_of(4) && start <= end && end <= total_size {
                Ok((start, end))
            } else {
                Err(bad(format!("{what} {start:#x}..{end:#x} is outside the payload or unaligned")))
            }
        };
        let got = range(word(0x148), word(0x14C), "GOT")?;
        let fixups = range(word(0x150), word(0x154), "fixup table")?;
        let patch_list = range(word(0x158), word(0x15C), "patch list")?;
        if !(patch_list.1 - patch_list.0).is_multiple_of(PATCH_SIZE) {
            return Err(bad("the patch list is not a whole number of records".into()));
        }
        let static_info = offset(word(0x1A0), "StaticConsumerInfo")?;
        if static_info + STATIC_INFO_SIZE > total_size {
            return Err(bad("StaticConsumerInfo runs past the end".into()));
        }
        if word(static_info) != STATIC_FORMAT_VERSION {
            return Err(bad(format!(
                "StaticConsumerInfo version {} is not {STATIC_FORMAT_VERSION}",
                word(static_info)
            )));
        }
        let (ctors_end, executable_end) = range(word(static_info + 8), word(static_info + 12), "executable range")?;
        if patch_list.1 > ctors_end {
            return Err(bad("the constructor table starts before the patch list ends".into()));
        }
        let code = |value: u32, what: &str| {
            let value = offset(value, what)?;
            if (ctors_end..executable_end).contains(&value) {
                Ok(value)
            } else {
                Err(bad(format!("{what} {value:#x} is outside the code {ctors_end:#x}..{executable_end:#x}")))
            }
        };
        let text = |range: std::ops::Range<usize>| {
            let field = &bytes[range];
            String::from_utf8_lossy(&field[..field.iter().position(|&b| b == 0).unwrap_or(field.len())]).into_owned()
        };
        let mut patches = Vec::new();
        for at in (patch_list.0..patch_list.1).step_by(PATCH_SIZE as usize) {
            let kind = PatchKind::from_type(bytes[at as usize + 1])
                .ok_or_else(|| bad(format!("patch record at {at:#x} has unknown type {}", bytes[at as usize + 1])))?;
            patches.push(PatchRecord {
                offset: at,
                level: bytes[at as usize],
                kind,
                address: word(at + 4),
                arg0: word(at + 8),
                arg1: word(at + 12),
            });
        }
        Ok(Self {
            name: text(0x138..0x144),
            version: word(VERSION_OFFSET),
            build_timestamp: text(0x180..0x1A0),
            got,
            fixups,
            patch_list,
            entry_point: code(word(0x160), "entry point")?,
            entry_point_no_got: code(word(0x164), "entry point without GOT")?,
            function_exec: code(word(0x168), "function_exec")?,
            static_entry: code(word(static_info + 4), "patch-free entry point")?,
            ctors_end,
            executable_end,
            patches,
            body_sha256: sha256(&bytes[BODY_OFFSET as usize..]),
            bytes,
        })
    }

    pub fn size(&self) -> u32 {
        self.bytes.len() as u32
    }

    /// `major.minor.beta`, as the payload prints it.
    pub fn version_string(&self) -> String {
        format!("{}.{}.{}", self.version >> 24, (self.version >> 12) & 0xFFF, self.version & 0xFFF)
    }

    /// The payload as its entry point leaves it at `base`: offsets in the GOT and at
    /// every fixup site become addresses (values with the high bit set are absolute).
    pub fn relocate(&self, base: u32) -> Result<Vec<u8>> {
        let mut image = self.bytes.clone();
        let relocate = |image: &mut Vec<u8>, site: u32| {
            let value = be32(image, site as usize);
            if value & ABSOLUTE == 0 {
                image[site as usize..site as usize + 4].copy_from_slice(&value.wrapping_add(base).to_be_bytes());
            }
        };
        for site in (self.got.0..self.got.1).step_by(4) {
            relocate(&mut image, site);
        }
        for entry in (self.fixups.0..self.fixups.1).step_by(4) {
            let site = be32(&image, entry as usize);
            if !site.is_multiple_of(4) || site >= self.size() {
                return Err(Error::Format(format!("WWFC payload: fixup at {entry:#x} names {site:#x}")));
            }
            relocate(&mut image, site);
        }
        Ok(image)
    }

    /// Payload offsets of the constructors `StaticEntry` runs (null and -1 entries skipped).
    pub fn ctors(&self) -> Vec<u32> {
        (self.patch_list.1..self.ctors_end)
            .step_by(4)
            .map(|at| be32(&self.bytes, at as usize))
            .filter(|&ctor| ctor != 0 && ctor != u32::MAX)
            .collect()
    }

    /// Payload offsets of every GOT entry and fixup site.
    pub fn pointer_sites(&self) -> Vec<u32> {
        let fixups = (self.fixups.0..self.fixups.1).step_by(4).map(|entry| be32(&self.bytes, entry as usize));
        (self.got.0..self.got.1).step_by(4).chain(fixups).collect()
    }
}

/// SHA-256 (FIPS 180-4).
pub fn sha256(data: &[u8]) -> [u8; 32] {
    const K: [u32; 64] = [
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
        0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
        0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2,
    ];
    let mut state: [u32; 8] =
        [0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19];
    let mut message = data.to_vec();
    message.push(0x80);
    // Zero padding, then the bit length in the last 8 bytes of a whole block.
    message.resize((data.len() + 1 + 8).next_multiple_of(64), 0);
    let bits = (data.len() as u64).wrapping_mul(8).to_be_bytes();
    let len = message.len();
    message[len - 8..].copy_from_slice(&bits);
    for block in message.as_chunks::<64>().0 {
        let mut w = [0u32; 64];
        for (word, bytes) in w.iter_mut().zip(block.as_chunks::<4>().0) {
            *word = u32::from_be_bytes(*bytes);
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16].wrapping_add(s0).wrapping_add(w[i - 7]).wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut h] = state;
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let choice = (e & f) ^ (!e & g);
            let t1 = h.wrapping_add(s1).wrapping_add(choice).wrapping_add(K[i]).wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let majority = (a & b) ^ (a & c) ^ (b & c);
            let t2 = s0.wrapping_add(majority);
            (h, g, f, e, d, c, b, a) = (g, f, e, d.wrapping_add(t1), c, b, a, t1.wrapping_add(t2));
        }
        for (s, v) in state.iter_mut().zip([a, b, c, d, e, f, g, h]) {
            *s = s.wrapping_add(v);
        }
    }
    let mut out = [0u8; 32];
    for (chunk, s) in out.as_chunks_mut::<4>().0.iter_mut().zip(state) {
        *chunk = s.to_be_bytes();
    }
    out
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    fn hex(bytes: &[u8]) -> String {
        bytes.iter().map(|b| format!("{b:02x}")).collect()
    }

    #[test]
    fn sha256_matches_the_fips_vectors() {
        assert_eq!(hex(&sha256(b"")), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        assert_eq!(hex(&sha256(b"abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        let two_blocks = b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        assert_eq!(hex(&sha256(two_blocks)), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        // 55 and 56 bytes: the length fits in the first block, then needs a second one.
        assert_eq!(hex(&sha256(&[b'a'; 55])), "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
        assert_eq!(hex(&sha256(&[b'a'; 56])), "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");
        assert_eq!(hex(&sha256(&[b'a'; 64])), "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");
    }

    /// Layout of the payload `build` returns (offsets).
    pub const GOT: u32 = 0x1B4;
    pub const FIXUPS: u32 = 0x1BC;
    pub const PATCHES: u32 = 0x1C4;
    pub const CTORS: u32 = PATCHES + 2 * PATCH_SIZE;
    pub const CODE: u32 = CTORS + 8;
    pub const DATA: u32 = CODE + 0x20;
    pub const SIZE: u32 = DATA + 0x10;

    /// A small format-3 payload. Code: `entry` (CODE) `li r3, 0; blr`, `static` (CODE + 8)
    /// `li r3, 1; blr`, a hook (CODE + 0x10) `blr`. GOT: {DATA, absolute 0x80001234};
    /// fixups name the header's size word and DATA + 4, which holds CODE + 0x10 (the hook).
    /// Patches: `bl hook` at `call_site` and a write of DATA+8's word (0x60000000) to `write_site`.
    pub fn build(call_site: u32, write_site: u32) -> Vec<u8> {
        let mut p = vec![0u8; SIZE as usize];
        let put = |p: &mut Vec<u8>, at: u32, value: u32| {
            p[at as usize..at as usize + 4].copy_from_slice(&value.to_be_bytes())
        };
        p[..12].copy_from_slice(MAGIC);
        put(&mut p, 0xC, SIZE);
        put(&mut p, 0x130, 3);
        put(&mut p, 0x134, 1);
        p[0x138..0x13F].copy_from_slice(b"RMCPD00");
        put(&mut p, 0x144, 0x0000_1001);
        for (at, value) in [
            (0x148, GOT),
            (0x14C, GOT + 8),
            (0x150, FIXUPS),
            (0x154, FIXUPS + 8),
            (0x158, PATCHES),
            (0x15C, CTORS),
            (0x160, CODE),
            (0x164, CODE),
            (0x168, CODE + 8),
            (0x1A0, 0x1A4),
            (0x1A4, 1),
            (0x1A8, CODE + 8),
            (0x1AC, CTORS + 8),
            (0x1B0, DATA),
            (GOT, DATA),
            (GOT + 4, 0x8000_1234),
            (FIXUPS, 0xC),
            (FIXUPS + 4, DATA + 4),
            (PATCHES, 0x0003_0000),
            (PATCHES + 4, call_site),
            (PATCHES + 8, CODE + 0x10),
            (PATCHES + 16, 0),
            (PATCHES + 20, write_site),
            (PATCHES + 24, DATA + 8),
            (PATCHES + 28, 4),
            (CTORS, u32::MAX),
            (CTORS + 4, CODE + 0x10),
            (CODE, 0x3860_0000),
            (CODE + 4, 0x4E80_0020),
            (CODE + 8, 0x3860_0001),
            (CODE + 12, 0x4E80_0020),
            (CODE + 16, 0x4E80_0020),
            (DATA + 4, CODE + 0x10),
            (DATA + 8, 0x6000_0000),
        ] {
            put(&mut p, at, value);
        }
        p[0x180..0x184].copy_from_slice(b"Thu ");
        p
    }

    #[test]
    fn parses_and_relocates_payloads() {
        let bytes = build(0x8000_4000, 0x8000_4004);
        let payload = WwfcPayload::parse(&bytes).unwrap();
        assert_eq!(
            (payload.name.as_str(), payload.version_string(), payload.size()),
            ("RMCPD00", "0.1.1".into(), SIZE)
        );
        assert_eq!((payload.entry_point, payload.static_entry, payload.ctors_end), (CODE, CODE + 8, CTORS + 8));
        assert_eq!(payload.build_timestamp, "Thu ");
        assert_eq!(payload.ctors(), vec![CODE + 0x10]);
        assert_eq!(payload.body_sha256, sha256(&bytes[0x130..]));
        assert_eq!(payload.patches.len(), 2);
        assert_eq!(payload.patches[0].kind, PatchKind::Call);

        const BASE: u32 = 0x8168_0000;
        let image = payload.relocate(BASE).unwrap();
        let word = |at: u32| be32(&image, at as usize);
        assert_eq!((word(GOT), word(GOT + 4)), (BASE + DATA, 0x8000_1234));
        assert_eq!(word(0xC), BASE + SIZE); // the header's `end` pointer
        assert_eq!(word(DATA + 4), BASE + CODE + 0x10);
        assert_eq!(word(PATCHES + 8), CODE + 0x10); // patch arguments stay offsets
        assert_eq!(image[0x130..0x180], bytes[0x130..0x180]);
        assert_eq!(payload.pointer_sites(), vec![GOT, GOT + 4, 0xC, DATA + 4]);

        // A trailing download buffer is ignored; the hash covers total_size bytes only.
        let mut padded = bytes.clone();
        padded.extend([0xAA; 16]);
        assert_eq!(WwfcPayload::parse(&padded).unwrap().body_sha256, payload.body_sha256);
    }

    #[test]
    fn rejects_malformed_payloads() {
        let good = build(0x8000_4000, 0x8000_4004);
        let corrupt = |at: usize, value: u32| {
            let mut p = good.clone();
            p[at..at + 4].copy_from_slice(&value.to_be_bytes());
            WwfcPayload::parse(&p).map(|_| ()).unwrap_err().to_string()
        };
        assert!(WwfcPayload::parse(&good[..0x100]).is_err());
        assert!(corrupt(0, 0x5858_5858).contains("header"));
        assert!(corrupt(0xC, SIZE + 4).contains("total size"));
        assert!(corrupt(0x130, 2).contains("format version"));
        assert!(corrupt(0x14C, GOT + 6).contains("GOT"));
        assert!(corrupt(0x154, SIZE + 4).contains("fixup"));
        assert!(corrupt(0x15C, CTORS - 4).contains("whole number"));
        assert!(corrupt(0x160, DATA).contains("outside the code"));
        assert!(corrupt(0x1A0, SIZE).contains("StaticConsumerInfo"));
        assert!(corrupt(0x1A4, 2).contains("StaticConsumerInfo version"));
        assert!(corrupt(0x1AC, PATCHES).contains("constructor table"));
        assert!(corrupt(PATCHES as usize, 0x0007_0000).contains("unknown type"));
        let mut bad_fixup = good.clone();
        bad_fixup[FIXUPS as usize..FIXUPS as usize + 4].copy_from_slice(&SIZE.to_be_bytes());
        assert!(WwfcPayload::parse(&bad_fixup).unwrap().relocate(0x8168_0000).is_err());
    }

    #[test]
    fn encodes_every_patch_type() {
        const BASE: u32 = 0x8168_0000;
        let record = |kind, address, arg0, arg1| PatchRecord { offset: 0x600, level: 0, kind, address, arg0, arg1 };
        let words = |r: PatchRecord| -> Vec<(u32, Vec<u32>)> {
            r.writes(BASE, |at, len| Ok((0..len as u32).map(|i| (at + i) as u8).collect()))
                .unwrap()
                .into_iter()
                .map(|(at, bytes)| {
                    (at, bytes.chunks(4).map(|c| c.iter().fold(0, |v, &b| v << 8 | u32::from(b))).collect())
                })
                .collect()
        };
        assert_eq!(words(record(PatchKind::Write, 0x8000_1000, 0x10, 3)), vec![(0x8000_1000, vec![0x10_1112])]);
        assert_eq!(words(record(PatchKind::Write, 0x8000_1000, 0x10, 0)), vec![]);
        assert_eq!(words(record(PatchKind::Branch, 0x8168_0000, 0x20, 0)), vec![(0x8168_0000, vec![0x4800_0020])]);
        assert_eq!(words(record(PatchKind::Call, 0x8168_0040, 0x20, 0)), vec![(0x8168_0040, vec![0x4BFF_FFE1])]);
        assert_eq!(
            words(record(PatchKind::BranchHook, 0x8167_FFF0, 0x8, 0x100)),
            vec![(0x8167_FFF0, vec![0x4800_0018]), (0x8168_0100, vec![0x4BFF_FEF4])]
        );
        assert_eq!(
            words(record(PatchKind::BranchCtrLink, 0x800E_591C, 0xF5C, 12)),
            vec![(0x800E_591C, vec![0x3D80_8168, 0x618C_0F5C, 0x7D89_03A6, 0x4E80_0421])]
        );
        assert_eq!(
            words(record(PatchKind::BranchCtr, 0x8065_8604, 0x8000_3174, 3)),
            vec![(0x8065_8604, vec![0x3C60_8000, 0x6063_3174, 0x7C69_03A6, 0x4E80_0420])]
        );
        assert_eq!(
            words(record(PatchKind::WritePointer, 0x808B_FEA0, 0x280C, 0)),
            vec![(0x808B_FEA0, vec![0x8168_280C])]
        );
        assert_eq!(record(PatchKind::WritePointer, 0x808B_FEA0, 0x280C, 0).destination(BASE), Some(BASE + 0x280C));

        let fails = |r: PatchRecord| r.writes(BASE, |_, len| Ok(vec![0; len])).is_err();
        assert!(fails(record(PatchKind::BranchCtr, 0x8000_1000, 0x10, 32)));
        assert!(fails(record(PatchKind::Branch, 0x8000_1002, 0x10, 0)));
        assert!(fails(record(PatchKind::Call, 0x8000_1000, 0x11, 0)));
        assert!(fails(record(PatchKind::Call, 0x9000_0000, 0x10, 0)), "MEM1 is out of REL24 range from MEM2");
        assert!(fails(record(PatchKind::WritePointer, 0x8000_1001, 0x10, 0)));
        let disabled = PatchRecord { level: 0x14, ..record(PatchKind::Call, 0x8000_1000, 0x10, 0) };
        assert!(disabled.skipped() && record(PatchKind::Call, 0, 0x10, 0).skipped());
    }
}

//! Kamek v2 binaries, the code format of Pulsar mods (`Code.pul`), linked offline at a
//! pinned address the way Kamek's runtime loader links them in guest memory.
//!
//! A binary is a 32-byte header, `code_size` bytes of code and data, then a list of
//! commands: relocations inside the module and patches to the game (writes, branches).
//! Pulsar's `Code.pul` wraps one binary per region behind four big-endian lengths.

use crate::{Error, Result};
use serde::{Deserialize, Serialize};
use sha1::{Digest, Sha1};

/// Where Pulsar's loader stores the SHA-1 of the module's unrelocated code.
pub const PULSAR_SHA1_ADDRESS: u32 = 0x8000_17B0;
/// Base for a module reserved statically at the top of MEM1 (below the FST, BI2 and
/// runtime area) when its region has no known loader placement.
pub const DEFAULT_BASE: u32 = 0x8160_0000;

const HEADER_SIZE: usize = 32;
const MAGIC: &[u8; 8] = b"Kamek\0\0\x02";
/// Command address field meaning "an absolute address follows".
const ABSOLUTE: u32 = 0x00FF_FFFE;

/// Region slots of a Pulsar container, in file order.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Region {
    #[default]
    Pal,
    Usa,
    Japan,
    Korea,
}

impl Region {
    pub fn parse(text: &str) -> Option<Self> {
        match text.to_ascii_lowercase().as_str() {
            "pal" | "p" | "eur" => Some(Self::Pal),
            "usa" | "ntsc-u" | "e" => Some(Self::Usa),
            "japan" | "ntsc-j" | "j" | "jpn" => Some(Self::Japan),
            "korea" | "ntsc-k" | "k" | "kor" => Some(Self::Korea),
            _ => None,
        }
    }

    fn index(self) -> usize {
        self as usize
    }

    /// Where Pulsar's loader puts the module on a console: `(base, heap)`, the address its
    /// `heap->alloc(codeSize + bssSize, 32)` returns at boot and the address of the
    /// `EGG::Heap*` it allocates from (`RKSystem` + 0x24). Mods such as Retro Rewind
    /// check their hook instructions, whose encoding depends on this address.
    pub fn pulsar_placement(self) -> Option<(u32, u32)> {
        match self {
            Self::Pal => Some((0x8039_92E0, 0x802A_40A4)),
            _ => None,
        }
    }

    /// Final `blr` of `EGG::BaseSystem::initMemory`, where Pulsar's loader takes over
    /// (the first bootstrap hook of Retro Rewind's Riivolution XML).
    pub fn default_ctor_hook(self) -> Option<u32> {
        match self {
            Self::Pal => Some(0x8024_2698),
            Self::Usa => Some(0x8024_17DC),
            Self::Japan => Some(0x8024_25B8),
            Self::Korea => None,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CommandKind {
    Addr32 = 1,
    Addr16Lo = 4,
    Addr16Hi = 5,
    Addr16Ha = 6,
    Rel24 = 10,
    Write32 = 32,
    Write16 = 33,
    Write8 = 34,
    CondWritePointer = 35,
    CondWrite32 = 36,
    CondWrite16 = 37,
    CondWrite8 = 38,
    Branch = 64,
    BranchLink = 65,
}

impl CommandKind {
    fn from_id(id: u8) -> Option<Self> {
        use CommandKind::*;
        Some(match id {
            1 => Addr32,
            4 => Addr16Lo,
            5 => Addr16Hi,
            6 => Addr16Ha,
            10 => Rel24,
            32 => Write32,
            33 => Write16,
            34 => Write8,
            35 => CondWritePointer,
            36 => CondWrite32,
            37 => CondWrite16,
            38 => CondWrite8,
            64 => Branch,
            65 => BranchLink,
            _ => return None,
        })
    }

    fn is_conditional(self) -> bool {
        matches!(self, Self::CondWritePointer | Self::CondWrite32 | Self::CondWrite16 | Self::CondWrite8)
    }

    /// Bytes the command reads and writes at its address.
    fn width(self) -> usize {
        match self {
            Self::Addr16Lo | Self::Addr16Hi | Self::Addr16Ha | Self::Write16 | Self::CondWrite16 => 2,
            Self::Write8 | Self::CondWrite8 => 1,
            _ => 4,
        }
    }

    /// Whether the value operand is an address that may be module-relative.
    fn takes_target(self) -> bool {
        !matches!(
            self,
            Self::Write32 | Self::Write16 | Self::Write8 | Self::CondWrite32 | Self::CondWrite16 | Self::CondWrite8
        )
    }
}

/// A command operand address: module-relative offsets have the top bit clear.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Address {
    Relative(u32),
    Absolute(u32),
}

impl Address {
    fn from_value(value: u32) -> Self {
        if value & 0x8000_0000 != 0 {
            Self::Absolute(value)
        } else {
            Self::Relative(value)
        }
    }

    pub fn resolve(self, base: u32) -> u32 {
        match self {
            Self::Relative(offset) => base.wrapping_add(offset),
            Self::Absolute(address) => address,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Command {
    pub kind: CommandKind,
    /// Where the command writes.
    pub address: Address,
    pub value: u32,
    /// Expected current value for conditional writes.
    pub original: Option<u32>,
}

#[derive(Debug, Clone)]
pub struct KamekBinary {
    pub bss_size: u32,
    pub code_size: u32,
    pub ctor_start: u32,
    pub ctor_end: u32,
    /// The unrelocated code and data.
    pub code: Vec<u8>,
    pub commands: Vec<Command>,
}

fn be32(bytes: &[u8], at: usize) -> Option<u32> {
    bytes.get(at..at + 4).map(|b| u32::from_be_bytes(b.try_into().unwrap()))
}

/// The Kamek binary for `region` from a Pulsar `Code.pul`, or `file` itself if it is a
/// plain Kamek binary.
pub fn select_region(file: &[u8], region: Region) -> Result<&[u8]> {
    if file.starts_with(MAGIC) {
        return Ok(file);
    }
    let bad = |what: &str| Error::Format(format!("not a Kamek binary or Pulsar container: {what}"));
    let lengths: Vec<usize> =
        (0..4).map(|i| be32(file, i * 4).map(|l| l as usize)).collect::<Option<_>>().ok_or_else(|| bad("too short"))?;
    if 16 + lengths.iter().sum::<usize>() != file.len() {
        return Err(bad("region lengths do not add up to the file size"));
    }
    let start = 16 + lengths[..region.index()].iter().sum::<usize>();
    let binary = &file[start..start + lengths[region.index()]];
    if binary.is_empty() {
        return Err(Error::Format(format!("the Pulsar container has no {region:?} binary")));
    }
    Ok(binary)
}

impl KamekBinary {
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        let bad = |what: String| Error::Format(format!("Kamek binary: {what}"));
        if bytes.len() < HEADER_SIZE || !bytes.starts_with(MAGIC) {
            return Err(bad("missing `Kamek` v2 header".into()));
        }
        let header = |i: usize| be32(bytes, 8 + 4 * i).unwrap();
        let (bss_size, code_size, ctor_start, ctor_end) = (header(0), header(1), header(2), header(3));
        let code_end = HEADER_SIZE + code_size as usize;
        if code_end > bytes.len() {
            return Err(bad(format!("code size {code_size:#x} exceeds the file")));
        }
        if ctor_start > ctor_end || ctor_end > code_size || ctor_start % 4 != 0 || ctor_end % 4 != 0 {
            return Err(bad(format!("constructor table {ctor_start:#x}..{ctor_end:#x} is invalid")));
        }
        let mut commands = Vec::new();
        let mut at = code_end;
        let next = |at: &mut usize, what: &str| -> Result<u32> {
            let value = be32(bytes, *at).ok_or_else(|| bad(format!("truncated {what} at file offset {at:#x}")))?;
            *at += 4;
            Ok(value)
        };
        while at < bytes.len() {
            let offset = at;
            let header = next(&mut at, "command")?;
            let kind = CommandKind::from_id((header >> 24) as u8)
                .ok_or_else(|| bad(format!("unknown command {} at file offset {offset:#x}", header >> 24)))?;
            let address = match header & 0x00FF_FFFF {
                ABSOLUTE => Address::Absolute(next(&mut at, "address")?),
                relative => Address::Relative(relative),
            };
            let value = next(&mut at, "operand")?;
            let original = if kind.is_conditional() { Some(next(&mut at, "original value")?) } else { None };
            commands.push(Command { kind, address, value, original });
        }
        Ok(Self { bss_size, code_size, ctor_start, ctor_end, code: bytes[HEADER_SIZE..code_end].to_vec(), commands })
    }

    /// SHA-1 of the unrelocated code, which Pulsar records for its integrity checks.
    pub fn sha1(&self) -> [u8; 20] {
        Sha1::digest(&self.code).into()
    }

    /// Links the module at `base`. Relocations inside the module patch the returned image;
    /// every other write goes to `guest`, in command order.
    pub fn link(&self, base: u32, guest: &mut dyn GuestMemory) -> Result<LinkedKamek> {
        if !base.is_multiple_of(32)
            || base.checked_add(self.code_size).and_then(|e| e.checked_add(self.bss_size)).is_none()
        {
            return Err(Error::Format(format!("Kamek base {base:#010x} must be 32-byte aligned and fit in 32 bits")));
        }
        let mut linker = Linker { base, image: self.code.clone(), guest, targets: Vec::new(), pointers: Vec::new() };
        for command in &self.commands {
            linker.apply(command)?;
        }
        let Linker { image, targets, pointers, .. } = linker;
        let ctors =
            (self.ctor_start..self.ctor_end).step_by(4).map(|offset| be32(&image, offset as usize).unwrap()).collect();
        Ok(LinkedKamek {
            base,
            code_size: self.code_size,
            bss_size: self.bss_size,
            ctor_start: self.ctor_start,
            ctor_end: self.ctor_end,
            sha1: self.sha1(),
            image,
            ctors,
            targets,
            pointers,
        })
    }
}

/// Guest memory outside the module that commands read and write.
pub trait GuestMemory {
    fn read(&self, address: u32, out: &mut [u8]) -> Result<()>;
    fn write(&mut self, address: u32, bytes: &[u8]) -> Result<()>;
}

#[derive(Debug, Clone)]
pub struct LinkedKamek {
    pub base: u32,
    pub code_size: u32,
    pub bss_size: u32,
    pub ctor_start: u32,
    pub ctor_end: u32,
    pub sha1: [u8; 20],
    /// The relocated code and data, as it must be placed at `base`.
    pub image: Vec<u8>,
    /// Relocated constructor pointers (may include nulls).
    pub ctors: Vec<u32>,
    /// Branch and address targets of every command, for function discovery.
    pub targets: Vec<u32>,
    /// `(site, target)` for each pointer an `Addr32` command stored.
    pub pointers: Vec<(u32, u32)>,
}

impl LinkedKamek {
    pub fn end(&self) -> u32 {
        self.base + self.code_size
    }
}

struct Linker<'a> {
    base: u32,
    image: Vec<u8>,
    guest: &'a mut dyn GuestMemory,
    targets: Vec<u32>,
    pointers: Vec<(u32, u32)>,
}

impl Linker<'_> {
    /// The image offset of an access wholly inside the module, `None` for one wholly
    /// outside it; an access straddling the module's edge is an error.
    fn local(&self, address: u32, size: usize) -> Result<Option<usize>> {
        let (start, end) = (u64::from(address), u64::from(address) + size as u64);
        let (module_start, module_end) = (u64::from(self.base), u64::from(self.base) + self.image.len() as u64);
        if start >= module_start && end <= module_end {
            Ok(Some((start - module_start) as usize))
        } else if end <= module_start || start >= module_end {
            Ok(None)
        } else {
            Err(Error::Format(format!("Kamek access of {size} bytes at {address:#010x} straddles the module's edge")))
        }
    }

    fn read(&self, address: u32, size: usize) -> Result<u32> {
        let mut bytes = [0u8; 4];
        match self.local(address, size)? {
            Some(offset) => bytes[4 - size..].copy_from_slice(&self.image[offset..offset + size]),
            None => self.guest.read(address, &mut bytes[4 - size..])?,
        }
        Ok(u32::from_be_bytes(bytes))
    }

    fn write(&mut self, address: u32, value: u32, size: usize) -> Result<()> {
        let bytes = &value.to_be_bytes()[4 - size..];
        match self.local(address, size)? {
            Some(offset) => self.image[offset..offset + size].copy_from_slice(bytes),
            None => self.guest.write(address, bytes)?,
        }
        Ok(())
    }

    fn apply(&mut self, command: &Command) -> Result<()> {
        use CommandKind::*;
        let address = command.address.resolve(self.base);
        if matches!(command.address, Address::Relative(_))
            && !matches!(self.local(address, command.kind.width()), Ok(Some(_)))
        {
            return Err(Error::Format(format!(
                "Kamek {:?} writes past the module at offset {:#x}",
                command.kind,
                address - self.base
            )));
        }
        let target = if command.kind.takes_target() {
            Address::from_value(command.value).resolve(self.base)
        } else {
            command.value
        };
        if command.kind.takes_target() {
            self.targets.push(target);
        }
        match command.kind {
            Addr32 => {
                self.write(address, target, 4)?;
                self.pointers.push((address, target));
            }
            Addr16Lo => self.write(address, target & 0xFFFF, 2)?,
            Addr16Hi => self.write(address, target >> 16, 2)?,
            Addr16Ha => self.write(address, target.wrapping_add(0x8000) >> 16, 2)?,
            Rel24 | Branch | BranchLink => {
                let delta = target.wrapping_sub(address) as i32;
                if !address.is_multiple_of(4) || target % 4 != 0 || !(-0x200_0000..0x200_0000).contains(&delta) {
                    return Err(Error::Format(format!(
                        "Kamek {:?} from {address:#010x} cannot reach {target:#010x}",
                        command.kind
                    )));
                }
                let opcode = match command.kind {
                    Branch => 0x4800_0000,
                    BranchLink => 0x4800_0001,
                    _ => self.read(address, 4)? & 0xFC00_0003,
                };
                self.write(address, opcode | (delta as u32 & 0x03FF_FFFC), 4)?;
            }
            Write32 => self.write(address, command.value, 4)?,
            Write16 => self.write(address, command.value & 0xFFFF, 2)?,
            Write8 => self.write(address, command.value & 0xFF, 1)?,
            CondWritePointer | CondWrite32 | CondWrite16 | CondWrite8 => {
                let size = match command.kind {
                    CondWrite16 => 2,
                    CondWrite8 => 1,
                    _ => 4,
                };
                let mask = if size == 4 { u32::MAX } else { (1u32 << (8 * size)) - 1 };
                if self.read(address, size)? == command.original.unwrap_or(0) & mask {
                    self.write(address, target & mask, size)?;
                }
            }
        }
        Ok(())
    }
}

#[cfg(test)]
pub(crate) mod tests {
    use super::*;
    use std::collections::BTreeMap;

    /// Byte-addressed guest memory for tests.
    #[derive(Default)]
    pub(crate) struct FlatMemory(pub BTreeMap<u32, u8>);

    impl GuestMemory for FlatMemory {
        fn read(&self, address: u32, out: &mut [u8]) -> Result<()> {
            for (i, byte) in out.iter_mut().enumerate() {
                *byte = *self
                    .0
                    .get(&(address + i as u32))
                    .ok_or_else(|| Error::Format(format!("unmapped {address:#x}")))?;
            }
            Ok(())
        }
        fn write(&mut self, address: u32, bytes: &[u8]) -> Result<()> {
            for (i, &byte) in bytes.iter().enumerate() {
                self.0.insert(address + i as u32, byte);
            }
            Ok(())
        }
    }

    impl FlatMemory {
        pub(crate) fn word(&self, address: u32) -> u32 {
            let mut bytes = [0; 4];
            self.read(address, &mut bytes).unwrap();
            u32::from_be_bytes(bytes)
        }
    }

    /// A Kamek binary: header, `code` words and `(kind, address field, operands)` commands.
    pub(crate) fn build(
        code: &[u32],
        ctors: (u32, u32),
        bss: u32,
        commands: &[(u8, Option<u32>, u32, &[u32])],
    ) -> Vec<u8> {
        let mut out = MAGIC.to_vec();
        for value in [bss, code.len() as u32 * 4, ctors.0, ctors.1, 0, 0] {
            out.extend(value.to_be_bytes());
        }
        out.extend(code.iter().flat_map(|w| w.to_be_bytes()));
        for &(kind, absolute, relative, operands) in commands {
            let field = if absolute.is_some() { ABSOLUTE } else { relative };
            out.extend(((kind as u32) << 24 | field).to_be_bytes());
            if let Some(address) = absolute {
                out.extend(address.to_be_bytes());
            }
            out.extend(operands.iter().flat_map(|w| w.to_be_bytes()));
        }
        out
    }

    const BASE: u32 = 0x8160_0000;

    #[test]
    fn parses_headers_and_pulsar_containers() {
        let binary = build(&[0x4E80_0020, BASE], (4, 8), 0x20, &[(1, None, 4, &[0])]);
        let mut container = Vec::new();
        for length in [binary.len() as u32, 0, 0, 0] {
            container.extend(length.to_be_bytes());
        }
        container.extend(&binary);
        assert_eq!(select_region(&container, Region::Pal).unwrap(), &binary[..]);
        assert!(select_region(&container, Region::Usa).is_err());
        assert_eq!(select_region(&binary, Region::Korea).unwrap(), &binary[..]);
        assert!(select_region(&container[..20], Region::Pal).is_err());

        let parsed = KamekBinary::parse(&binary).unwrap();
        assert_eq!((parsed.bss_size, parsed.code_size, parsed.ctor_start, parsed.ctor_end), (0x20, 8, 4, 8));
        assert_eq!(
            parsed.commands,
            vec![Command { kind: CommandKind::Addr32, address: Address::Relative(4), value: 0, original: None }]
        );
        // SHA-1 of the eight code bytes, before relocation.
        assert_eq!(parsed.sha1(), <[u8; 20]>::from(Sha1::digest([0x4E, 0x80, 0, 0x20, 0x81, 0x60, 0, 0])));

        let mut truncated = binary.clone();
        truncated.truncate(truncated.len() - 2);
        assert!(KamekBinary::parse(&truncated).is_err());
        assert!(KamekBinary::parse(&build(&[0], (8, 4), 0, &[])).is_err());
        assert!(KamekBinary::parse(&build(&[0], (0, 0), 0, &[(99, None, 0, &[0])])).is_err());
    }

    #[test]
    fn applies_relocations_and_game_patches() {
        // code: [0] lis r3, ?  [4] addi r3, r3, ?  [8] bl ?  [C] blr  [10] .ctors: ptr  [14] data
        let code = [0x3C60_0000, 0x3863_0000, 0x4800_0001, 0x4E80_0020, 0, 0x8000_0000];
        let target = BASE + 0xC;
        let game = 0x8000_4000;
        let commands: &[(u8, Option<u32>, u32, &[u32])] = &[
            (6, None, 2, &[0xC]),                    // Addr16Ha (relative target)
            (4, None, 6, &[0xC]),                    // Addr16Lo
            (10, None, 8, &[game]),                  // Rel24: keeps the bl opcode bits
            (1, None, 0x10, &[0xC]),                 // ctor pointer
            (64, Some(game), 0, &[0x0]),             // b module+0 at the game
            (65, Some(game + 4), 0, &[game + 0x10]), // bl to the game
            (32, Some(0x8000_1614), 0, &[0xDEAD_BEEF]),
            (33, Some(game + 0x12), 0, &[0x1234_5678]),
            (34, Some(game + 0x15), 0, &[0xAB]),
            (36, Some(game + 0x18), 0, &[0x1111_1111, 0x6000_0000]), // matches
            (36, Some(game + 0x1C), 0, &[0x2222_2222, 0x6000_0000]), // does not
            (35, Some(game + 0x20), 0, &[0x4, 0x0]),
            (37, Some(game + 0x24), 0, &[0xBEEF, 0x0]),
            (38, Some(game + 0x27), 0, &[0x77, 0x0]),
        ];
        let binary = KamekBinary::parse(&build(&code, (0x10, 0x14), 0x40, commands)).unwrap();
        let mut guest = FlatMemory::default();
        guest.write(game, &[0; 0x28]).unwrap();
        guest.write(game + 0x18, &0x6000_0000u32.to_be_bytes()).unwrap();
        let linked = binary.link(BASE, &mut guest).unwrap();
        let image = |i: usize| u32::from_be_bytes(linked.image[i..i + 4].try_into().unwrap());
        assert_eq!(image(0), 0x3C60_8160);
        assert_eq!(image(4), 0x3863_000C);
        assert_eq!(image(8), 0x4800_0001 | (game.wrapping_sub(BASE + 8) & 0x03FF_FFFC));
        assert_eq!(linked.ctors, vec![target]);
        assert_eq!(guest.word(game), 0x4800_0000 | (BASE.wrapping_sub(game) & 0x03FF_FFFC));
        assert_eq!(guest.word(game + 4), 0x4800_000D);
        assert_eq!(guest.word(0x8000_1614), 0xDEAD_BEEF);
        assert_eq!(guest.word(game + 0x10), 0x0000_5678);
        assert_eq!(guest.word(game + 0x14), 0x00AB_0000);
        assert_eq!(guest.word(game + 0x18), 0x1111_1111);
        assert_eq!(guest.word(game + 0x1C), 0);
        assert_eq!(guest.word(game + 0x20), BASE + 4);
        assert_eq!(guest.word(game + 0x24), 0xBEEF_0077);
        assert!(linked.targets.contains(&BASE) && linked.targets.contains(&(game + 0x10)));
        assert_eq!(linked.pointers, vec![(BASE + 0x10, target)]);
        assert_eq!(linked.end(), BASE + 0x18);
    }

    #[test]
    fn rejects_unreachable_branches_and_writes_outside_the_module() {
        // MEM2 is more than 32 MiB away from the module.
        let far = KamekBinary::parse(&build(&[0x4800_0000], (4, 4), 0, &[(10, None, 0, &[0x9000_0000])])).unwrap();
        assert!(far.link(BASE, &mut FlatMemory::default()).is_err());
        let misaligned = KamekBinary::parse(&build(&[0], (4, 4), 0, &[(64, None, 0, &[0x2])])).unwrap();
        assert!(misaligned.link(BASE, &mut FlatMemory::default()).is_err());
        let outside = KamekBinary::parse(&build(&[0], (4, 4), 0, &[(32, None, 8, &[0])])).unwrap();
        assert!(outside.link(BASE, &mut FlatMemory::default()).is_err());
        // A word written at code_size - 2: relative, then absolute at the same address.
        let straddle = KamekBinary::parse(&build(&[0, 0], (8, 8), 0, &[(32, None, 6, &[0])])).unwrap();
        assert!(straddle.link(BASE, &mut FlatMemory::default()).is_err());
        let straddle = KamekBinary::parse(&build(&[0, 0], (8, 8), 0, &[(32, Some(BASE + 6), 0, &[0])])).unwrap();
        assert!(straddle.link(BASE, &mut FlatMemory::default()).is_err());
        // The same address takes a halfword, and an absolute word just before the module stays outside.
        let fits = KamekBinary::parse(&build(&[0, 0], (8, 8), 0, &[(33, None, 6, &[0x1234])])).unwrap();
        assert_eq!(fits.link(BASE, &mut FlatMemory::default()).unwrap().image[6..], [0x12, 0x34]);
        let before = KamekBinary::parse(&build(&[0, 0], (8, 8), 0, &[(32, Some(BASE - 2), 0, &[0])])).unwrap();
        assert!(before.link(BASE, &mut FlatMemory::default()).is_err());
        let unaligned_base = KamekBinary::parse(&build(&[0], (4, 4), 0, &[])).unwrap();
        assert!(unaligned_base.link(BASE + 4, &mut FlatMemory::default()).is_err());
        assert!(unaligned_base.link(BASE, &mut FlatMemory::default()).is_ok());
    }
}

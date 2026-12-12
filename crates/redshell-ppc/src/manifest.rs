//! Lift manifest: which modules to load, where to pin them, optional symbols,
//! and binary patches layered on top (the hook for offline Kamek/Pulsar code).

use crate::region::Region;
use crate::{Error, Result};
use serde::{Deserialize, Deserializer, Serialize, Serializer};
use std::path::{Path, PathBuf};

/// Load address of `StaticR.rel` in the PAL (RMCP01) build (see `Region::staticr_base`).
pub const STATICR_PAL_BASE: u32 = 0x805102E0;
/// StaticR BSS address in the PAL build, as doldecomp/mkw uses, so decomp symbols line up.
pub const STATICR_PAL_BSS: u32 = 0x809BD6E0;

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct Manifest {
    /// Directory that relative paths resolve against.
    #[serde(skip)]
    pub root: PathBuf,
    /// The retail disc the image comes from, when known; payloads for another build are refused.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub region: Option<Region>,
    pub dol: ModuleFile,
    #[serde(default)]
    pub rels: Vec<RelModule>,
    #[serde(default)]
    pub patches: Vec<Patch>,
    /// Functions whose lifted body is replaced by a call into the runtime's HLE layer.
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub hle: Vec<HleOverride>,
    /// A Kamek module (Pulsar `Code.pul`) linked offline into the image.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub kamek: Option<KamekModule>,
    /// A WiiLink WFC payload (e.g. Retro WFC's) relocated offline, its game patches applied.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub wwfc: Option<WwfcModule>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct WwfcModule {
    /// The payload as the server sends it (`rwfc-payload-RMCPD00.bin`).
    pub path: PathBuf,
    /// Pinned load address (32-byte aligned); defaults to `wwfc::DEFAULT_BASE`.
    #[serde(default, with = "hex_u32_opt", skip_serializing_if = "Option::is_none")]
    pub base: Option<u32>,
}

impl WwfcModule {
    pub fn base(&self) -> u32 {
        self.base.unwrap_or(crate::wwfc::DEFAULT_BASE)
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct KamekModule {
    /// A Kamek v2 binary or a Pulsar container with one binary per region.
    pub path: PathBuf,
    #[serde(default)]
    pub region: Region,
    /// Pinned load address (32-byte aligned). By default, where Pulsar's loader places
    /// the module on a console for the region (allocated from `heap`), else a static
    /// reservation at the top of MEM1.
    #[serde(default, with = "hex_u32_opt", skip_serializing_if = "Option::is_none")]
    pub base: Option<u32>,
    /// Address of the `EGG::Heap*` the runtime allocates the module from at the
    /// constructor hook (the allocation must return `base`). Without it, the module's
    /// memory is reserved above the MEM1 arena.
    #[serde(default, with = "hex_u32_opt", skip_serializing_if = "Option::is_none")]
    pub heap: Option<u32>,
    /// The instruction the runtime replaces with the module loader (a final `blr`);
    /// defaults to the region's end of `EGG::BaseSystem::initMemory`.
    #[serde(default, with = "hex_u32_opt", skip_serializing_if = "Option::is_none")]
    pub ctor_hook: Option<u32>,
}

impl KamekModule {
    /// `(base, heap)`: the given base, or the region's Pulsar placement, or the static default.
    pub fn placement(&self) -> (u32, Option<u32>) {
        match (self.base, self.region.pulsar_placement()) {
            (Some(base), _) => (base, self.heap),
            (None, Some((base, heap))) => (base, Some(self.heap.unwrap_or(heap))),
            (None, None) => (crate::kamek::DEFAULT_BASE, self.heap),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct ModuleFile {
    pub path: PathBuf,
    /// Optional dtk `symbols.txt` with absolute addresses.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub symbols: Option<PathBuf>,
}

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct RelModule {
    pub path: PathBuf,
    #[serde(with = "hex_u32")]
    pub base: u32,
    /// BSS address; defaults to just after the module image.
    #[serde(default, with = "hex_u32_opt", skip_serializing_if = "Option::is_none")]
    pub bss: Option<u32>,
    /// Optional dtk `symbols.txt`; addresses may be absolute or section-relative.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub symbols: Option<PathBuf>,
}

/// Big-endian `words` or raw `bytes` written over the loaded (and relocated) image
/// before analysis, or over low memory (below 0x80004000) at boot. With `original`, the
/// patch applies only where the image holds exactly those bytes (Riivolution's region checks).
#[derive(Debug, Clone, Default, Serialize, Deserialize, PartialEq, Eq)]
pub struct Patch {
    #[serde(with = "hex_u32")]
    pub address: u32,
    #[serde(default, with = "hex_u32_vec", skip_serializing_if = "Vec::is_empty")]
    pub words: Vec<u32>,
    #[serde(default, with = "hex_bytes", skip_serializing_if = "Vec::is_empty")]
    pub bytes: Vec<u8>,
    #[serde(default, with = "hex_bytes", skip_serializing_if = "Vec::is_empty")]
    pub original: Vec<u8>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub comment: Option<String>,
}

impl Patch {
    pub fn words(address: u32, words: Vec<u32>) -> Self {
        Self { address, words, ..Self::default() }
    }

    pub fn bytes(address: u32, bytes: Vec<u8>) -> Self {
        Self { address, bytes, ..Self::default() }
    }

    /// The bytes to write; a patch gives either words or bytes.
    pub fn data(&self) -> Result<Vec<u8>> {
        if !self.words.is_empty() && !self.bytes.is_empty() {
            return Err(Error::Manifest(format!("patch at {:#010x} has both words and bytes", self.address)));
        }
        Ok(if self.words.is_empty() {
            self.bytes.clone()
        } else {
            self.words.iter().flat_map(|w| w.to_be_bytes()).collect()
        })
    }
}

/// A guest function implemented by the runtime. `name` is the key the runtime binds its
/// handler to; `address` defaults to the address of the function symbol with that name.
#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct HleOverride {
    pub name: String,
    #[serde(default, with = "hex_u32_opt", skip_serializing_if = "Option::is_none")]
    pub address: Option<u32>,
}

impl HleOverride {
    /// Checks that `name` can be used as a runtime handler key and inside generated C++
    /// (comments and string literals): non-empty, without control characters such as newlines.
    pub fn validate_name(name: &str) -> Result<()> {
        if name.is_empty() || name.chars().any(char::is_control) {
            return Err(Error::Manifest(format!("HLE name {name:?} is empty or contains control characters")));
        }
        Ok(())
    }

    /// Parses a plain-text list: one `Name` or `0xADDRESS Name` per line, `#` starts a comment.
    pub fn parse_list(text: &str) -> Result<Vec<Self>> {
        let mut list = Vec::new();
        for (line_no, raw) in text.lines().enumerate() {
            let line = raw.split('#').next().unwrap_or_default().trim();
            let fields: Vec<&str> = line.split_whitespace().collect();
            let bad = || Error::Manifest(format!("HLE list line {}: expected `Name` or `0xADDRESS Name`", line_no + 1));
            match fields.as_slice() {
                [] => {}
                [name] => {
                    Self::validate_name(name)?;
                    list.push(Self { name: name.to_string(), address: None });
                }
                [address, name] => {
                    let address = crate::symbols::parse_u32(address).ok_or_else(bad)?;
                    Self::validate_name(name)?;
                    list.push(Self { name: name.to_string(), address: Some(address) });
                }
                _ => return Err(bad()),
            }
        }
        Ok(list)
    }
}

impl Manifest {
    /// The standard Mario Kart Wii layout produced by `redshell extract`.
    pub fn for_extracted_dir(root: &Path, rel_base: u32) -> Self {
        Self {
            root: root.to_path_buf(),
            region: None,
            dol: ModuleFile { path: "sys/main.dol".into(), symbols: None },
            rels: vec![RelModule { path: "files/rel/StaticR.rel".into(), base: rel_base, bss: None, symbols: None }],
            patches: Vec::new(),
            hle: Vec::new(),
            kamek: None,
            wwfc: None,
        }
    }

    pub fn load(path: &Path) -> Result<Self> {
        let text =
            std::fs::read_to_string(path).map_err(|source| Error::Io { path: path.display().to_string(), source })?;
        let mut manifest: Self = serde_json::from_str(&text).map_err(|e| Error::Manifest(e.to_string()))?;
        // A bare file name has an empty parent, which means the current directory.
        manifest.root = path.parent().filter(|p| !p.as_os_str().is_empty()).unwrap_or(Path::new(".")).to_path_buf();
        Ok(manifest)
    }

    pub fn resolve(&self, path: &Path) -> PathBuf {
        if path.is_absolute() {
            path.to_path_buf()
        } else {
            self.root.join(path)
        }
    }

    pub fn to_json(&self) -> String {
        serde_json::to_string_pretty(self).expect("manifest serializes")
    }

    /// A copy whose module and symbol paths are all absolute, so it no longer depends on `root`.
    pub fn absolutized(&self) -> Self {
        let root = std::path::absolute(&self.root).unwrap_or_else(|_| self.root.clone());
        let resolve = |path: &Path| if path.is_absolute() { path.to_path_buf() } else { root.join(path) };
        let mut manifest = self.clone();
        manifest.dol.path = resolve(&self.dol.path);
        manifest.dol.symbols = self.dol.symbols.as_deref().map(resolve);
        for rel in &mut manifest.rels {
            rel.path = resolve(&rel.path);
            rel.symbols = rel.symbols.as_deref().map(resolve);
        }
        if let Some(kamek) = &mut manifest.kamek {
            kamek.path = resolve(&kamek.path);
        }
        if let Some(wwfc) = &mut manifest.wwfc {
            wwfc.path = resolve(&wwfc.path);
        }
        manifest.root = root;
        manifest
    }

    /// Writes the manifest with absolute paths, so `load` works from wherever it is saved.
    pub fn save(&self, path: &Path) -> Result<()> {
        std::fs::write(path, self.absolutized().to_json())
            .map_err(|source| Error::Io { path: path.display().to_string(), source })
    }
}

fn parse_hex(text: &str) -> std::result::Result<u32, String> {
    crate::symbols::parse_u32(text).ok_or_else(|| format!("invalid address `{text}`"))
}

mod hex_u32 {
    use super::*;
    pub fn serialize<S: Serializer>(value: &u32, s: S) -> std::result::Result<S::Ok, S::Error> {
        s.serialize_str(&format!("0x{value:08X}"))
    }
    pub fn deserialize<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<u32, D::Error> {
        parse_hex(&String::deserialize(d)?).map_err(serde::de::Error::custom)
    }
}

mod hex_u32_opt {
    use super::*;
    pub fn serialize<S: Serializer>(value: &Option<u32>, s: S) -> std::result::Result<S::Ok, S::Error> {
        match value {
            Some(v) => s.serialize_str(&format!("0x{v:08X}")),
            None => s.serialize_none(),
        }
    }
    pub fn deserialize<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<Option<u32>, D::Error> {
        Option::<String>::deserialize(d)?.map(|t| parse_hex(&t).map_err(serde::de::Error::custom)).transpose()
    }
}

mod hex_u32_vec {
    use super::*;
    pub fn serialize<S: Serializer>(values: &[u32], s: S) -> std::result::Result<S::Ok, S::Error> {
        s.collect_seq(values.iter().map(|v| format!("0x{v:08X}")))
    }
    pub fn deserialize<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<Vec<u32>, D::Error> {
        Vec::<String>::deserialize(d)?.iter().map(|t| parse_hex(t).map_err(serde::de::Error::custom)).collect()
    }
}

/// Bytes as a hex string, e.g. "0000000A".
mod hex_bytes {
    use super::*;
    pub fn serialize<S: Serializer>(bytes: &[u8], s: S) -> std::result::Result<S::Ok, S::Error> {
        s.serialize_str(&bytes.iter().map(|b| format!("{b:02X}")).collect::<String>())
    }
    pub fn deserialize<'de, D: Deserializer<'de>>(d: D) -> std::result::Result<Vec<u8>, D::Error> {
        parse_hex_bytes(&String::deserialize(d)?).map_err(serde::de::Error::custom)
    }
}

/// Parses an even-length hex string such as "4E800020" (an optional `0x` prefix is allowed).
pub fn parse_hex_bytes(text: &str) -> std::result::Result<Vec<u8>, String> {
    let digits = text.trim();
    let digits = digits.strip_prefix("0x").or_else(|| digits.strip_prefix("0X")).unwrap_or(digits);
    if !digits.len().is_multiple_of(2) || !digits.bytes().all(|c| c.is_ascii_hexdigit()) {
        return Err(format!("invalid hex bytes `{text}`"));
    }
    Ok((0..digits.len()).step_by(2).map(|i| u8::from_str_radix(&digits[i..i + 2], 16).unwrap()).collect())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn round_trips_json_with_hex_addresses() {
        let mut manifest = Manifest::for_extracted_dir(Path::new("/x"), STATICR_PAL_BASE);
        manifest.patches.push(Patch { comment: Some("nop".into()), ..Patch::words(0x80001000, vec![0x60000000]) });
        manifest.patches.push(Patch { original: vec![0x4E, 0x80, 0, 0x20], ..Patch::bytes(0x80001200, vec![1]) });
        manifest.kamek = Some(KamekModule {
            path: "Code.pul".into(),
            region: crate::kamek::Region::Pal,
            base: Some(0x81600000),
            heap: None,
            ctor_hook: None,
        });
        manifest.wwfc = Some(WwfcModule { path: "rwfc-payload-RMCPD00.bin".into(), base: Some(0x8168_0000) });
        let json = manifest.to_json();
        assert!(json.contains("\"0x805102E0\""));
        assert!(json.contains("\"bytes\": \"01\"") && json.contains("\"original\": \"4E800020\""));
        assert!(json.contains("\"region\": \"pal\""));
        assert!(json.contains("\"wwfc\"") && json.contains("\"0x81680000\""));
        let mut parsed: Manifest = serde_json::from_str(&json).unwrap();
        parsed.root = manifest.root.clone();
        assert_eq!(parsed, manifest);
        assert_eq!(parsed.resolve(Path::new("sys/main.dol")), PathBuf::from("/x/sys/main.dol"));

        // Manifests written before byte patches and Kamek modules still load.
        let old: Manifest = serde_json::from_str(
            r#"{"dol": {"path": "main.dol"}, "patches": [{"address": "0x80001000", "words": ["0x60000000"]}]}"#,
        )
        .unwrap();
        assert_eq!(old.patches[0].data().unwrap(), vec![0x60, 0, 0, 0]);
        assert!(old.kamek.is_none() && old.wwfc.is_none());
        let wwfc: WwfcModule = serde_json::from_str(r#"{"path": "p.bin"}"#).unwrap();
        assert_eq!(wwfc.base(), crate::wwfc::DEFAULT_BASE);
        let mut kamek: KamekModule = serde_json::from_str(r#"{"path": "Code.pul"}"#).unwrap();
        assert_eq!(kamek.region, crate::kamek::Region::Pal);
        assert_eq!(kamek.placement(), (0x8039_92E0, Some(0x802A_40A4)));
        kamek.base = Some(0x8160_0000);
        assert_eq!(kamek.placement(), (0x8160_0000, None));
        kamek.region = crate::kamek::Region::Korea;
        kamek.base = None;
        assert_eq!(kamek.placement(), (crate::kamek::DEFAULT_BASE, None));
        let both = Patch { bytes: vec![1], ..Patch::words(0x80001000, vec![0]) };
        assert!(both.data().is_err());
        assert_eq!(parse_hex_bytes("0x0a0B"), Ok(vec![0x0A, 0x0B]));
        assert!(parse_hex_bytes("ABC").is_err());
    }

    #[test]
    fn parses_hle_lists_and_round_trips_them() {
        let list = HleOverride::parse_list("# OS\nOSReport\n\n0x801A1234 Custom  # explicit\n").unwrap();
        assert_eq!(
            list,
            vec![
                HleOverride { name: "OSReport".into(), address: None },
                HleOverride { name: "Custom".into(), address: Some(0x801A1234) },
            ]
        );
        assert!(HleOverride::parse_list("a b c").is_err());
        assert!(HleOverride::parse_list("0xZZ Name").is_err());
        assert!(HleOverride::parse_list("Bad\u{1}Name").is_err());
        assert!(HleOverride::validate_name("Line\nBreak").is_err());
        assert!(HleOverride::validate_name("").is_err());
        assert!(HleOverride::validate_name("createScene__Q23EGG12SceneManagerFiPQ23EGG5Scene").is_ok());

        let mut manifest = Manifest::for_extracted_dir(Path::new("/x"), STATICR_PAL_BASE);
        assert!(!manifest.to_json().contains("hle"));
        manifest.hle = list;
        let mut parsed: Manifest = serde_json::from_str(&manifest.to_json()).unwrap();
        parsed.root = manifest.root.clone();
        assert_eq!(parsed, manifest);
    }

    #[test]
    fn saved_manifest_loads_back_from_another_directory() {
        let base = std::env::temp_dir().join(format!("redshell-manifest-test-{}", std::process::id()));
        let (extracted, out) = (base.join("extracted"), base.join("out"));
        std::fs::create_dir_all(&out).unwrap();
        let mut manifest = Manifest::for_extracted_dir(&extracted, STATICR_PAL_BASE);
        manifest.dol.symbols = Some("symbols.txt".into());
        manifest.rels[0].symbols = Some(base.join("rel_symbols.txt"));

        let saved = out.join("manifest.json");
        manifest.save(&saved).unwrap();
        let loaded = Manifest::load(&saved).unwrap();
        assert_eq!(loaded.root, out);
        assert_eq!(loaded.resolve(&loaded.dol.path), extracted.join("sys/main.dol"));
        assert_eq!(loaded.resolve(loaded.dol.symbols.as_ref().unwrap()), extracted.join("symbols.txt"));
        assert_eq!(loaded.resolve(&loaded.rels[0].path), extracted.join("files/rel/StaticR.rel"));
        assert_eq!(loaded.resolve(loaded.rels[0].symbols.as_ref().unwrap()), base.join("rel_symbols.txt"));
        assert_eq!(loaded.rels[0].base, STATICR_PAL_BASE);
        std::fs::remove_dir_all(&base).unwrap();
    }
}

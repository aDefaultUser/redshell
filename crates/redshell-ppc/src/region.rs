//! The four retail Mario Kart Wii discs (`RMCP01`, `RMCE01`, `RMCJ01`, `RMCK01`) and the
//! per-region addresses lifting depends on.
//!
//! Section layouts are from MKW-SP's `port.py` (MIT), and the Pulsar addresses from
//! Pulsar's `GameSource/versions.txt` and `PulsarPackCreator/Resources/Base.xml` (MIT);
//! the two sources agree wherever they overlap, and the PAL row matches a retail
//! `RMCP01` disc. A disc is identified by its game ID and confirmed by the layout of
//! its `main.dol` and `StaticR.rel`, which differ between all four builds.

use crate::dol::Dol;
use crate::rel::Rel;
use crate::SectionKind;
use serde::{Deserialize, Serialize};

/// Start of the DOL's main text section in every region.
const DOL_TEXT_START: u32 = 0x8000_72C0;

/// Region slots of a Pulsar container, in file order, and the disc regions they target.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(rename_all = "lowercase")]
pub enum Region {
    #[default]
    Pal,
    Usa,
    Japan,
    Korea,
}

/// Per-region layout facts.
struct Layout {
    game_id: &'static str,
    /// Where the game loads `StaticR.rel` and allocates its BSS.
    staticr_base: u32,
    staticr_bss: u32,
    /// End of the DOL text section starting at `DOL_TEXT_START`.
    dol_text_end: u32,
    /// Size of `StaticR.rel`'s text section (section 1).
    staticr_text_size: u32,
    /// `RKSystem` (the first object in the DOL BSS) + 0x24: its `EGG::Heap*`.
    pulsar_heap: u32,
    /// Final `blr` of `EGG::BaseSystem::initMemory`, Pulsar's DOL bootstrap hook.
    ctor_hook: u32,
}

const LAYOUTS: [Layout; 4] = [
    Layout {
        game_id: "RMCP01",
        staticr_base: 0x8051_02E0,
        staticr_bss: 0x809B_D6E0,
        dol_text_end: 0x8024_4DE0,
        staticr_text_size: 0x8088_F400 - 0x8051_03B4,
        pulsar_heap: 0x802A_40A4,
        ctor_hook: 0x8024_2698,
    },
    Layout {
        game_id: "RMCE01",
        staticr_base: 0x8050_BF60,
        staticr_bss: 0x809B_8F20,
        dol_text_end: 0x8024_4D40,
        staticr_text_size: 0x8088_AFD0 - 0x8050_C034,
        pulsar_heap: 0x8029_FD24,
        ctor_hook: 0x8024_17DC,
    },
    Layout {
        game_id: "RMCJ01",
        staticr_base: 0x8050_FC60,
        staticr_bss: 0x809B_C740,
        dol_text_end: 0x8024_4D00,
        staticr_text_size: 0x8088_EA6C - 0x8050_FD34,
        pulsar_heap: 0x802A_3A24,
        ctor_hook: 0x8024_25B8,
    },
    Layout {
        game_id: "RMCK01",
        staticr_base: 0x804F_E300,
        staticr_bss: 0x809A_BD20,
        dol_text_end: 0x8024_5160,
        staticr_text_size: 0x8087_D7C0 - 0x804F_E3D4,
        pulsar_heap: 0x8029_20A4,
        ctor_hook: 0x8024_2A0C,
    },
];

impl Region {
    pub const ALL: [Self; 4] = [Self::Pal, Self::Usa, Self::Japan, Self::Korea];

    pub fn parse(text: &str) -> Option<Self> {
        match text.to_ascii_lowercase().as_str() {
            "pal" | "p" | "eur" => Some(Self::Pal),
            "usa" | "ntsc-u" | "e" => Some(Self::Usa),
            "japan" | "ntsc-j" | "j" | "jpn" => Some(Self::Japan),
            "korea" | "ntsc-k" | "k" | "kor" => Some(Self::Korea),
            _ => None,
        }
    }

    pub(crate) fn index(self) -> usize {
        self as usize
    }

    fn layout(self) -> &'static Layout {
        &LAYOUTS[self.index()]
    }

    /// The retail disc's game ID, such as `RMCP01`.
    pub fn game_id(self) -> &'static str {
        self.layout().game_id
    }

    /// The four-character game code (`RMCP`), which also names WWFC payloads (`RMCPD00`).
    pub fn game_code(self) -> &'static str {
        &self.game_id()[..4]
    }

    pub fn from_game_id(game_id: &str) -> Option<Self> {
        Self::ALL.into_iter().find(|r| r.game_id() == game_id)
    }

    /// Where the game loads `StaticR.rel`.
    pub fn staticr_base(self) -> u32 {
        self.layout().staticr_base
    }

    /// Where the game allocates `StaticR.rel`'s BSS.
    pub fn staticr_bss(self) -> u32 {
        self.layout().staticr_bss
    }

    /// Where Pulsar's loader puts the module on a console: `(base, heap)`, the address its
    /// `heap->alloc(codeSize + bssSize, 32)` returns at boot and the address of the
    /// `EGG::Heap*` it allocates from (`RKSystem` + 0x24). Mods such as Retro Rewind
    /// check their hook instructions, whose encoding depends on this address. Only the
    /// PAL allocation has been observed; elsewhere `pulsar_heap` is known but the base is not.
    pub fn pulsar_placement(self) -> Option<(u32, u32)> {
        match self {
            Self::Pal => Some((0x8039_92E0, self.pulsar_heap())),
            _ => None,
        }
    }

    /// The `EGG::Heap*` Pulsar's loader allocates the module from.
    pub fn pulsar_heap(self) -> u32 {
        self.layout().pulsar_heap
    }

    /// Final `blr` of `EGG::BaseSystem::initMemory`, where Pulsar's loader takes over
    /// (the DOL bootstrap hook of Pulsar's Riivolution XML).
    pub fn default_ctor_hook(self) -> u32 {
        self.layout().ctor_hook
    }

    /// Whether `dol` has this region's main text section.
    pub fn matches_dol(self, dol: &Dol) -> bool {
        dol.sections.iter().any(|s| {
            s.kind == SectionKind::Code && s.address == DOL_TEXT_START && s.end() == self.layout().dol_text_end
        })
    }

    /// Whether `rel` has this region's `StaticR.rel` text section.
    pub fn matches_staticr(self, rel: &Rel) -> bool {
        rel.sections.get(1).is_some_and(|s| s.executable && s.size == self.layout().staticr_text_size)
    }

    /// The region whose `main.dol` (and `StaticR.rel`, when given) this is.
    pub fn of_code(dol: &Dol, staticr: Option<&Rel>) -> Option<Self> {
        Self::ALL.into_iter().find(|r| r.matches_dol(dol) && staticr.is_none_or(|rel| r.matches_staticr(rel)))
    }

    /// Identifies a disc from its game ID (`sys/boot.bin`, if any) and code. The ID must
    /// be one of the four retail discs and agree with the code; without an ID the code
    /// alone decides.
    pub fn identify(game_id: Option<&str>, dol: &Dol, staticr: Option<&Rel>) -> std::result::Result<Self, String> {
        let by_code = Self::of_code(dol, staticr);
        let Some(game_id) = game_id else {
            return by_code.ok_or_else(|| {
                "main.dol and StaticR.rel match no retail Mario Kart Wii layout (RMCP01, RMCE01, RMCJ01, RMCK01)"
                    .to_string()
            });
        };
        let region = Self::from_game_id(game_id).ok_or_else(|| {
            format!("game ID {game_id:?} is not a supported Mario Kart Wii disc (RMCP01, RMCE01, RMCJ01 or RMCK01)")
        })?;
        match by_code {
            Some(code) if code == region => Ok(region),
            Some(code) => Err(format!("the disc header says {game_id} but main.dol is {}'s", code.game_id())),
            None => Err(format!(
                "main.dol or StaticR.rel does not have the {game_id} layout (modified or another revision?)"
            )),
        }
    }
}

impl std::fmt::Display for Region {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(self.game_id())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A DOL with just the main text section, `end - DOL_TEXT_START` bytes long.
    fn dol(end: u32) -> Dol {
        let text = vec![0u8; (end - DOL_TEXT_START) as usize];
        Dol::parse(&crate::dol::build_dol_for_tests(DOL_TEXT_START, &text, 0x8000_6460, &[0; 4])).unwrap()
    }

    fn staticr(text_size: u32) -> Rel {
        let section = |offset, size, executable| crate::rel::RelSectionInfo { offset, size, executable };
        Rel {
            id: 1,
            version: 3,
            sections: vec![section(0, 0, false), section(0xD4, text_size, true), section(0, 0x78B0, false)],
            bss_size: 0x78B0,
            bss_align: 32,
            fix_size: 0,
            prolog: (0, 0),
            epilog: (0, 0),
            unresolved: (0, 0),
            relocations: Vec::new(),
            file: Vec::new(),
        }
    }

    #[test]
    fn game_ids_and_layouts_identify_each_region() {
        for region in Region::ALL {
            let layout = region.layout();
            assert_eq!(Region::from_game_id(region.game_id()), Some(region));
            assert_eq!(Region::parse(&format!("{:?}", region)), Some(region));
            // StaticR's text follows the 0xD4-byte header and section table in every build.
            assert!(layout.staticr_bss > layout.staticr_base + 0xD4 + layout.staticr_text_size);
            let (code, rel) = (dol(layout.dol_text_end), staticr(layout.staticr_text_size));
            assert_eq!(Region::of_code(&code, Some(&rel)), Some(region));
            assert_eq!(Region::identify(Some(region.game_id()), &code, Some(&rel)), Ok(region));
            assert_eq!(Region::identify(None, &code, None), Ok(region));
            assert!(Region::from_game_id(&region.game_id().replace("01", "02")).is_none());
        }
        assert_eq!(Region::Pal.pulsar_placement(), Some((0x8039_92E0, 0x802A_40A4)));
        assert!(Region::ALL[1..].iter().all(|r| r.pulsar_placement().is_none()));
        assert_eq!(Region::Usa.game_code(), "RMCE");
        assert_eq!(Region::Korea.to_string(), "RMCK01");
    }

    #[test]
    fn mismatched_or_unknown_discs_are_rejected() {
        let pal = dol(Region::Pal.layout().dol_text_end);
        let usa_rel = staticr(Region::Usa.layout().staticr_text_size);
        assert!(Region::identify(Some("RMCE01"), &pal, None).unwrap_err().contains("RMCP01's"));
        assert!(Region::identify(Some("RMCP01"), &pal, Some(&usa_rel)).unwrap_err().contains("layout"));
        assert!(Region::identify(Some("RMCP02"), &pal, None).unwrap_err().contains("not a supported"));
        assert!(Region::identify(Some("RSBE01"), &pal, None).is_err());
        assert!(Region::identify(None, &dol(0x8024_0000), None).is_err());
        assert_eq!(Region::of_code(&pal, Some(&usa_rel)), None);
    }
}

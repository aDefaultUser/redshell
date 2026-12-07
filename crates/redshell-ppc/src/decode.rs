//! PowerPC 750CL (Broadway/Gekko) instruction decoding, including paired singles.

macro_rules! opcodes {
    ($($variant:ident => $name:literal,)*) => {
        #[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
        pub enum Opcode { $($variant,)* }

        impl Opcode {
            pub const ALL: &'static [Opcode] = &[$(Opcode::$variant,)*];

            pub fn mnemonic(self) -> &'static str {
                match self { $(Opcode::$variant => $name,)* }
            }
        }
    };
}

opcodes! {
    Illegal => "<illegal>",
    // Integer arithmetic and logic.
    Add => "add", Addc => "addc", Adde => "adde", Addi => "addi", Addic => "addic", AddicDot => "addic.",
    Addis => "addis", Addme => "addme", Addze => "addze", Divw => "divw", Divwu => "divwu",
    Mulhw => "mulhw", Mulhwu => "mulhwu", Mulli => "mulli", Mullw => "mullw", Neg => "neg",
    Subf => "subf", Subfc => "subfc", Subfe => "subfe", Subfic => "subfic", Subfme => "subfme",
    Subfze => "subfze",
    And => "and", Andc => "andc", AndiDot => "andi.", AndisDot => "andis.", Cntlzw => "cntlzw",
    Eqv => "eqv", Extsb => "extsb", Extsh => "extsh", Nand => "nand", Nor => "nor", Or => "or",
    Orc => "orc", Ori => "ori", Oris => "oris", Xor => "xor", Xori => "xori", Xoris => "xoris",
    Rlwimi => "rlwimi", Rlwinm => "rlwinm", Rlwnm => "rlwnm", Slw => "slw", Sraw => "sraw",
    Srawi => "srawi", Srw => "srw",
    Cmp => "cmp", Cmpi => "cmpi", Cmpl => "cmpl", Cmpli => "cmpli",
    // Branches and condition register.
    B => "b", Bc => "bc", Bcctr => "bcctr", Bclr => "bclr",
    Crand => "crand", Crandc => "crandc", Creqv => "creqv", Crnand => "crnand", Crnor => "crnor",
    Cror => "cror", Crorc => "crorc", Crxor => "crxor", Mcrf => "mcrf", Mcrxr => "mcrxr",
    Mfcr => "mfcr", Mtcrf => "mtcrf",
    // Loads and stores.
    Lbz => "lbz", Lbzu => "lbzu", Lbzux => "lbzux", Lbzx => "lbzx",
    Lha => "lha", Lhau => "lhau", Lhaux => "lhaux", Lhax => "lhax",
    Lhz => "lhz", Lhzu => "lhzu", Lhzux => "lhzux", Lhzx => "lhzx",
    Lwz => "lwz", Lwzu => "lwzu", Lwzux => "lwzux", Lwzx => "lwzx",
    Lhbrx => "lhbrx", Lwbrx => "lwbrx", Lmw => "lmw", Lswi => "lswi", Lswx => "lswx", Lwarx => "lwarx",
    Stb => "stb", Stbu => "stbu", Stbux => "stbux", Stbx => "stbx",
    Sth => "sth", Sthu => "sthu", Sthux => "sthux", Sthx => "sthx",
    Stw => "stw", Stwu => "stwu", Stwux => "stwux", Stwx => "stwx",
    Sthbrx => "sthbrx", Stwbrx => "stwbrx", Stmw => "stmw", Stswi => "stswi", Stswx => "stswx",
    StwcxDot => "stwcx.",
    // Floating point.
    Lfd => "lfd", Lfdu => "lfdu", Lfdux => "lfdux", Lfdx => "lfdx",
    Lfs => "lfs", Lfsu => "lfsu", Lfsux => "lfsux", Lfsx => "lfsx",
    Stfd => "stfd", Stfdu => "stfdu", Stfdux => "stfdux", Stfdx => "stfdx",
    Stfs => "stfs", Stfsu => "stfsu", Stfsux => "stfsux", Stfsx => "stfsx", Stfiwx => "stfiwx",
    Fabs => "fabs", Fadd => "fadd", Fadds => "fadds", Fcmpo => "fcmpo", Fcmpu => "fcmpu",
    Fctiw => "fctiw", Fctiwz => "fctiwz", Fdiv => "fdiv", Fdivs => "fdivs", Fmadd => "fmadd",
    Fmadds => "fmadds", Fmr => "fmr", Fmsub => "fmsub", Fmsubs => "fmsubs", Fmul => "fmul",
    Fmuls => "fmuls", Fnabs => "fnabs", Fneg => "fneg", Fnmadd => "fnmadd", Fnmadds => "fnmadds",
    Fnmsub => "fnmsub", Fnmsubs => "fnmsubs", Fres => "fres", Frsp => "frsp", Frsqrte => "frsqrte",
    Fsel => "fsel", Fsub => "fsub", Fsubs => "fsubs",
    Mcrfs => "mcrfs", Mffs => "mffs", Mtfsb0 => "mtfsb0", Mtfsb1 => "mtfsb1", Mtfsf => "mtfsf",
    Mtfsfi => "mtfsfi",
    // Paired singles.
    PsqL => "psq_l", PsqLu => "psq_lu", PsqLux => "psq_lux", PsqLx => "psq_lx",
    PsqSt => "psq_st", PsqStu => "psq_stu", PsqStux => "psq_stux", PsqStx => "psq_stx",
    PsAbs => "ps_abs", PsAdd => "ps_add", PsCmpo0 => "ps_cmpo0", PsCmpo1 => "ps_cmpo1",
    PsCmpu0 => "ps_cmpu0", PsCmpu1 => "ps_cmpu1", PsDiv => "ps_div", PsMadd => "ps_madd",
    PsMadds0 => "ps_madds0", PsMadds1 => "ps_madds1", PsMerge00 => "ps_merge00",
    PsMerge01 => "ps_merge01", PsMerge10 => "ps_merge10", PsMerge11 => "ps_merge11", PsMr => "ps_mr",
    PsMsub => "ps_msub", PsMul => "ps_mul", PsMuls0 => "ps_muls0", PsMuls1 => "ps_muls1",
    PsNabs => "ps_nabs", PsNeg => "ps_neg", PsNmadd => "ps_nmadd", PsNmsub => "ps_nmsub",
    PsRes => "ps_res", PsRsqrte => "ps_rsqrte", PsSel => "ps_sel", PsSub => "ps_sub",
    PsSum0 => "ps_sum0", PsSum1 => "ps_sum1",
    // System, cache and SPR access.
    Dcbf => "dcbf", Dcbi => "dcbi", Dcbst => "dcbst", Dcbt => "dcbt", Dcbtst => "dcbtst", Dcbz => "dcbz",
    DcbzL => "dcbz_l", Eciwx => "eciwx", Ecowx => "ecowx", Eieio => "eieio", Icbi => "icbi",
    Isync => "isync", Mfmsr => "mfmsr", Mfspr => "mfspr", Mfsr => "mfsr", Mfsrin => "mfsrin",
    Mftb => "mftb", Mtmsr => "mtmsr", Mtspr => "mtspr", Mtsr => "mtsr", Mtsrin => "mtsrin",
    Rfi => "rfi", Sc => "sc", Sync => "sync", Tlbie => "tlbie", Tlbsync => "tlbsync",
    Tw => "tw", Twi => "twi",
}

/// A raw instruction word with field accessors (PowerPC bit 0 is the MSB).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Ins(pub u32);

impl Ins {
    pub fn primary(self) -> u32 {
        self.0 >> 26
    }
    pub fn rd(self) -> u32 {
        (self.0 >> 21) & 31
    }
    pub fn rs(self) -> u32 {
        self.rd()
    }
    pub fn ra(self) -> u32 {
        (self.0 >> 16) & 31
    }
    pub fn rb(self) -> u32 {
        (self.0 >> 11) & 31
    }
    pub fn frc(self) -> u32 {
        (self.0 >> 6) & 31
    }
    pub fn simm(self) -> i32 {
        self.0 as u16 as i16 as i32
    }
    pub fn uimm(self) -> u32 {
        self.0 & 0xFFFF
    }
    pub fn rc(self) -> bool {
        self.0 & 1 != 0
    }
    pub fn oe(self) -> bool {
        self.0 & 0x400 != 0
    }
    pub fn lk(self) -> bool {
        self.0 & 1 != 0
    }
    pub fn aa(self) -> bool {
        self.0 & 2 != 0
    }
    pub fn bo(self) -> u32 {
        self.rd()
    }
    pub fn bi(self) -> u32 {
        self.ra()
    }
    /// Sign-extended 26-bit branch displacement.
    pub fn li(self) -> i32 {
        ((self.0 & 0x03FF_FFFC) << 6) as i32 >> 6
    }
    /// Sign-extended 16-bit conditional branch displacement.
    pub fn bd(self) -> i32 {
        (self.0 & 0xFFFC) as u16 as i16 as i32
    }
    pub fn sh(self) -> u32 {
        self.rb()
    }
    pub fn mb(self) -> u32 {
        self.frc()
    }
    pub fn me(self) -> u32 {
        (self.0 >> 1) & 31
    }
    pub fn crfd(self) -> u32 {
        (self.0 >> 23) & 7
    }
    pub fn crfs(self) -> u32 {
        (self.0 >> 18) & 7
    }
    pub fn crm(self) -> u32 {
        (self.0 >> 12) & 0xFF
    }
    pub fn fm(self) -> u32 {
        (self.0 >> 17) & 0xFF
    }
    pub fn spr(self) -> u32 {
        ((self.0 >> 16) & 31) | (((self.0 >> 11) & 31) << 5)
    }
    pub fn sr(self) -> u32 {
        (self.0 >> 16) & 15
    }
    pub fn to(self) -> u32 {
        self.rd()
    }
    pub fn mtfsfi_imm(self) -> u32 {
        (self.0 >> 12) & 15
    }
    /// psq_l/psq_st: sign-extended 12-bit displacement, W bit and GQR index.
    pub fn ps_d(self) -> i32 {
        ((self.0 & 0xFFF) << 20) as i32 >> 20
    }
    pub fn ps_w(self) -> bool {
        self.0 & 0x8000 != 0
    }
    pub fn ps_i(self) -> u32 {
        (self.0 >> 12) & 7
    }
    /// psq_lx/psq_stx: W bit and GQR index.
    pub fn psx_w(self) -> bool {
        self.0 & 0x400 != 0
    }
    pub fn psx_i(self) -> u32 {
        (self.0 >> 7) & 7
    }
    fn xo10(self) -> u32 {
        (self.0 >> 1) & 0x3FF
    }
    fn xo9(self) -> u32 {
        (self.0 >> 1) & 0x1FF
    }
    fn xo5(self) -> u32 {
        (self.0 >> 1) & 0x1F
    }

    pub fn opcode(self) -> Opcode {
        decode(self)
    }
}

pub fn decode(ins: Ins) -> Opcode {
    use Opcode::*;
    match ins.primary() {
        3 => Twi,
        4 => decode_paired(ins),
        7 => Mulli,
        8 => Subfic,
        10 => Cmpli,
        11 => Cmpi,
        12 => Addic,
        13 => AddicDot,
        14 => Addi,
        15 => Addis,
        16 => Bc,
        17 if ins.0 & 2 != 0 => Sc,
        18 => B,
        19 => match ins.xo10() {
            0 => Mcrf,
            16 => Bclr,
            33 => Crnor,
            50 => Rfi,
            129 => Crandc,
            150 => Isync,
            193 => Crxor,
            225 => Crnand,
            257 => Crand,
            289 => Creqv,
            417 => Crorc,
            449 => Cror,
            528 => Bcctr,
            _ => Illegal,
        },
        20 => Rlwimi,
        21 => Rlwinm,
        23 => Rlwnm,
        24 => Ori,
        25 => Oris,
        26 => Xori,
        27 => Xoris,
        28 => AndiDot,
        29 => AndisDot,
        31 => decode_31(ins),
        32 => Lwz,
        33 => Lwzu,
        34 => Lbz,
        35 => Lbzu,
        36 => Stw,
        37 => Stwu,
        38 => Stb,
        39 => Stbu,
        40 => Lhz,
        41 => Lhzu,
        42 => Lha,
        43 => Lhau,
        44 => Sth,
        45 => Sthu,
        46 => Lmw,
        47 => Stmw,
        48 => Lfs,
        49 => Lfsu,
        50 => Lfd,
        51 => Lfdu,
        52 => Stfs,
        53 => Stfsu,
        54 => Stfd,
        55 => Stfdu,
        56 => PsqL,
        57 => PsqLu,
        59 => match ins.xo5() {
            18 => Fdivs,
            20 => Fsubs,
            21 => Fadds,
            24 => Fres,
            25 => Fmuls,
            28 => Fmsubs,
            29 => Fmadds,
            30 => Fnmsubs,
            31 => Fnmadds,
            _ => Illegal,
        },
        60 => PsqSt,
        61 => PsqStu,
        63 => decode_63(ins),
        _ => Illegal,
    }
}

fn decode_paired(ins: Ins) -> Opcode {
    use Opcode::*;
    let by_xo10 = match ins.xo10() {
        0 => PsCmpu0,
        32 => PsCmpo0,
        40 => PsNeg,
        64 => PsCmpu1,
        72 => PsMr,
        96 => PsCmpo1,
        136 => PsNabs,
        264 => PsAbs,
        528 => PsMerge00,
        560 => PsMerge01,
        592 => PsMerge10,
        624 => PsMerge11,
        1014 => DcbzL,
        _ => Illegal,
    };
    if by_xo10 != Illegal {
        return by_xo10;
    }
    match (ins.0 >> 1) & 0x3F {
        6 => return PsqLx,
        7 => return PsqStx,
        38 => return PsqLux,
        39 => return PsqStux,
        _ => {}
    }
    match ins.xo5() {
        10 => PsSum0,
        11 => PsSum1,
        12 => PsMuls0,
        13 => PsMuls1,
        14 => PsMadds0,
        15 => PsMadds1,
        18 => PsDiv,
        20 => PsSub,
        21 => PsAdd,
        23 => PsSel,
        24 => PsRes,
        25 => PsMul,
        26 => PsRsqrte,
        28 => PsMsub,
        29 => PsMadd,
        30 => PsNmsub,
        31 => PsNmadd,
        _ => Illegal,
    }
}

fn decode_31(ins: Ins) -> Opcode {
    use Opcode::*;
    let by_xo10 = match ins.xo10() {
        0 => Cmp,
        4 => Tw,
        // mulhw/mulhwu are XO-form but have no OE variant, so OE=1 must stay illegal.
        11 => Mulhwu,
        19 => Mfcr,
        20 => Lwarx,
        23 => Lwzx,
        24 => Slw,
        26 => Cntlzw,
        28 => And,
        32 => Cmpl,
        54 => Dcbst,
        55 => Lwzux,
        60 => Andc,
        75 => Mulhw,
        83 => Mfmsr,
        86 => Dcbf,
        87 => Lbzx,
        119 => Lbzux,
        124 => Nor,
        144 => Mtcrf,
        146 => Mtmsr,
        150 => StwcxDot,
        151 => Stwx,
        183 => Stwux,
        210 => Mtsr,
        215 => Stbx,
        242 => Mtsrin,
        246 => Dcbtst,
        247 => Stbux,
        278 => Dcbt,
        279 => Lhzx,
        284 => Eqv,
        306 => Tlbie,
        310 => Eciwx,
        311 => Lhzux,
        316 => Xor,
        339 => Mfspr,
        343 => Lhax,
        371 => Mftb,
        375 => Lhaux,
        407 => Sthx,
        412 => Orc,
        438 => Ecowx,
        439 => Sthux,
        444 => Or,
        467 => Mtspr,
        470 => Dcbi,
        476 => Nand,
        512 => Mcrxr,
        533 => Lswx,
        534 => Lwbrx,
        535 => Lfsx,
        536 => Srw,
        566 => Tlbsync,
        567 => Lfsux,
        595 => Mfsr,
        597 => Lswi,
        598 => Sync,
        599 => Lfdx,
        631 => Lfdux,
        659 => Mfsrin,
        661 => Stswx,
        662 => Stwbrx,
        663 => Stfsx,
        695 => Stfsux,
        725 => Stswi,
        727 => Stfdx,
        759 => Stfdux,
        790 => Lhbrx,
        792 => Sraw,
        824 => Srawi,
        854 => Eieio,
        918 => Sthbrx,
        922 => Extsh,
        954 => Extsb,
        982 => Icbi,
        983 => Stfiwx,
        1014 => Dcbz,
        _ => Illegal,
    };
    if by_xo10 != Illegal {
        return by_xo10;
    }
    // XO-form arithmetic: the OE bit sits above a 9-bit extended opcode.
    match ins.xo9() {
        8 => Subfc,
        10 => Addc,
        40 => Subf,
        104 => Neg,
        136 => Subfe,
        138 => Adde,
        200 => Subfze,
        202 => Addze,
        232 => Subfme,
        234 => Addme,
        235 => Mullw,
        266 => Add,
        459 => Divwu,
        491 => Divw,
        _ => Illegal,
    }
}

fn decode_63(ins: Ins) -> Opcode {
    use Opcode::*;
    // A-form instructions all have extended opcodes >= 16 in the low five bits.
    if ins.xo5() >= 16 {
        return match ins.xo5() {
            18 => Fdiv,
            20 => Fsub,
            21 => Fadd,
            23 => Fsel,
            25 => Fmul,
            26 => Frsqrte,
            28 => Fmsub,
            29 => Fmadd,
            30 => Fnmsub,
            31 => Fnmadd,
            _ => Illegal,
        };
    }
    match ins.xo10() {
        0 => Fcmpu,
        12 => Frsp,
        14 => Fctiw,
        15 => Fctiwz,
        32 => Fcmpo,
        38 => Mtfsb1,
        40 => Fneg,
        64 => Mcrfs,
        70 => Mtfsb0,
        72 => Fmr,
        134 => Mtfsfi,
        136 => Fnabs,
        264 => Fabs,
        583 => Mffs,
        711 => Mtfsf,
        _ => Illegal,
    }
}

impl Opcode {
    /// True for instructions whose OE bit selects the overflow-recording form.
    pub fn has_oe(self) -> bool {
        use Opcode::*;
        matches!(
            self,
            Add | Addc | Adde | Addme | Addze | Divw | Divwu | Mullw | Neg | Subf | Subfc | Subfe | Subfme | Subfze
        )
    }

    /// True for instructions where bit 31 is a record (Rc) bit rather than LK or reserved.
    pub fn has_rc(self) -> bool {
        use Opcode::*;
        matches!(
            self,
            Add | Addc
                | Adde
                | Addme
                | Addze
                | Divw
                | Divwu
                | Mulhw
                | Mulhwu
                | Mullw
                | Neg
                | Subf
                | Subfc
                | Subfe
                | Subfme
                | Subfze
                | And
                | Andc
                | Cntlzw
                | Eqv
                | Extsb
                | Extsh
                | Nand
                | Nor
                | Or
                | Orc
                | Xor
                | Rlwimi
                | Rlwinm
                | Rlwnm
                | Slw
                | Sraw
                | Srawi
                | Srw
                | Fabs
                | Fadd
                | Fadds
                | Fctiw
                | Fctiwz
                | Fdiv
                | Fdivs
                | Fmadd
                | Fmadds
                | Fmr
                | Fmsub
                | Fmsubs
                | Fmul
                | Fmuls
                | Fnabs
                | Fneg
                | Fnmadd
                | Fnmadds
                | Fnmsub
                | Fnmsubs
                | Fres
                | Frsp
                | Frsqrte
                | Fsel
                | Fsub
                | Fsubs
                | Mffs
                | Mtfsb0
                | Mtfsb1
                | Mtfsf
                | Mtfsfi
                | PsAbs
                | PsAdd
                | PsDiv
                | PsMadd
                | PsMadds0
                | PsMadds1
                | PsMerge00
                | PsMerge01
                | PsMerge10
                | PsMerge11
                | PsMr
                | PsMsub
                | PsMul
                | PsMuls0
                | PsMuls1
                | PsNabs
                | PsNeg
                | PsNmadd
                | PsNmsub
                | PsRes
                | PsRsqrte
                | PsSel
                | PsSub
                | PsSum0
                | PsSum1
        )
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use Opcode::*;

    fn op(word: u32) -> Opcode {
        Ins(word).opcode()
    }

    #[test]
    fn decodes_integer_and_branch_instructions() {
        assert_eq!(op(0x38630008), Addi); // addi r3, r3, 8
        assert_eq!(op(0x7C632214), Add); // add r3, r3, r4
        assert_eq!(op(0x7C632614), Add); // addo r3, r3, r4
        assert_eq!(op(0x7C632096), Mulhw); // mulhw r3, r3, r4
        assert_eq!(op(0x7C632016), Mulhwu); // mulhwu r3, r3, r4
        assert_eq!(op(0x7C632496), Illegal); // mulhw with OE=1 is not a valid encoding
        assert_eq!(op(0x7C632416), Illegal); // mulhwu with OE=1
        assert_eq!(op(0x7C0802A6), Mfspr); // mflr r0
        assert_eq!(op(0x4E800020), Bclr); // blr
        assert_eq!(op(0x4E800420), Bcctr); // bctr
        assert_eq!(op(0x48000001), B); // bl
        assert_eq!(op(0x9421FFF0), Stwu); // stwu r1, -16(r1)
        assert_eq!(op(0x5463103A), Rlwinm); // slwi r3, r3, 2
        assert_eq!(op(0x7C0004AC), Sync);
        assert_eq!(op(0x4C00012C), Isync);
        assert_eq!(op(0x7C001FEC), Dcbz);
        assert_eq!(op(0x44000002), Sc);
        assert_eq!(op(0x4C000064), Rfi);
        assert_eq!(op(0x00000000), Illegal);
    }

    #[test]
    fn decodes_paired_singles_and_quantized_memory_ops() {
        assert_eq!(op(0xE0230000), PsqL); // psq_l f1, 0(r3), 0, qr0
        assert_eq!(op(0xF0230000), PsqSt);
        assert_eq!(op(0x1000002A), PsAdd);
        assert_eq!(op(0x10000032), PsMul);
        assert_eq!(op(0x1000003A), PsMadd);
        assert_eq!(op(0x10000420), PsMerge00);
        assert_eq!(op(0x100004E0), PsMerge11);
        assert_eq!(op(0x10000090), PsMr);
        assert_eq!(op(0x1000000C), PsqLx);
        assert_eq!(op(0x1000000E), PsqStx);
        assert_eq!(op(0x10000014), PsSum0);
        assert_eq!(op(0x10000040), PsCmpo0);
        assert_eq!(op(0x100007EC), DcbzL);
        // psq_l f1, -8(r3), w=1, qr5
        let ins = Ins(0xE023DFF8);
        assert_eq!(ins.opcode(), PsqL);
        assert_eq!((ins.ps_d(), ins.ps_w(), ins.ps_i()), (-8, true, 5));
    }

    #[test]
    fn decodes_floating_point_instructions() {
        assert_eq!(op(0xFC20101E), Fctiwz);
        assert_eq!(op(0xFC200834), Frsqrte);
        assert_eq!(op(0xEC200830), Fres);
        assert_eq!(op(0xFC2208EE), Fsel);
        assert_eq!(op(0xFC00048E), Mffs);
        assert_eq!(op(0xFDFE058E), Mtfsf);
        assert_eq!(op(0xFC010000), Fcmpu);
        assert_eq!(op(0xFC200890), Fmr);
        assert_eq!(op(0xEC21102A), Fadds);
        assert_eq!(op(0xFC20082C), Illegal); // fsqrt is not implemented on Broadway
    }

    #[test]
    fn extracts_fields() {
        let ins = Ins(0x4BFFFFF8); // b -8
        assert_eq!(ins.li(), -8);
        let bc = Ins(0x4182FFF0); // beq -16
        assert_eq!((bc.bo(), bc.bi(), bc.bd()), (12, 2, -16));
        let mtspr = Ins(0x7C70E3A6); // mtspr GQR0 (912), r3
        assert_eq!(mtspr.opcode(), Mtspr);
        assert_eq!(mtspr.spr(), 912);
    }

    #[test]
    fn mnemonics_are_unique() {
        let mut names: Vec<_> = Opcode::ALL.iter().map(|o| o.mnemonic()).collect();
        names.sort_unstable();
        let before = names.len();
        names.dedup();
        assert_eq!(before, names.len());
    }
}

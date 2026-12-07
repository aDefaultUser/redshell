//! Compact textual disassembly used for generated-code comments and diagnostics.

use crate::decode::{Ins, Opcode};

/// Formats one instruction located at `addr`, e.g. `stwu r1, -16(r1)`.
pub fn disasm(ins: Ins, addr: u32) -> String {
    use Opcode::*;
    let op = ins.opcode();
    if op == Illegal {
        return format!(".word 0x{:08X}", ins.0);
    }
    let mut name = op.mnemonic().to_string();
    if op.has_oe() && ins.oe() {
        name.push('o');
    }
    if op.has_rc() && ins.rc() {
        name.push('.');
    }
    let (d, a, b, c) = (ins.rd(), ins.ra(), ins.rb(), ins.frc());
    let mem = |disp: i32| format!("{disp}(r{a})");
    let operands = match op {
        Addi | Addic | AddicDot | Mulli | Subfic => format!("r{d}, r{a}, {}", ins.simm()),
        Addis => format!("r{d}, r{a}, 0x{:X}", ins.uimm()),
        Ori | Oris | Xori | Xoris | AndiDot | AndisDot => format!("r{a}, r{d}, 0x{:X}", ins.uimm()),
        Add | Addc | Adde | Divw | Divwu | Mulhw | Mulhwu | Mullw | Subf | Subfc | Subfe => {
            format!("r{d}, r{a}, r{b}")
        }
        And | Andc | Eqv | Nand | Nor | Or | Orc | Xor | Slw | Sraw | Srw => format!("r{a}, r{d}, r{b}"),
        Neg | Addme | Addze | Subfme | Subfze => format!("r{d}, r{a}"),
        Extsb | Extsh | Cntlzw => format!("r{a}, r{d}"),
        Srawi => format!("r{a}, r{d}, {b}"),
        Rlwinm | Rlwimi => format!("r{a}, r{d}, {}, {}, {}", ins.sh(), ins.mb(), ins.me()),
        Rlwnm => format!("r{a}, r{d}, r{b}, {}, {}", ins.mb(), ins.me()),
        Cmp | Cmpl => format!("cr{}, r{a}, r{b}", ins.crfd()),
        Cmpi => format!("cr{}, r{a}, {}", ins.crfd(), ins.simm()),
        Cmpli => format!("cr{}, r{a}, 0x{:X}", ins.crfd(), ins.uimm()),
        Lbz | Lbzu | Lha | Lhau | Lhz | Lhzu | Lwz | Lwzu | Stb | Stbu | Sth | Sthu | Stw | Stwu | Lmw | Stmw => {
            format!("r{d}, {}", mem(ins.simm()))
        }
        Lfs | Lfsu | Lfd | Lfdu | Stfs | Stfsu | Stfd | Stfdu => format!("f{d}, {}", mem(ins.simm())),
        Lbzx | Lbzux | Lhax | Lhaux | Lhzx | Lhzux | Lwzx | Lwzux | Lhbrx | Lwbrx | Lwarx | Lswx | Stbx | Stbux
        | Sthx | Sthux | Stwx | Stwux | Sthbrx | Stwbrx | StwcxDot | Stswx | Eciwx | Ecowx => {
            format!("r{d}, r{a}, r{b}")
        }
        Lfsx | Lfsux | Lfdx | Lfdux | Stfsx | Stfsux | Stfdx | Stfdux | Stfiwx => format!("f{d}, r{a}, r{b}"),
        Lswi | Stswi => format!("r{d}, r{a}, {b}"),
        PsqL | PsqLu | PsqSt | PsqStu => {
            format!("f{d}, {}({}), {}, qr{}", ins.ps_d(), format_args!("r{a}"), ins.ps_w() as u8, ins.ps_i())
        }
        PsqLx | PsqLux | PsqStx | PsqStux => {
            format!("f{d}, r{a}, r{b}, {}, qr{}", ins.psx_w() as u8, ins.psx_i())
        }
        Fadd | Fadds | Fsub | Fsubs | Fdiv | Fdivs | PsAdd | PsSub | PsDiv | PsMerge00 | PsMerge01 | PsMerge10
        | PsMerge11 => format!("f{d}, f{a}, f{b}"),
        Fmul | Fmuls | PsMul | PsMuls0 | PsMuls1 => format!("f{d}, f{a}, f{c}"),
        Fmadd | Fmadds | Fmsub | Fmsubs | Fnmadd | Fnmadds | Fnmsub | Fnmsubs | Fsel | PsMadd | PsMsub | PsNmadd
        | PsNmsub | PsSel | PsSum0 | PsSum1 | PsMadds0 | PsMadds1 => {
            format!("f{d}, f{a}, f{c}, f{b}")
        }
        Fres | Frsqrte | Frsp | Fctiw | Fctiwz | Fmr | Fneg | Fabs | Fnabs | PsRes | PsRsqrte | PsMr | PsNeg
        | PsAbs | PsNabs => format!("f{d}, f{b}"),
        Fcmpu | Fcmpo | PsCmpu0 | PsCmpu1 | PsCmpo0 | PsCmpo1 => format!("cr{}, f{a}, f{b}", ins.crfd()),
        Mffs => format!("f{d}"),
        Mtfsf => format!("0x{:02X}, f{b}", ins.fm()),
        Mtfsfi => format!("cr{}, {}", ins.crfd(), ins.mtfsfi_imm()),
        Mtfsb0 | Mtfsb1 => format!("{d}"),
        Mcrfs | Mcrf => format!("cr{}, cr{}", ins.crfd(), ins.crfs()),
        B => {
            if ins.lk() {
                name.push('l');
            }
            if ins.aa() {
                name.push('a');
            }
            format!("0x{:08X}", branch_target(ins, addr))
        }
        Bc => {
            if ins.lk() {
                name.push('l');
            }
            if ins.aa() {
                name.push('a');
            }
            format!("{}, {}, 0x{:08X}", ins.bo(), ins.bi(), branch_target(ins, addr))
        }
        Bclr | Bcctr => {
            if ins.lk() {
                name.push('l');
            }
            format!("{}, {}", ins.bo(), ins.bi())
        }
        Crand | Crandc | Creqv | Crnand | Crnor | Cror | Crorc | Crxor => format!("{d}, {a}, {b}"),
        Mcrxr => format!("cr{}", ins.crfd()),
        Mfcr | Mfmsr => format!("r{d}"),
        Mtmsr => format!("r{d}"),
        Mtcrf => format!("0x{:02X}, r{d}", ins.crm()),
        Mfspr | Mftb => format!("r{d}, {}", ins.spr()),
        Mtspr => format!("{}, r{d}", ins.spr()),
        Mfsr => format!("r{d}, {}", ins.sr()),
        Mtsr => format!("{}, r{d}", ins.sr()),
        Mfsrin | Mtsrin => format!("r{d}, r{b}"),
        Dcbf | Dcbi | Dcbst | Dcbt | Dcbtst | Dcbz | DcbzL | Icbi => format!("r{a}, r{b}"),
        Tlbie => format!("r{b}"),
        Tw => format!("{}, r{a}, r{b}", ins.to()),
        Twi => format!("{}, r{a}, {}", ins.to(), ins.simm()),
        Sc | Rfi | Sync | Isync | Eieio | Tlbsync | Illegal => String::new(),
    };
    if operands.is_empty() {
        name
    } else {
        format!("{name} {operands}")
    }
}

/// Target of a `b`/`bc` instruction located at `addr`.
pub fn branch_target(ins: Ins, addr: u32) -> u32 {
    let disp = if ins.primary() == 18 { ins.li() } else { ins.bd() };
    if ins.aa() {
        disp as u32
    } else {
        addr.wrapping_add(disp as u32)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn formats_common_instructions() {
        assert_eq!(disasm(Ins(0x9421FFF0), 0), "stwu r1, -16(r1)");
        assert_eq!(disasm(Ins(0x48000011), 0x80004000), "bl 0x80004010");
        assert_eq!(disasm(Ins(0x4182FFF0), 0x80004000), "bc 12, 2, 0x80003FF0");
        assert_eq!(disasm(Ins(0x7C632615), 0), "addo. r3, r3, r4");
        assert_eq!(disasm(Ins(0xE023DFF8), 0), "psq_l f1, -8(r3), 1, qr5");
        assert_eq!(disasm(Ins(0x00000000), 0), ".word 0x00000000");
    }
}

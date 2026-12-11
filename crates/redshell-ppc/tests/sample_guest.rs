//! Lifts a small hand-assembled guest program and checks the output against the
//! fixture compiled and executed by the C++ runtime tests
//! (runtime/tests/fixtures/sample_guest). Regenerate with `REDSHELL_BLESS=1 cargo test`.

use redshell_ppc::analysis::analyze;
use redshell_ppc::codegen::{generate, CodegenOptions};
use redshell_ppc::program::{FunctionSymbol, Program};
use redshell_ppc::{Section, SectionKind};
use std::path::PathBuf;

const TEXT: u32 = 0x8000_3000;
const DATA: u32 = 0x8000_4000;

fn spr(n: u32) -> u32 {
    ((n & 31) << 16) | ((n >> 5) << 11)
}
fn d_form(op: u32, d: u32, a: u32, imm: i32) -> u32 {
    (op << 26) | (d << 21) | (a << 16) | (imm as u32 & 0xFFFF)
}
fn x_form(d: u32, a: u32, b: u32, xo: u32) -> u32 {
    (31 << 26) | (d << 21) | (a << 16) | (b << 11) | (xo << 1)
}
fn li(d: u32, v: i32) -> u32 {
    d_form(14, d, 0, v)
}
fn lis(d: u32, v: i32) -> u32 {
    d_form(15, d, 0, v)
}
fn ori(a: u32, s: u32, v: i32) -> u32 {
    d_form(24, s, a, v)
}
fn addi(d: u32, a: u32, v: i32) -> u32 {
    d_form(14, d, a, v)
}
fn lwz(d: u32, disp: i32, a: u32) -> u32 {
    d_form(32, d, a, disp)
}
fn stw(s: u32, disp: i32, a: u32) -> u32 {
    d_form(36, s, a, disp)
}
fn stwu(s: u32, disp: i32, a: u32) -> u32 {
    d_form(37, s, a, disp)
}
fn cmpwi(a: u32, v: i32) -> u32 {
    d_form(11, 0, a, v)
}
fn cmplwi(a: u32, v: i32) -> u32 {
    d_form(10, 0, a, v)
}
fn add(d: u32, a: u32, b: u32) -> u32 {
    x_form(d, a, b, 266)
}
fn addc(d: u32, a: u32, b: u32) -> u32 {
    x_form(d, a, b, 10)
}
fn adde(d: u32, a: u32, b: u32) -> u32 {
    x_form(d, a, b, 138)
}
fn mr(a: u32, s: u32) -> u32 {
    x_form(s, a, s, 444)
}
fn lwzx(d: u32, a: u32, b: u32) -> u32 {
    x_form(d, a, b, 23)
}
fn stfiwx(s: u32, a: u32, b: u32) -> u32 {
    x_form(s, a, b, 983)
}
fn mtspr(n: u32, s: u32) -> u32 {
    (31 << 26) | (s << 21) | spr(n) | (467 << 1)
}
fn mfspr(d: u32, n: u32) -> u32 {
    (31 << 26) | (d << 21) | spr(n) | (339 << 1)
}
fn slwi(a: u32, s: u32, n: u32) -> u32 {
    (21 << 26) | (s << 21) | (a << 16) | (n << 11) | (31 - n) << 1
}
fn bc(bo: u32, bi: u32, disp: i32) -> u32 {
    (16 << 26) | (bo << 21) | (bi << 16) | (disp as u32 & 0xFFFC)
}
fn b(disp: i32) -> u32 {
    (18 << 26) | (disp as u32 & 0x03FF_FFFC)
}
fn bl(disp: i32) -> u32 {
    b(disp) | 1
}
fn psq_l(d: u32, disp: i32, a: u32, w: u32, i: u32) -> u32 {
    (56 << 26) | (d << 21) | (a << 16) | (w << 15) | (i << 12) | (disp as u32 & 0xFFF)
}
fn psq_st(s: u32, disp: i32, a: u32, w: u32, i: u32) -> u32 {
    psq_l(s, disp, a, w, i) & !(63 << 26) | (60 << 26)
}
fn ps_muls0(d: u32, a: u32, c: u32) -> u32 {
    (4 << 26) | (d << 21) | (a << 16) | (c << 6) | (12 << 1)
}
fn fctiwz(d: u32, rb: u32) -> u32 {
    (63 << 26) | (d << 21) | (rb << 11) | (15 << 1)
}
const BLR: u32 = 0x4E80_0020;
const BCTR: u32 = 0x4E80_0420;
const BCTRL: u32 = 0x4E80_0421;
const NOP: u32 = 0x6000_0000;

/// (address, name, instructions)
fn sample_functions() -> Vec<(u32, &'static str, Vec<u32>)> {
    vec![
        (
            0x8000_3000,
            "sum_words",
            vec![
                li(5, 0),
                cmpwi(4, 0),
                bc(12, 2, 0x18),
                mtspr(9, 4),
                lwz(6, 0, 3),
                add(5, 5, 6),
                addi(3, 3, 4),
                bc(16, 0, -0xC),
                mr(3, 5),
                BLR,
            ],
        ),
        (
            0x8000_3040,
            "fib",
            vec![
                stwu(1, -16, 1),
                mfspr(0, 8),
                stw(0, 20, 1),
                stw(31, 12, 1),
                stw(30, 8, 1),
                mr(31, 3),
                cmpwi(3, 2),
                bc(12, 0, 0x24),
                addi(3, 31, -1),
                bl(-0x24),
                mr(30, 3),
                addi(3, 31, -2),
                bl(-0x30),
                add(3, 30, 3),
                b(8),
                NOP,
                lwz(0, 20, 1),
                lwz(31, 12, 1),
                lwz(30, 8, 1),
                mtspr(8, 0),
                addi(1, 1, 16),
                BLR,
            ],
        ),
        (0x8000_30A0, "scale_pairs", vec![psq_l(2, 0, 3, 0, 2), ps_muls0(2, 2, 1), psq_st(2, 0, 4, 0, 0), BLR]),
        (
            0x8000_30C0,
            "select",
            vec![
                cmplwi(3, 2),
                bc(12, 1, 0x34),
                lis(4, 0x8000),
                slwi(0, 3, 2),
                addi(4, 4, 0x4000),
                lwzx(0, 4, 0),
                mtspr(9, 0),
                BCTR,
                li(3, 100),
                BLR,
                li(3, 200),
                BLR,
                li(3, 300),
                BLR,
                li(3, -1),
                BLR,
            ],
        ),
        (
            0x8000_3100,
            "call_through",
            vec![
                stwu(1, -16, 1),
                mfspr(0, 8),
                stw(0, 20, 1),
                mtspr(9, 3),
                mr(3, 4),
                BCTRL,
                lwz(0, 20, 1),
                mtspr(8, 0),
                addi(1, 1, 16),
                BLR,
            ],
        ),
        (0x8000_3140, "truncate", vec![fctiwz(2, 1), addi(5, 1, -8), stfiwx(2, 0, 5), lwz(3, -8, 1), BLR]),
        (0x8000_3160, "add64", vec![addc(4, 4, 6), adde(3, 3, 5), BLR]),
        // Calls a hook that leaves with a plain `b` past the call site, as Kamek hooks do.
        (
            0x8000_3180,
            "hook_caller",
            vec![
                stwu(1, -16, 1),
                mfspr(0, 8),
                stw(0, 20, 1),
                bl(0x34),
                li(3, 1), // skipped by the hook
                mfspr(5, 8),
                lwz(0, 20, 1),
                mtspr(8, 0),
                addi(1, 1, 16),
                BLR,
            ],
        ),
        (0x8000_31C0, "hook", vec![li(4, 7), b(-0x30)]),
        // Calls a hook through CTR (as WWFC's BRANCH_CTR_LINK patches do) that resumes it
        // through CTR two instructions past the call site, leaving LR alone.
        (
            0x8000_31E0,
            "ctr_hook_caller",
            vec![
                stwu(1, -16, 1),
                mfspr(0, 8),
                stw(0, 20, 1),
                lis(12, 0x8000),
                ori(12, 12, 0x3220),
                mtspr(9, 12),
                BCTRL,
                li(3, 1), // skipped by the hook
                li(3, 2), // skipped by the hook
                mfspr(5, 8),
                mfspr(6, 9),
                lwz(0, 20, 1),
                mtspr(8, 0),
                addi(1, 1, 16),
                BLR,
            ],
        ),
        (0x8000_3220, "ctr_hook", vec![li(4, 9), mfspr(12, 8), addi(12, 12, 8), mtspr(9, 12), BCTR]),
    ]
}

fn sample_program() -> Program {
    let mut text = Vec::new();
    for (address, _, code) in sample_functions() {
        text.resize((address - TEXT) as usize, 0);
        text.extend(code.iter().flat_map(|w| w.to_be_bytes()));
    }
    let data: Vec<u8> = [0x8000_30E0u32, 0x8000_30E8, 0x8000_30F0].iter().flat_map(|w| w.to_be_bytes()).collect();
    let mut program = Program::from_sections(
        vec![
            Section {
                name: "text".into(),
                kind: SectionKind::Code,
                address: TEXT,
                size: text.len() as u32,
                data: text,
            },
            Section { name: "data".into(), kind: SectionKind::Data, address: DATA, size: data.len() as u32, data },
        ],
        TEXT,
    );
    for (address, name, code) in sample_functions() {
        // The hook's branch-back is recognized only inside a sized caller.
        let size = (name == "hook_caller").then_some(code.len() as u32 * 4);
        program.functions.insert(address, FunctionSymbol { name: name.into(), size });
    }
    program
}

#[test]
fn sample_guest_lifts_to_the_checked_in_fixture() {
    let program = sample_program();
    let analysis = analyze(&program);
    assert!(analysis.unsupported.is_empty());
    assert!(analysis.bad_targets.is_empty());
    let starts: Vec<u32> = analysis.functions.iter().map(|f| f.start).collect();
    // The hook's resume address becomes an entry point of its own.
    let mut expected: Vec<u32> = sample_functions().iter().map(|f| f.0).collect();
    expected.push(0x8000_3194);
    expected.sort();
    assert_eq!(starts, expected);
    assert_eq!(analysis.branch_returns.get(&0x8000_31C4), Some(&0x8000_3194));
    assert_eq!(analysis.ctr_calls.get(&0x8000_31F8), Some(&0x8000_3220));
    assert_eq!(analysis.ctr_return_sites.get(&0x8000_3230).map(|d| d.iter().copied().collect()), Some(vec![8]));
    assert_eq!(analysis.jump_tables[&0x8000_30DC].targets, vec![0x8000_30E0, 0x8000_30E8, 0x8000_30F0]);
    // The dead `nop` inside fib is not lifted.
    assert!(!analysis.functions[1].instructions.contains(&0x8000_307C));

    let files = generate(&program, &analysis, &CodegenOptions::default()).unwrap();
    let dir = PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../../runtime/tests/fixtures/sample_guest");
    let bless = std::env::var_os("REDSHELL_BLESS").is_some();
    if bless {
        std::fs::create_dir_all(&dir).unwrap();
    }
    for file in files.iter().filter(|f| f.name != "CMakeLists.txt") {
        let path = dir.join(&file.name);
        if bless {
            std::fs::write(&path, &file.contents).unwrap();
        } else {
            let golden = std::fs::read_to_string(&path).unwrap_or_default();
            assert_eq!(golden, file.contents, "{} is stale; rerun with REDSHELL_BLESS=1", path.display());
        }
    }
}

//! Function discovery and control-flow recovery.
//!
//! A function is the code reachable from an entry point without leaving
//! `[start, bound)`, where `bound` is the next known entry (or symbol size).
//! Any branch that leaves the range turns its target into a new entry point
//! and is emitted as a tail call, so splitting a function is always safe; the
//! heuristics below only exist to keep functions large and readable.

use crate::decode::{Ins, Opcode};
use crate::disasm::branch_target;
use crate::program::Program;
use crate::Section;
use std::collections::{BTreeMap, BTreeSet};

#[derive(Debug, Clone)]
pub struct Function {
    pub start: u32,
    /// Exclusive upper bound of the address range this function may use.
    pub bound: u32,
    pub name: Option<String>,
    /// Reachable instruction addresses in ascending order.
    pub instructions: Vec<u32>,
    /// Addresses targeted by branches inside this function.
    pub labels: BTreeSet<u32>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct JumpTable {
    pub table: u32,
    pub targets: Vec<u32>,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Unsupported {
    pub address: u32,
    pub word: u32,
}

#[derive(Debug, Clone, Default)]
pub struct Stats {
    pub code_words: usize,
    pub lifted_instructions: usize,
    pub zero_words: usize,
    /// Valid instructions never reached (dead code inside functions).
    pub unreached_instructions: usize,
    /// Non-zero words that do not decode and are never reached (data in text).
    pub unreached_invalid_words: usize,
    pub jump_tables: usize,
    /// `bctr` instructions without a recognized jump table (dispatched at run time).
    pub indirect_jumps: usize,
    pub iterations: usize,
    /// `[start, end)` runs of valid but unreached instructions.
    pub unreached_ranges: Vec<(u32, u32)>,
    pub opcode_counts: BTreeMap<Opcode, usize>,
}

#[derive(Debug, Clone, Default)]
pub struct Analysis {
    pub functions: Vec<Function>,
    /// Jump tables keyed by the address of the `bctr` that uses them.
    pub jump_tables: BTreeMap<u32, JumpTable>,
    /// Invalid or unimplemented instructions on reachable paths.
    pub unsupported: Vec<Unsupported>,
    /// Branches whose target is not in any code section: (branch address, target).
    pub bad_targets: Vec<(u32, u32)>,
    pub stats: Stats,
}

impl Analysis {
    pub fn function_starts(&self) -> BTreeSet<u32> {
        self.functions.iter().map(|f| f.start).collect()
    }
}

/// How control leaves an instruction.
pub(crate) enum Flow {
    /// Continues to the next instruction only.
    Next,
    /// Call (bl/bcl): returns to the next instruction.
    Call(u32),
    /// Conditional branch: either target or next instruction.
    Conditional(u32),
    /// Unconditional jump.
    Jump(u32),
    /// Indirect jump through a known jump table.
    Table,
    /// Return, indirect tail jump or rfi: no successor in this function.
    Exit,
    /// Conditional return or conditional indirect jump.
    ConditionalExit,
}

pub(crate) fn flow(ins: Ins, pc: u32, has_table: bool) -> Flow {
    let always = |bo: u32| bo & 0x14 == 0x14;
    // bcctr never decrements CTR (BO[2] is ignored), so only the condition bit matters.
    let bcctr_always = |bo: u32| bo & 0x10 != 0;
    match ins.opcode() {
        Opcode::B => {
            let target = branch_target(ins, pc);
            if ins.lk() {
                Flow::Call(target)
            } else {
                Flow::Jump(target)
            }
        }
        Opcode::Bc => {
            let target = branch_target(ins, pc);
            if ins.lk() {
                Flow::Call(target)
            } else if always(ins.bo()) {
                Flow::Jump(target)
            } else {
                Flow::Conditional(target)
            }
        }
        Opcode::Bclr | Opcode::Bcctr if ins.lk() => Flow::Next,
        Opcode::Bcctr if has_table && bcctr_always(ins.bo()) => Flow::Table,
        Opcode::Bcctr if bcctr_always(ins.bo()) => Flow::Exit,
        Opcode::Bclr if always(ins.bo()) => Flow::Exit,
        Opcode::Bclr | Opcode::Bcctr => Flow::ConditionalExit,
        Opcode::Rfi => Flow::Exit,
        _ => Flow::Next,
    }
}

struct Explored {
    instructions: Vec<u32>,
    labels: BTreeSet<u32>,
    external: Vec<u32>,
    unsupported: Vec<Unsupported>,
    bad_targets: Vec<(u32, u32)>,
}

pub fn analyze(program: &Program) -> Analysis {
    let jump_tables = find_jump_tables(program);
    // Words of recognized jump tables are case labels, not function entry points.
    // Unrecognized tables (including decomp `jumptable_*` objects) stay pointer
    // seeds, so their targets remain reachable through run-time dispatch.
    let table_words: BTreeSet<u32> =
        jump_tables.values().flat_map(|t| (0..t.targets.len() as u32).map(move |i| t.table + i * 4)).collect();

    // A start must hold a whole instruction word, not just trailing bytes of a section.
    let valid = |a: &u32| a.is_multiple_of(4) && program.code_section(*a).is_some_and(|s| s.word(*a).is_some());
    // Strong evidence: entry point, symbols, REL entry points and relocated code pointers.
    let mut starts: BTreeSet<u32> = std::iter::once(program.entry)
        .chain(program.functions.keys().copied())
        .chain(program.extra_entries.iter().copied())
        .chain(program.code_pointers.iter().filter(|(site, _)| !table_words.contains(site)).map(|&(_, t)| t))
        .filter(valid)
        .collect();
    // Weak evidence: unrelocated data words and lis/addi constants that look like code addresses.
    let candidates: BTreeSet<u32> = program
        .scanned_code_pointers
        .iter()
        .filter(|(site, _)| !table_words.contains(site))
        .map(|&(_, t)| t)
        .chain(code_constants(program))
        .filter(valid)
        .filter(|a| !starts.contains(a))
        .collect();
    let context: BTreeSet<u32> = starts.union(&candidates).copied().collect();
    let mut rejected = BTreeSet::new();
    for &candidate in &candidates {
        if plausible(program, &context, candidate, &jump_tables) {
            starts.insert(candidate);
        } else {
            rejected.insert(candidate);
        }
    }

    let mut iterations = 0;
    let explored = loop {
        iterations += 1;
        let explored = explore_all(program, &starts, &jump_tables);
        let mut new: BTreeSet<u32> =
            explored.values().flat_map(|e| e.external.iter().copied()).filter(|t| !starts.contains(t)).collect();
        if new.is_empty() {
            new = gap_entries(program, &starts, &explored, &jump_tables, &mut rejected);
        }
        if new.is_empty() {
            break explored;
        }
        starts.extend(new);
    };

    let mut analysis = Analysis { jump_tables, ..Analysis::default() };
    let mut covered = BTreeSet::new();
    for (start, e) in explored {
        for &pc in &e.instructions {
            covered.insert(pc);
            let op = Ins(program.word(pc).unwrap()).opcode();
            *analysis.stats.opcode_counts.entry(op).or_default() += 1;
        }
        analysis.unsupported.extend(e.unsupported);
        analysis.bad_targets.extend(e.bad_targets);
        analysis.stats.lifted_instructions += e.instructions.len();
        analysis.functions.push(Function {
            start,
            bound: bound_of(program, &starts, start),
            name: program.functions.get(&start).map(|s| s.name.clone()),
            instructions: e.instructions,
            labels: e.labels,
        });
    }
    for section in program.code_sections() {
        for (address, word) in section.words() {
            analysis.stats.code_words += 1;
            if covered.contains(&address) {
                continue;
            }
            if word == 0 {
                analysis.stats.zero_words += 1;
            } else if Ins(word).opcode() == Opcode::Illegal {
                analysis.stats.unreached_invalid_words += 1;
            } else {
                analysis.stats.unreached_instructions += 1;
                match analysis.stats.unreached_ranges.last_mut() {
                    Some((_, end)) if *end == address => *end += 4,
                    _ => analysis.stats.unreached_ranges.push((address, address + 4)),
                }
            }
        }
    }
    analysis.unsupported.sort_by_key(|u| u.address);
    analysis.unsupported.dedup();
    analysis.stats.jump_tables = analysis.jump_tables.len();
    analysis.stats.indirect_jumps = analysis
        .functions
        .iter()
        .flat_map(|f| f.instructions.iter())
        .filter(|&&pc| {
            let ins = Ins(program.word(pc).unwrap());
            ins.opcode() == Opcode::Bcctr && !ins.lk() && !analysis.jump_tables.contains_key(&pc)
        })
        .count();
    analysis.stats.iterations = iterations;
    analysis
}

fn bound_of(program: &Program, starts: &BTreeSet<u32>, start: u32) -> u32 {
    let section_end = program.code_section(start).map(Section::end).unwrap_or(start);
    let next = starts.range(start.saturating_add(1)..).next().copied().unwrap_or(u32::MAX);
    let sized = program
        .functions
        .get(&start)
        .and_then(|s| s.size)
        .filter(|&size| size >= 4)
        .map(|size| start.saturating_add(size))
        .unwrap_or(u32::MAX);
    // Whole instructions only: symbol sizes and section lengths need not be word multiples.
    // A start holding a full word always keeps that first instruction.
    let first = if program.code_section(start).is_some_and(|s| s.word(start).is_some()) {
        start.saturating_add(4)
    } else {
        start
    };
    (section_end.min(next).min(sized) & !3).max(first)
}

fn explore_all(
    program: &Program,
    starts: &BTreeSet<u32>,
    tables: &BTreeMap<u32, JumpTable>,
) -> BTreeMap<u32, Explored> {
    let list: Vec<u32> = starts.iter().copied().collect();
    let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(1).min(32);
    let chunk = list.len().div_ceil(threads).max(1);
    std::thread::scope(|scope| {
        let handles: Vec<_> = list
            .chunks(chunk)
            .map(|part| {
                scope.spawn(move || {
                    part.iter()
                        .map(|&s| (s, explore(program, s, bound_of(program, starts, s), tables)))
                        .collect::<Vec<_>>()
                })
            })
            .collect();
        handles.into_iter().flat_map(|h| h.join().expect("analysis thread panicked")).collect()
    })
}

fn explore(program: &Program, start: u32, bound: u32, tables: &BTreeMap<u32, JumpTable>) -> Explored {
    let section = program.code_section(start).expect("function start is in a code section");
    let mut out = Explored {
        instructions: Vec::new(),
        labels: BTreeSet::new(),
        external: Vec::new(),
        unsupported: Vec::new(),
        bad_targets: Vec::new(),
    };
    if bound <= start {
        return out;
    }
    let mut visited = vec![false; ((bound - start) / 4) as usize];
    let mut worklist = vec![start];
    let inside = |a: u32| a >= start && a < bound && a.is_multiple_of(4);

    while let Some(pc) = worklist.pop() {
        let slot = ((pc - start) / 4) as usize;
        if visited[slot] {
            continue;
        }
        visited[slot] = true;
        let word = section.word(pc).expect("reachable address has data");
        let ins = Ins(word);
        if ins.opcode() == Opcode::Illegal {
            out.unsupported.push(Unsupported { address: pc, word });
        }
        out.instructions.push(pc);
        if ins.opcode() == Opcode::Illegal {
            continue;
        }

        let goto = |target: u32, out: &mut Explored, worklist: &mut Vec<u32>| {
            if inside(target) {
                out.labels.insert(target);
                worklist.push(target);
            } else if program.is_code(target) && target.is_multiple_of(4) {
                out.external.push(target);
            } else {
                out.bad_targets.push((pc, target));
            }
        };
        let next = |out: &mut Explored, worklist: &mut Vec<u32>| {
            let next = pc + 4;
            if inside(next) {
                worklist.push(next);
            } else if program.is_code(next) {
                out.external.push(next);
            } else {
                out.bad_targets.push((pc, next));
            }
        };

        match flow(ins, pc, tables.contains_key(&pc)) {
            Flow::Next => next(&mut out, &mut worklist),
            Flow::Call(target) => {
                // `bl $+4` only materializes the PC; it is not a real call.
                if target != pc + 4 {
                    if program.is_code(target) {
                        out.external.push(target);
                    } else {
                        out.bad_targets.push((pc, target));
                    }
                }
                next(&mut out, &mut worklist);
            }
            Flow::Conditional(target) => {
                goto(target, &mut out, &mut worklist);
                next(&mut out, &mut worklist);
            }
            Flow::Jump(target) => goto(target, &mut out, &mut worklist),
            Flow::Table => {
                for &target in &tables[&pc].targets {
                    goto(target, &mut out, &mut worklist);
                }
            }
            Flow::Exit => {}
            Flow::ConditionalExit => next(&mut out, &mut worklist),
        }
    }
    out.instructions.sort_unstable();
    out
}

/// Entry points for code that nothing reaches yet: the first valid instruction
/// after the last reached instruction of the preceding function. Dead code inside
/// a function (before its last reached instruction) is left alone.
fn gap_entries(
    program: &Program,
    starts: &BTreeSet<u32>,
    explored: &BTreeMap<u32, Explored>,
    tables: &BTreeMap<u32, JumpTable>,
    rejected: &mut BTreeSet<u32>,
) -> BTreeSet<u32> {
    let mut entries = BTreeSet::new();
    for section in program.code_sections() {
        let mut covered = vec![false; section.data.len() / 4];
        let mut last_reached = BTreeMap::new();
        for (&start, e) in explored.range(section.address..section.end()) {
            for &pc in &e.instructions {
                covered[((pc - section.address) / 4) as usize] = true;
            }
            last_reached.insert(start, e.instructions.last().copied().unwrap_or(start));
        }
        let mut in_gap = false;
        for (i, &is_covered) in covered.iter().enumerate() {
            let address = section.address + i as u32 * 4;
            if is_covered {
                in_gap = false;
                continue;
            }
            if in_gap {
                continue;
            }
            let word = section.word(address).unwrap();
            if word == 0 || Ins(word).opcode() == Opcode::Illegal || rejected.contains(&address) {
                continue;
            }
            let owner = starts.range(..=address).next_back();
            let past_owner = match owner {
                Some(start) if *start >= section.address => last_reached.get(start).is_none_or(|&last| address > last),
                _ => true,
            };
            if !past_owner {
                in_gap = true; // dead code inside a function
            } else if plausible(program, starts, address, tables) {
                entries.insert(address);
                in_gap = true;
            } else {
                rejected.insert(address); // data in a text section; keep scanning this gap
            }
        }
    }
    entries
}

/// A heuristic entry point is accepted only if everything reachable from it
/// decodes and every branch it makes lands on a valid instruction.
fn plausible(program: &Program, starts: &BTreeSet<u32>, start: u32, tables: &BTreeMap<u32, JumpTable>) -> bool {
    let e = explore(program, start, bound_of(program, starts, start), tables);
    e.unsupported.is_empty()
        && e.bad_targets.is_empty()
        && e.external.iter().all(|&t| program.word(t).is_some_and(|w| Ins(w).opcode() != Opcode::Illegal))
}

/// Addresses built with `lis rX, hi` + `addi/ori rY, rX, lo` that land in code:
/// usually callbacks passed by pointer.
fn code_constants(program: &Program) -> Vec<u32> {
    let mut found = Vec::new();
    for section in program.code_sections() {
        let mut high: [Option<(u32, u32)>; 32] = [None; 32];
        for (pc, word) in section.words() {
            let ins = Ins(word);
            let source = match ins.opcode() {
                Opcode::Addis if ins.ra() == 0 => {
                    high[ins.rd() as usize] = Some((pc, ins.uimm() << 16));
                    continue;
                }
                // `addi rD, 0, imm` adds to literal zero, not r0.
                Opcode::Addi if ins.ra() != 0 => ins.ra(),
                Opcode::Ori => ins.rs(),
                _ => continue,
            };
            if let Some((at, hi)) = high[source as usize] {
                if pc - at <= 32 {
                    let value =
                        if ins.opcode() == Opcode::Addi { hi.wrapping_add(ins.simm() as u32) } else { hi | ins.uimm() };
                    if value.is_multiple_of(4) && program.is_code(value) {
                        found.push(value);
                    }
                }
            }
        }
    }
    found
}

/// Recognizes CodeWarrior switch tables:
/// `cmplwi rI, N; bgt; lis rT, hi; slwi; addi rT, rT, lo; lwzx rX, rT, rO; mtctr rX; bctr`.
pub fn find_jump_tables(program: &Program) -> BTreeMap<u32, JumpTable> {
    let mut tables = BTreeMap::new();
    for section in program.code_sections() {
        let words: Vec<u32> = section.words().map(|(_, word)| word).collect();
        for (i, &word) in words.iter().enumerate() {
            let ins = Ins(word);
            if ins.opcode() != Opcode::Bcctr || ins.lk() || ins.bo() & 0x10 == 0 {
                continue;
            }
            let pc = section.address + i as u32 * 4;
            if let Some(table) = match_jump_table(program, section, &words, i) {
                tables.insert(pc, table);
            }
        }
    }
    tables
}

fn match_jump_table(program: &Program, section: &Section, words: &[u32], bctr: usize) -> Option<JumpTable> {
    let back = |from: usize, limit: usize| (from.saturating_sub(limit)..from).rev().map(|j| (j, Ins(words[j])));

    let (mtctr_at, target_reg) =
        back(bctr, 4).find(|(_, i)| i.opcode() == Opcode::Mtspr && i.spr() == 9).map(|(j, i)| (j, i.rs()))?;
    let (load_at, load) = back(mtctr_at, 4).find(|(_, i)| i.opcode() == Opcode::Lwzx && i.rd() == target_reg)?;
    // One operand of the lwzx is the table base, the other the scaled index.
    let table = [load.ra(), load.rb()].into_iter().find_map(|reg| constant_value(words, load_at, reg, 0))?;
    let count =
        back(load_at, 16).find(|(_, i)| i.opcode() == Opcode::Cmpli).map(|(j, _)| bound_count(words, j, load_at));

    let is_target = |t: u32| t.is_multiple_of(4) && section.contains(t);
    let mut targets = Vec::new();
    match count {
        Some(n) => {
            for k in 0..n as u32 {
                let t = program.word(table + k * 4)?;
                if !is_target(t) {
                    return None;
                }
                targets.push(t);
            }
        }
        None => {
            while let Some(t) = program.word(table + targets.len() as u32 * 4).filter(|&t| is_target(t)) {
                targets.push(t);
                if targets.len() >= 1024 {
                    break;
                }
            }
        }
    }
    (!targets.is_empty()).then_some(JumpTable { table, targets })
}

/// Number of table entries guarded by the `cmplwi rI, N` at `cmp_at`, judged by the
/// first conditional branch on its CR field before the table load: `bgt`/`ble`
/// admit indices `0..=N` and `bge`/`blt` admit `0..N`. Falls back to `N + 1`.
fn bound_count(words: &[u32], cmp_at: usize, load_at: usize) -> usize {
    let cmp = Ins(words[cmp_at]);
    let bound = cmp.uimm() as usize;
    let branch = words[cmp_at + 1..load_at]
        .iter()
        .map(|&word| Ins(word))
        .find(|i| matches!(i.opcode(), Opcode::Bc | Opcode::Bclr) && i.bi() / 4 == cmp.crfd());
    // BO & 0x14 == 0x04: tests the condition bit without touching CTR. Bit 0 of the field is LT.
    match branch {
        Some(b) if b.bo() & 0x14 == 0x04 && b.bi() % 4 == 0 => bound,
        _ => bound + 1,
    }
}

/// Evaluates `reg` just before instruction `at` by walking backwards through
/// `lis`/`addi`/`ori`/`mr` definitions (CodeWarrior often hoists table bases
/// far above the switch). Returns None when the value is not a simple constant.
/// The scan stops at unconditional control transfers, which usually end the
/// previous function, so constants never leak in from unrelated code.
fn constant_value(words: &[u32], at: usize, reg: u32, depth: u32) -> Option<u32> {
    if reg == 0 || depth > 4 {
        return None;
    }
    for j in (at.saturating_sub(1024)..at).rev() {
        let ins = Ins(words[j]);
        if matches!(flow(ins, 0, false), Flow::Jump(_) | Flow::Exit) {
            return None;
        }
        if !writes_gpr(ins, reg) {
            continue;
        }
        let source = |r: u32| if r == 0 { Some(0) } else { constant_value(words, j, r, depth + 1) };
        return match ins.opcode() {
            Opcode::Addis if ins.rd() == reg => Some(source(ins.ra())?.wrapping_add(ins.uimm() << 16)),
            Opcode::Addi if ins.rd() == reg => Some(source(ins.ra())?.wrapping_add(ins.simm() as u32)),
            Opcode::Ori if ins.ra() == reg => Some(constant_value(words, j, ins.rs(), depth + 1)? | ins.uimm()),
            Opcode::Or if ins.ra() == reg && ins.rs() == ins.rb() => constant_value(words, j, ins.rs(), depth + 1),
            _ => None,
        };
    }
    None
}

/// Conservative test for whether an instruction may write general-purpose register `reg`.
fn writes_gpr(ins: Ins, reg: u32) -> bool {
    use Opcode::*;
    let op = ins.opcode();
    let writes_rd = matches!(
        op,
        Add | Addc
            | Adde
            | Addi
            | Addic
            | AddicDot
            | Addis
            | Addme
            | Addze
            | Divw
            | Divwu
            | Mulhw
            | Mulhwu
            | Mulli
            | Mullw
            | Neg
            | Subf
            | Subfc
            | Subfe
            | Subfic
            | Subfme
            | Subfze
            | Lbz
            | Lbzu
            | Lbzux
            | Lbzx
            | Lha
            | Lhau
            | Lhaux
            | Lhax
            | Lhz
            | Lhzu
            | Lhzux
            | Lhzx
            | Lwz
            | Lwzu
            | Lwzux
            | Lwzx
            | Lhbrx
            | Lwbrx
            | Lwarx
            | Mfcr
            | Mfmsr
            | Mfspr
            | Mfsr
            | Mfsrin
            | Mftb
            | Eciwx
    );
    let writes_ra = matches!(
        op,
        And | Andc
            | AndiDot
            | AndisDot
            | Cntlzw
            | Eqv
            | Extsb
            | Extsh
            | Nand
            | Nor
            | Or
            | Orc
            | Ori
            | Oris
            | Xor
            | Xori
            | Xoris
            | Rlwimi
            | Rlwinm
            | Rlwnm
            | Slw
            | Sraw
            | Srawi
            | Srw
    );
    let updates_ra = matches!(
        op,
        Lbzu | Lbzux
            | Lhau
            | Lhaux
            | Lhzu
            | Lhzux
            | Lwzu
            | Lwzux
            | Stbu
            | Stbux
            | Sthu
            | Sthux
            | Stwu
            | Stwux
            | Lfsu
            | Lfsux
            | Lfdu
            | Lfdux
            | Stfsu
            | Stfsux
            | Stfdu
            | Stfdux
            | PsqLu
            | PsqLux
            | PsqStu
            | PsqStux
    );
    let multiple = match op {
        Lmw => reg >= ins.rd(),
        // lswi fills ceil(NB / 4) registers from rD, wrapping from r31 to r0 (NB = 0 means 32).
        Lswi => {
            let bytes = if ins.rb() == 0 { 32 } else { ins.rb() };
            (reg + 32 - ins.rd()) % 32 < bytes.div_ceil(4)
        }
        // lswx takes its byte count from XER at run time.
        Lswx => true,
        _ => false,
    };
    // Calls clobber the volatile registers r0 and r3-r12.
    let call = matches!(op, B | Bc | Bcctr | Bclr) && ins.lk() && (reg == 0 || (3..=12).contains(&reg));
    (writes_rd && ins.rd() == reg)
        || (writes_ra && ins.ra() == reg)
        || (updates_ra && ins.ra() == reg)
        || multiple
        || call
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::{Section, SectionKind};

    const TEXT: u32 = 0x8000_4000;
    const BLR: u32 = 0x4E80_0020;

    fn program(text: &[u32], data: &[u32]) -> Program {
        let bytes = |words: &[u32]| words.iter().flat_map(|w| w.to_be_bytes()).collect::<Vec<u8>>();
        let mut sections = vec![Section {
            name: "text".into(),
            kind: SectionKind::Code,
            address: TEXT,
            size: text.len() as u32 * 4,
            data: bytes(text),
        }];
        if !data.is_empty() {
            sections.push(Section {
                name: "data".into(),
                kind: SectionKind::Data,
                address: 0x8010_0000,
                size: data.len() as u32 * 4,
                data: bytes(data),
            });
        }
        let mut program = Program::from_sections(sections, TEXT);
        program.scanned_code_pointers = data
            .iter()
            .enumerate()
            .filter(|(_, &w)| program.is_code(w))
            .map(|(i, &w)| (0x8010_0000 + i as u32 * 4, w))
            .collect();
        program
    }

    #[test]
    fn rejects_data_tables_inside_text_sections() {
        // A function followed by a CodeWarrior-style copy table whose first words
        // decode as loads and then hit an illegal word; a data pointer targets it.
        let text = [BLR, 0x8000_4000, 0x8000_4000, 0x0000_2444, 0x8000_6460];
        let analysis = analyze(&program(&text, &[TEXT + 4]));
        assert!(analysis.unsupported.is_empty(), "{:?}", analysis.unsupported);
        assert_eq!(analysis.function_starts(), BTreeSet::from([TEXT]));
        assert_eq!(analysis.stats.unreached_invalid_words, 1);
    }

    #[test]
    fn finds_jump_tables_with_hoisted_base_registers() {
        // lis r15, 0x8010; addi r15, r15, 0x10 ... (unrelated work) ...
        // cmplwi r0, 1; bgt done; addi r3, r15, 0x10; slwi r0, r0, 2; lwzx r3, r3, r0; mtctr r3; bctr
        let mut text = vec![0x3DE0_8010, 0x39EF_0010];
        text.extend([0x6000_0000; 20]);
        let cmp = text.len() as u32;
        text.extend([0x2800_0001, 0x4181_0024, 0x386F_0010, 0x5400_103A, 0x7C63_002E, 0x7C69_03A6, 0x4E80_0420]);
        let case0 = TEXT + text.len() as u32 * 4;
        text.extend([0x3860_0001, BLR, 0x3860_0002, BLR]);
        let mut data = vec![0; 8];
        data.extend([case0, case0 + 8]);
        let analysis = analyze(&program(&text, &data));
        let bctr = TEXT + (cmp + 6) * 4;
        assert_eq!(analysis.jump_tables[&bctr], JumpTable { table: 0x8010_0020, targets: vec![case0, case0 + 8] });
        // Case labels stay inside the switch's function instead of becoming entry points.
        assert_eq!(analysis.functions.len(), 1);
        assert!(analysis.functions[0].labels.contains(&case0));
        assert!(analysis.unsupported.is_empty());
    }

    #[test]
    fn bge_bounded_jump_tables_exclude_the_compared_index() {
        // lis r3, 0x8010; addi r3, r3, 0x20; cmplwi r0, 2; bge done; slwi r0, r0, 2;
        // lwzx r3, r3, r0; mtctr r3; bctr -- valid indices are 0..2, not 0..=2.
        let text =
            [0x3C60_8010, 0x3863_0020, 0x2800_0002, 0x4080_0024, 0x5400_103A, 0x7C63_002E, 0x7C69_03A6, 0x4E80_0420];
        let case0 = TEXT + text.len() as u32 * 4;
        let mut text = text.to_vec();
        text.extend([0x3860_0001, BLR, 0x3860_0002, BLR]);
        // The word after the table also looks like a code pointer, so only the bound stops the scan.
        let mut data = vec![0; 8];
        data.extend([case0, case0 + 8, case0]);
        let analysis = analyze(&program(&text, &data));
        assert_eq!(
            analysis.jump_tables[&(TEXT + 7 * 4)],
            JumpTable { table: 0x8010_0020, targets: vec![case0, case0 + 8] }
        );
        assert!(analysis.unsupported.is_empty());
    }

    #[test]
    fn unaligned_symbol_sizes_round_down_to_whole_instructions() {
        let text = [0x6000_0000, 0x6000_0000, BLR];
        let mut program = program(&text, &[]);
        program.functions.insert(TEXT, crate::program::FunctionSymbol { name: "f".into(), size: Some(6) });
        let analysis = analyze(&program);
        assert_eq!(analysis.function_starts(), BTreeSet::from([TEXT, TEXT + 4]));
        assert_eq!(analysis.functions[0].bound, TEXT + 4);
        assert!(analysis.unsupported.is_empty());
    }

    #[test]
    fn symbol_sizes_below_one_word_are_ignored() {
        let text = [0x6000_0000, BLR];
        let mut program = program(&text, &[]);
        program.functions.insert(TEXT, crate::program::FunctionSymbol { name: "f".into(), size: Some(2) });
        let analysis = analyze(&program);
        assert_eq!(analysis.function_starts(), BTreeSet::from([TEXT]));
        assert_eq!((analysis.functions[0].bound, analysis.functions[0].instructions.len()), (TEXT + 8, 2));
    }

    #[test]
    fn entries_in_trailing_partial_words_are_ignored() {
        // A 10-byte text section: two words plus two trailing bytes that a symbol points into.
        let mut program = program(&[0x6000_0000, BLR], &[]);
        program.sections[0].data.extend([0x60, 0x00]);
        program.sections[0].size = 10;
        program.functions.insert(TEXT + 8, crate::program::FunctionSymbol { name: "tail".into(), size: None });
        let analysis = analyze(&program);
        assert_eq!(analysis.function_starts(), BTreeSet::from([TEXT]));
        assert!(analysis.unsupported.is_empty());
    }

    #[test]
    fn code_constants_use_the_right_source_registers() {
        // lis r0, 0x8000; addi r4, 0, 0x400C (literal zero, not r0);
        // lis r3, 0x8000; ori r4, r3, 0x4010 (source is rS = r3); blr
        let text = [0x3C00_8000, 0x3880_400C, 0x3C60_8000, 0x6064_4010, BLR];
        assert_eq!(code_constants(&program(&text, &[])), vec![TEXT + 0x10]);
    }

    #[test]
    fn conditional_bcctr_is_an_exit_only_when_bo_tests_a_condition() {
        // BO = 0b10100 (always) and 0b10000 (CTR bit ignored by bcctr): both unconditional.
        assert!(matches!(flow(Ins(0x4E80_0420), 0, false), Flow::Exit));
        assert!(matches!(flow(Ins(0x4E00_0420), 0, false), Flow::Exit));
        assert!(matches!(flow(Ins(0x4D82_0420), 0, false), Flow::ConditionalExit));
        // beqctr
    }

    #[test]
    fn constant_scans_stop_at_the_previous_function() {
        // lis r3, 0x8010; blr | (next function) lwzx r3, r3, r0 -- r3 is not known here.
        let words = [0x3C60_8010, BLR, 0x7C63_002E];
        assert_eq!(constant_value(&words, 2, 3, 0), None);
        assert_eq!(constant_value(&[0x3C60_8010, 0x7C63_002E], 1, 3, 0), Some(0x8010_0000));
    }

    #[test]
    fn string_loads_wrap_past_r31() {
        // lswi r30, r4, 12 writes r30, r31 and r0.
        let lswi = Ins(0x7FC4_64AA);
        assert_eq!(lswi.opcode(), Opcode::Lswi);
        assert!(writes_gpr(lswi, 30) && writes_gpr(lswi, 31) && writes_gpr(lswi, 0));
        assert!(!writes_gpr(lswi, 1) && !writes_gpr(lswi, 29));
        // lswi r3, r4, 0 moves 32 bytes into r3..r10.
        let lswi32 = Ins(0x7C64_04AA);
        assert!(writes_gpr(lswi32, 10) && !writes_gpr(lswi32, 11));
        assert!(writes_gpr(Ins(0x7FC4_2C2A), 2)); // lswx r30, r4, r5: length known only at run time
    }

    #[test]
    fn branches_into_the_middle_of_a_function_create_entry_points() {
        // f: b g+4; padding    g (symbol): nop; blr    -- the branch target splits g.
        let text = [0x4800_000C, 0, 0x6000_0000, BLR];
        let mut program = program(&text, &[]);
        program.functions.insert(TEXT + 8, crate::program::FunctionSymbol { name: "g".into(), size: None });
        let analysis = analyze(&program);
        assert_eq!(analysis.function_starts(), BTreeSet::from([TEXT, TEXT + 8, TEXT + 12]));
        // g now ends at the new entry point and falls through into it.
        let g = &analysis.functions[1];
        assert_eq!((g.start, g.bound, g.instructions.len()), (TEXT + 8, TEXT + 12, 1));
        assert_eq!(g.name.as_deref(), Some("g"));
    }
}

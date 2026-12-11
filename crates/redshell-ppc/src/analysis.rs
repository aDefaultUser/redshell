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
    /// `blr`s that jump to a constant code address loaded into LR (`lis/ori; mtlr; blr`),
    /// keyed by the `blr`. Hand-written hooks use them to resume mid-function.
    pub return_jumps: BTreeMap<u32, u32>,
    /// Functions that return past their call site by adding a constant to LR
    /// (`mflr rX; addi rX, rX, delta; mtlr rX; blr`), keyed by entry point.
    pub return_offsets: BTreeMap<u32, BTreeSet<i32>>,
    /// `b target`s that leave a hook entered with `bl` for the middle of its caller,
    /// keyed by the `b`: on the console the caller resumes there, so they return to it.
    pub branch_returns: BTreeMap<u32, u32>,
    /// Entry points of those hooks, with the addresses their callers resume at.
    pub return_targets: BTreeMap<u32, BTreeSet<u32>>,
    /// `bctrl`s whose CTR was just loaded with a constant code address
    /// (`lis/ori rX; mtctr rX; bctrl`), keyed by the `bctrl`: direct calls to it.
    pub ctr_calls: BTreeMap<u32, u32>,
    /// `bctr`s that jump to the return address plus a constant
    /// (`mflr rX; addi rX, rX, delta; mtctr rX; bctr`), with the deltas.
    pub ctr_return_sites: BTreeMap<u32, BTreeSet<i32>>,
    /// Functions that leave through such a `bctr`, keyed by entry point: their callers
    /// resume at the call's return address plus one of the deltas, with LR unchanged.
    pub ctr_return_offsets: BTreeMap<u32, BTreeSet<i32>>,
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

/// Control flow the analysis recovers beyond plain branches.
#[derive(Default)]
struct Flows {
    tables: BTreeMap<u32, JumpTable>,
    return_jumps: BTreeMap<u32, u32>,
    ctr_calls: BTreeMap<u32, u32>,
    continuations: Continuations,
}

struct Explored {
    instructions: Vec<u32>,
    labels: BTreeSet<u32>,
    external: Vec<u32>,
    unsupported: Vec<Unsupported>,
    bad_targets: Vec<(u32, u32)>,
}

pub fn analyze(program: &Program) -> Analysis {
    let ctr_calls = find_ctr_calls(program);
    let flows = Flows {
        tables: find_jump_tables(program),
        return_jumps: find_return_jumps(program),
        continuations: find_continuations(program, &ctr_calls),
        ctr_calls,
    };
    // Words of recognized jump tables are case labels, not function entry points.
    // Unrecognized tables (including decomp `jumptable_*` objects) stay pointer
    // seeds, so their targets remain reachable through run-time dispatch.
    let table_words: BTreeSet<u32> =
        flows.tables.values().flat_map(|t| (0..t.targets.len() as u32).map(move |i| t.table + i * 4)).collect();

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
        if plausible(program, &context, candidate, &flows) {
            starts.insert(candidate);
        } else {
            rejected.insert(candidate);
        }
    }

    let mut iterations = 0;
    let explored = loop {
        iterations += 1;
        let explored = explore_all(program, &starts, &flows);
        let mut new: BTreeSet<u32> =
            explored.values().flat_map(|e| e.external.iter().copied()).filter(|t| !starts.contains(t)).collect();
        if new.is_empty() {
            new = gap_entries(program, &starts, &explored, &flows, &mut rejected);
        }
        if new.is_empty() {
            break explored;
        }
        starts.extend(new);
    };

    let (branch_returns, return_targets) = find_branch_returns(program, &explored);
    let Flows { tables: jump_tables, return_jumps, ctr_calls, continuations } = flows;
    let mut analysis = Analysis {
        jump_tables,
        return_jumps,
        return_offsets: continuations.return_offsets,
        branch_returns,
        return_targets,
        ctr_calls,
        ctr_return_sites: continuations.ctr_return_sites,
        ctr_return_offsets: continuations.ctr_return_offsets,
        ..Analysis::default()
    };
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
            ins.opcode() == Opcode::Bcctr
                && !ins.lk()
                && !analysis.jump_tables.contains_key(&pc)
                && !analysis.ctr_return_sites.contains_key(&pc)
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

fn explore_all(program: &Program, starts: &BTreeSet<u32>, flows: &Flows) -> BTreeMap<u32, Explored> {
    let list: Vec<u32> = starts.iter().copied().collect();
    let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(1).min(32);
    let chunk = list.len().div_ceil(threads).max(1);
    std::thread::scope(|scope| {
        let handles: Vec<_> = list
            .chunks(chunk)
            .map(|part| {
                scope.spawn(move || {
                    part.iter()
                        .map(|&s| (s, explore(program, s, bound_of(program, starts, s), flows)))
                        .collect::<Vec<_>>()
                })
            })
            .collect();
        handles.into_iter().flat_map(|h| h.join().expect("analysis thread panicked")).collect()
    })
}

fn explore(program: &Program, start: u32, bound: u32, flows: &Flows) -> Explored {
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

        // A call: the callee may return (or jump back through CTR) past the call site.
        let call = |target: u32, out: &mut Explored, worklist: &mut Vec<u32>| {
            // `bl $+4` only materializes the PC; it is not a real call.
            if target != pc + 4 {
                if program.is_code(target) {
                    out.external.push(target);
                } else {
                    out.bad_targets.push((pc, target));
                }
            }
            for &delta in flows.continuations.deltas(target) {
                goto((pc + 4).wrapping_add(delta as u32), out, worklist);
            }
            next(out, worklist);
        };

        if let Some(&target) = flows.return_jumps.get(&pc) {
            goto(target, &mut out, &mut worklist);
            continue;
        }
        if let Some(&target) = flows.ctr_calls.get(&pc) {
            call(target, &mut out, &mut worklist);
            continue;
        }
        match flow(ins, pc, flows.tables.contains_key(&pc)) {
            Flow::Next => next(&mut out, &mut worklist),
            Flow::Call(target) => call(target, &mut out, &mut worklist),
            Flow::Conditional(target) => {
                goto(target, &mut out, &mut worklist);
                next(&mut out, &mut worklist);
            }
            Flow::Jump(target) => goto(target, &mut out, &mut worklist),
            Flow::Table => {
                for &target in &flows.tables[&pc].targets {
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
    flows: &Flows,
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
            } else if plausible(program, starts, address, flows) {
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
fn plausible(program: &Program, starts: &BTreeSet<u32>, start: u32, flows: &Flows) -> bool {
    let e = explore(program, start, bound_of(program, starts, start), flows);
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

fn is_mtlr(ins: Ins) -> bool {
    ins.opcode() == Opcode::Mtspr && ins.spr() == 8
}

fn is_mflr(ins: Ins) -> bool {
    ins.opcode() == Opcode::Mfspr && ins.spr() == 8
}

fn is_blr(ins: Ins) -> bool {
    ins.opcode() == Opcode::Bclr && !ins.lk() && ins.bo() & 0x14 == 0x14
}

fn is_mtctr(ins: Ins) -> bool {
    ins.opcode() == Opcode::Mtspr && ins.spr() == 9
}

/// Branches that set LR: the callee may change any volatile register and CTR.
fn is_call(ins: Ins) -> bool {
    matches!(ins.opcode(), Opcode::B | Opcode::Bc | Opcode::Bclr | Opcode::Bcctr) && ins.lk()
}

/// Targets of every direct branch (`b`, `bc`, with or without link) in the code sections.
fn direct_branch_targets(program: &Program) -> BTreeSet<u32> {
    let mut targets = BTreeSet::new();
    for section in program.code_sections() {
        for (pc, word) in section.words() {
            let ins = Ins(word);
            if matches!(ins.opcode(), Opcode::B | Opcode::Bc) {
                targets.insert(branch_target(ins, pc));
            }
        }
    }
    targets
}

/// `blr`s whose LR was just loaded with a constant code address: `lis/ori rX; mtlr rX; blr`.
/// No branch may land between the `mtlr` and the `blr`, where it could reach the `blr`
/// with a different LR.
fn find_return_jumps(program: &Program) -> BTreeMap<u32, u32> {
    let branch_targets = direct_branch_targets(program);
    let mut jumps = BTreeMap::new();
    for section in program.code_sections() {
        let words: Vec<u32> = section.words().map(|(_, word)| word).collect();
        for (i, &word) in words.iter().enumerate() {
            if !is_blr(Ins(word)) {
                continue;
            }
            // The mtlr must be among the few instructions before the blr, with no branch,
            // call or other LR write in between.
            let mtlr = (i.saturating_sub(8)..i)
                .rev()
                .map(|j| (j, Ins(words[j])))
                .find(|&(_, ins)| is_mtlr(ins) || !matches!(flow(ins, 0, false), Flow::Next));
            let Some((j, mtlr)) = mtlr.filter(|&(_, ins)| is_mtlr(ins)) else { continue };
            let (mtlr_pc, blr_pc) = (section.address + j as u32 * 4, section.address + i as u32 * 4);
            if branch_targets.range(mtlr_pc + 1..=blr_pc).next().is_some() {
                continue;
            }
            let target = constant_value(&words, j, mtlr.rs(), 0);
            if let Some(target) = target.filter(|&t| t.is_multiple_of(4) && program.is_code(t)) {
                jumps.insert(blr_pc, target);
            }
        }
    }
    jumps
}

/// Unconditional `bctrl`s whose CTR was just loaded with a constant code address:
/// `lis/ori rX; mtctr rX; bctrl`, as WWFC's `BRANCH_CTR_LINK` patches install. Like
/// `find_return_jumps`, nothing between the `mtctr` and the `bctrl` may branch or call,
/// and nothing after the first instruction that builds the constant may be a branch
/// target, which could reach the `bctrl` with another CTR.
fn find_ctr_calls(program: &Program) -> BTreeMap<u32, u32> {
    let branch_targets = direct_branch_targets(program);
    let mut calls = BTreeMap::new();
    for section in program.code_sections() {
        let words: Vec<u32> = section.words().map(|(_, word)| word).collect();
        for (i, &word) in words.iter().enumerate() {
            let bctrl = Ins(word);
            if bctrl.opcode() != Opcode::Bcctr || !bctrl.lk() || bctrl.bo() & 0x10 == 0 {
                continue;
            }
            let mtctr = (i.saturating_sub(8)..i)
                .rev()
                .map(|j| (j, Ins(words[j])))
                .find(|&(_, ins)| is_mtctr(ins) || is_call(ins) || !matches!(flow(ins, 0, false), Flow::Next));
            let Some((j, mtctr)) = mtctr.filter(|&(_, ins)| is_mtctr(ins)) else { continue };
            let Some((target, first)) = constant_definition(&words, j, mtctr.rs(), 0) else { continue };
            let (first_pc, bctrl_pc) = (section.address + first as u32 * 4, section.address + i as u32 * 4);
            if branch_targets.range(first_pc + 1..=bctrl_pc).next().is_some() {
                continue;
            }
            if target.is_multiple_of(4) && program.is_code(target) {
                calls.insert(bctrl_pc, target);
            }
        }
    }
    calls
}

/// Where callees send their callers other than the call's return address.
#[derive(Default)]
struct Continuations {
    /// Callee -> deltas added to LR before `blr`.
    return_offsets: BTreeMap<u32, BTreeSet<i32>>,
    /// Callee -> deltas added to LR and moved to CTR before `bctr`.
    ctr_return_offsets: BTreeMap<u32, BTreeSet<i32>>,
    /// The `bctr`s of those callees, with their deltas.
    ctr_return_sites: BTreeMap<u32, BTreeSet<i32>>,
}

impl Continuations {
    /// Every delta past the return address a call to `callee` may resume at.
    fn deltas(&self, callee: u32) -> impl Iterator<Item = &i32> {
        let lr = self.return_offsets.get(&callee).into_iter().flatten();
        lr.chain(self.ctr_return_offsets.get(&callee).into_iter().flatten())
    }
}

/// Examines every call target (`bl` and constant `bctrl`) for return-address arithmetic.
/// Callees that are also targets of plain branches never return through CTR, as their
/// LR need not be a call's return address.
fn find_continuations(program: &Program, ctr_calls: &BTreeMap<u32, u32>) -> Continuations {
    let (mut callees, mut jumped_to) = (BTreeSet::new(), BTreeSet::new());
    for section in program.code_sections() {
        for (pc, word) in section.words() {
            let ins = Ins(word);
            if !matches!(ins.opcode(), Opcode::B | Opcode::Bc) {
                continue;
            }
            let target = branch_target(ins, pc);
            if !ins.lk() {
                jumped_to.insert(target);
            } else if target != pc + 4 && target.is_multiple_of(4) && program.is_code(target) {
                callees.insert(target);
            }
        }
    }
    callees.extend(ctr_calls.values().copied());
    let mut found = Continuations::default();
    for entry in callees {
        let (lr, ctr) = link_continuations(program, entry);
        if !lr.is_empty() {
            found.return_offsets.insert(entry, lr);
        }
        if ctr.is_empty() || jumped_to.contains(&entry) {
            continue;
        }
        for (site, deltas) in ctr {
            found.ctr_return_offsets.entry(entry).or_default().extend(&deltas);
            found.ctr_return_sites.entry(site).or_default().extend(deltas);
        }
    }
    found
}

/// Hooks entered with `bl` whose exit `b target` lands strictly inside the function
/// symbol of every call site: the hook "returns" to `target` (the caller's frame is
/// still live there). Hooks also reached by a plain branch are left alone. Compiled code
/// only jumps to function entries, so this matches hand-written hooks only.
fn find_branch_returns(
    program: &Program,
    explored: &BTreeMap<u32, Explored>,
) -> (BTreeMap<u32, u32>, BTreeMap<u32, BTreeSet<u32>>) {
    let mut calls: BTreeMap<u32, Vec<u32>> = BTreeMap::new();
    let mut jumped_to = BTreeSet::new();
    for section in program.code_sections() {
        for (pc, word) in section.words() {
            let ins = Ins(word);
            if matches!(ins.opcode(), Opcode::B | Opcode::Bc) {
                let target = branch_target(ins, pc);
                if ins.lk() {
                    calls.entry(target).or_default().push(pc);
                } else {
                    jumped_to.insert(target);
                }
            }
        }
    }
    // Strictly inside the sized function symbol that contains `site`.
    let inside_caller = |site: u32, target: u32| {
        program.functions.range(..=site).next_back().is_some_and(|(&start, symbol)| {
            symbol.size.is_some_and(|size| target > start && target - start < size && site - start < size)
        })
    };
    let (mut sites, mut targets) = (BTreeMap::new(), BTreeMap::<u32, BTreeSet<u32>>::new());
    for (&callee, callers) in &calls {
        let Some(e) = explored.get(&callee).filter(|_| !jumped_to.contains(&callee)) else { continue };
        for &pc in &e.instructions {
            let ins = Ins(program.word(pc).unwrap());
            if ins.opcode() != Opcode::B || ins.lk() {
                continue;
            }
            let target = branch_target(ins, pc);
            if !e.labels.contains(&target) && callers.iter().all(|&s| target != s + 4 && inside_caller(s, target)) {
                sites.insert(pc, target);
                targets.entry(callee).or_default().insert(target);
            }
        }
    }
    (sites, targets)
}

/// What a path through a callee knows about its return address: which registers and
/// r1 stack slots hold it plus a delta, and what LR and CTR hold.
#[derive(Clone, PartialEq, Eq, PartialOrd, Ord)]
struct LinkState {
    regs: BTreeMap<u32, i32>,
    slots: BTreeMap<i32, i32>,
    /// None once a call or an unrelated `mtlr` replaced LR.
    lr: Option<i32>,
    ctr: Option<i32>,
}

/// Follows the paths through the start of a callee (conditional branches both ways,
/// forward jumps nearby, not into other calls) and collects the nonzero deltas it adds to
/// its return address before `blr` (LR continuations) and before `bctr` (CTR
/// continuations, keyed by the `bctr`). Hand-written hooks use both to resume their
/// caller past (or before) the call site. A `bctr` that some path reaches with a CTR not
/// derived from the return address is an ordinary indirect jump, never a continuation.
fn link_continuations(program: &Program, entry: u32) -> (BTreeSet<i32>, BTreeMap<u32, BTreeSet<i32>>) {
    const WINDOW: u32 = 0x200;
    const MAX_STEPS: usize = 512;
    let (mut lr_deltas, mut ctr_sites) = (BTreeSet::new(), BTreeMap::<u32, BTreeSet<i32>>::new());
    let mut other_ctr = BTreeSet::new();
    let start = LinkState { regs: BTreeMap::new(), slots: BTreeMap::new(), lr: Some(0), ctr: None };
    let mut worklist = vec![(entry, start)];
    let mut seen = BTreeSet::new();
    let near = |target: u32| target >= entry && target - entry < WINDOW;
    while let Some((pc, mut state)) = worklist.pop() {
        if seen.len() >= MAX_STEPS || !seen.insert((pc, state.clone())) {
            continue;
        }
        let Some(word) = program.word(pc).filter(|_| program.is_code(pc)) else { continue };
        let ins = Ins(word);
        let from_link = |state: &LinkState, reg: u32| state.regs.get(&reg).copied();
        match ins.opcode() {
            _ if is_mflr(ins) => {
                match state.lr {
                    Some(delta) => state.regs.insert(ins.rd(), delta),
                    None => state.regs.remove(&ins.rd()),
                };
            }
            _ if is_mtlr(ins) => state.lr = from_link(&state, ins.rs()),
            _ if is_mtctr(ins) => state.ctr = from_link(&state, ins.rs()),
            // `addi rX, 0, d` loads a constant; only `rA != 0` adds to a register.
            Opcode::Addi if ins.ra() != 0 && state.regs.contains_key(&ins.ra()) => {
                let delta = state.regs[&ins.ra()].wrapping_add(ins.simm());
                state.regs.insert(ins.rd(), delta);
            }
            Opcode::Stw if ins.ra() == 1 => {
                match from_link(&state, ins.rs()) {
                    Some(delta) => state.slots.insert(ins.simm(), delta),
                    None => state.slots.remove(&ins.simm()),
                };
            }
            Opcode::Lwz if ins.ra() == 1 && ins.rd() != 1 && state.slots.contains_key(&ins.simm()) => {
                state.regs.insert(ins.rd(), state.slots[&ins.simm()]);
            }
            _ => {
                state.regs.retain(|&reg, _| !writes_gpr(ins, reg));
                if writes_gpr(ins, 1) {
                    state.slots.clear();
                }
            }
        }
        let has_target = |delta: Option<i32>| delta.filter(|&d| d != 0);
        match ins.opcode() {
            Opcode::Bclr if !ins.lk() => lr_deltas.extend(has_target(state.lr)),
            // Delta 0 is kept: on that path the `bctr` resumes at the return address itself.
            Opcode::Bcctr if !ins.lk() => match state.ctr {
                Some(delta) => _ = ctr_sites.entry(pc).or_default().insert(delta),
                None => _ = other_ctr.insert(pc),
            },
            _ => {}
        }
        if is_call(ins) {
            state.lr = None;
            state.ctr = None;
        } else if ins.opcode() == Opcode::Bc && ins.bo() & 0x04 == 0 {
            state.ctr = None; // bdnz and friends decrement CTR
        }
        match flow(ins, pc, false) {
            Flow::Next | Flow::Call(_) | Flow::ConditionalExit => worklist.push((pc + 4, state)),
            Flow::Conditional(target) => {
                if near(target) {
                    worklist.push((target, state.clone()));
                }
                worklist.push((pc + 4, state));
            }
            Flow::Jump(target) if near(target) => worklist.push((target, state)),
            Flow::Jump(_) | Flow::Table | Flow::Exit => {}
        }
    }
    ctr_sites.retain(|pc, deltas| !other_ctr.contains(pc) && deltas.iter().any(|&d| d != 0));
    (lr_deltas, ctr_sites)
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
            let table = match_jump_table(program, section, &words, i)
                .or_else(|| match_relative_jump_table(program, section, &words, i));
            if let Some(table) = table {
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

/// Recognizes GCC's position-independent switch tables, whose words are offsets from the
/// table: `lwz rB, got(r30); slwi; lwzx rX, rB, rI; add rT, rX, rB; mtctr rT; bctr`. The
/// table address is read from the GOT slot, so this only applies to code with a known PIC
/// base (`Program::pic_bases`).
fn match_relative_jump_table(program: &Program, section: &Section, words: &[u32], bctr: usize) -> Option<JumpTable> {
    let back = |from: usize, limit: usize| (from.saturating_sub(limit)..from).rev().map(|j| (j, Ins(words[j])));
    let (mtctr_at, target_reg) = back(bctr, 2).find(|(_, i)| is_mtctr(*i)).map(|(j, i)| (j, i.rs()))?;
    let (add_at, add) = back(mtctr_at, 1).find(|(_, i)| i.opcode() == Opcode::Add && i.rd() == target_reg)?;
    let (load_at, load) =
        back(add_at, 2).find(|(_, i)| i.opcode() == Opcode::Lwzx && (i.rd() == add.ra() || i.rd() == add.rb()))?;
    let base_reg = if load.rd() == add.ra() { add.rb() } else { add.ra() };
    if load.ra() != base_reg && load.rb() != base_reg {
        return None;
    }
    // The base comes from a GOT slot: `lwz rB, d(rPIC)` with nothing writing rB after it.
    let (got_at, got_load) = (load_at.saturating_sub(32)..load_at)
        .rev()
        .map(|j| (j, Ins(words[j])))
        .take_while(|(_, i)| !matches!(flow(*i, 0, false), Flow::Jump(_) | Flow::Exit))
        .find(|(_, i)| writes_gpr(*i, base_reg))?;
    if got_load.opcode() != Opcode::Lwz || got_load.rd() != base_reg {
        return None;
    }
    let at = section.address + got_at as u32 * 4;
    let pic = program.pic_bases.iter().find(|p| p.code.contains(&at) && p.reg == got_load.ra())?;
    let slot = pic.value.wrapping_add(got_load.simm() as u32);
    if !pic.got.contains(&slot) {
        return None;
    }
    let table = program.word(slot)?;
    // Only a compare of the index itself bounds the table; any other leaves it unbounded.
    let index_reg = if load.ra() == base_reg { load.rb() } else { load.ra() };
    let count = back(load_at, 16)
        .find(|(_, i)| i.opcode() == Opcode::Cmpli)
        .filter(|&(j, _)| compares_index(words, j, load_at, index_reg))
        .map(|(j, _)| bound_count(words, j, load_at));
    let target = |k: u32| {
        let t = table.wrapping_add(program.word(table.wrapping_add(k * 4))?);
        (t.is_multiple_of(4) && section.contains(t)).then_some(t)
    };
    let targets: Vec<u32> = match count {
        Some(n) => (0..n as u32).map(target).collect::<Option<_>>()?,
        // Without a bound, the table ends where the next object the GOT refers to starts.
        None => {
            let next = (pic.got.start..pic.got.end)
                .step_by(4)
                .filter_map(|slot| program.word(slot))
                .filter(|&object| object > table)
                .min()?;
            (0..((next - table) / 4).min(256)).map_while(target).collect()
        }
    };
    (!targets.is_empty()).then_some(JumpTable { table, targets })
}

/// Whether the `cmplwi` at `cmp_at` compares the register `index` holds at `load_at`:
/// `index` is the compared register, or a copy (`mr`) or shift (`slwi` and other
/// `rlwinm`s) of it, with no other write to any of them in between.
fn compares_index(words: &[u32], cmp_at: usize, load_at: usize, index: u32) -> bool {
    let compared = Ins(words[cmp_at]).ra();
    let (mut reg, mut at) = (index, load_at);
    loop {
        let Some(def) = (cmp_at + 1..at).rev().find(|&j| writes_gpr(Ins(words[j]), reg)) else {
            return reg == compared;
        };
        let ins = Ins(words[def]);
        reg = match ins.opcode() {
            Opcode::Rlwinm if ins.ra() == reg => ins.rs(),
            Opcode::Or if ins.ra() == reg && ins.rs() == ins.rb() => ins.rs(),
            _ => return false,
        };
        at = def;
    }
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
    constant_definition(words, at, reg, depth).map(|(value, _)| value)
}

/// `constant_value`, plus the index of the earliest instruction that went into the value.
fn constant_definition(words: &[u32], at: usize, reg: u32, depth: u32) -> Option<(u32, usize)> {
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
        let from = |r: u32| constant_definition(words, j, r, depth + 1);
        // `addi`/`addis` read literal zero from r0.
        let source = |r: u32| if r == 0 { Some((0, j)) } else { from(r) };
        let (value, first) = match ins.opcode() {
            Opcode::Addis if ins.rd() == reg => source(ins.ra()).map(|(v, f)| (v.wrapping_add(ins.uimm() << 16), f)),
            Opcode::Addi if ins.rd() == reg => source(ins.ra()).map(|(v, f)| (v.wrapping_add(ins.simm() as u32), f)),
            Opcode::Ori if ins.ra() == reg => from(ins.rs()).map(|(v, f)| (v | ins.uimm(), f)),
            Opcode::Or if ins.ra() == reg && ins.rs() == ins.rb() => from(ins.rs()),
            _ => None,
        }?;
        return Some((value, first.min(j)));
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

    fn lifted(program: &Program, analysis: &Analysis, start: u32) -> String {
        let f = analysis.functions.iter().find(|f| f.start == start).unwrap();
        crate::codegen::lift_function(program, analysis, &analysis.function_starts(), f)
    }

    #[test]
    fn constant_lr_returns_jump_to_their_target() {
        // f: b hook; nop; nop | resume: li r3, 1; blr ... hook: lis r12, 0x8000;
        // ori r12, r12, 0x400C; mtlr r12; blr -- the hook "returns" into f's tail.
        let mut text = vec![0x4800_0020, 0x6000_0000, 0x6000_0000, 0x3860_0001, BLR];
        text.resize(8, 0);
        text.extend([0x3D80_8000, 0x618C_400C, 0x7D88_03A6, BLR]);
        let program = program(&text, &[]);
        let analysis = analyze(&program);
        assert_eq!(analysis.return_jumps, BTreeMap::from([(TEXT + 0x2C, TEXT + 0xC)]));
        assert!(analysis.function_starts().is_superset(&BTreeSet::from([TEXT, TEXT + 0xC, TEXT + 0x20])));
        let hook = lifted(&program, &analysis, TEXT + 0x20);
        assert!(hook.contains("REDSHELL_MUSTTAIL return fn_8000400C(ctx, mem);  // 8000402C:"), "{hook}");
        assert!(analysis.return_offsets.is_empty());
    }

    #[test]
    fn calls_to_lr_adjusting_hooks_resume_past_the_call() {
        // caller: bl hook; li r3, 1; li r3, 2 | resume: li r3, 3; blr
        // hook: mflr r12; cmpwi r3, 0; beq +8; addi r12, r12, 8; mtlr r12; blr
        let mut text = vec![0x4800_0041, 0x3860_0001, 0x3860_0002, 0x3860_0003, BLR];
        text.resize(16, 0);
        text.extend([0x7D88_02A6, 0x2C03_0000, 0x4182_0008, 0x398C_0008, 0x7D88_03A6, BLR]);
        // other: bl hook; blr | next: li r3, 4; blr -- the resume address lies past other's end.
        let other = TEXT + text.len() as u32 * 4;
        text.extend([0x4BFF_FFE9, BLR, 0x3860_0004, BLR]);
        let mut program = program(&text, &[]);
        program.functions.insert(other + 8, crate::program::FunctionSymbol { name: "next".into(), size: None });
        let analysis = analyze(&program);
        assert_eq!(analysis.return_offsets, BTreeMap::from([(TEXT + 0x40, BTreeSet::from([8]))]));
        let caller = &analysis.functions[0];
        assert!(caller.labels.contains(&(TEXT + 0xC)) && caller.instructions.contains(&(TEXT + 0xC)));
        let code = lifted(&program, &analysis, TEXT);
        assert!(
            code.contains(
                "fn_80004040(ctx, mem); if (ctx.lr != 0x80004004u) { if (ctx.lr == 0x8000400Cu) goto L_8000400C; \
                 REDSHELL_MUSTTAIL return lookup(ctx.lr)(ctx, mem); }"
            ),
            "{code}"
        );
        // From `other`, the resume address is another function, reached by a tail call.
        assert!(analysis.function_starts().contains(&(other + 0xC)));
        let code = lifted(&program, &analysis, other);
        assert!(
            code.contains("if (ctx.lr == 0x80004064u) { REDSHELL_MUSTTAIL return fn_80004064(ctx, mem); }"),
            "{code}"
        );
        // Calls to ordinary functions stay plain.
        assert!(!lifted(&program, &analysis, TEXT + 0x40).contains("lookup"));
    }

    #[test]
    fn return_addresses_spilled_to_the_stack_are_followed() {
        // caller: bl hook; ...; hook: stwu r1, -32(r1); mflr r0; stw r0, 36(r1); bl leaf;
        // lwz r12, 36(r1); addi r12, r12, 0x10; mtlr r12; addi r1, r1, 32; blr | leaf: blr
        let mut text = vec![0x4800_0021, BLR, BLR, BLR, BLR, 0x3860_0001, BLR, 0];
        text.extend([0x9421_FFE0, 0x7C08_02A6, 0x9001_0024, 0x4800_0019]);
        text.extend([0x8181_0024, 0x398C_0010, 0x7D88_03A6, 0x3821_0020, BLR, BLR]);
        let analysis = analyze(&program(&text, &[]));
        assert_eq!(analysis.return_offsets, BTreeMap::from([(TEXT + 0x20, BTreeSet::from([0x10]))]));
        // A store from another register replaces the slot's contents.
        let mut text = text.clone();
        text[10] = 0x9061_0024; // stw r3, 36(r1)
        assert!(analyze(&program(&text, &[])).return_offsets.is_empty());
    }

    #[test]
    fn hooks_called_with_bl_that_branch_into_their_caller_return_there() {
        // f (symbol, 0x18 bytes): bl hook; li r3, 1 | resume: li r3, 2; blr ...
        // hook: li r4, 9; b f+0x8 -- the console continues f at the resume address.
        let mut text = vec![0x4800_0021, 0x3860_0001, 0x3860_0002, BLR, 0, 0];
        text.resize(8, 0);
        text.extend([0x3880_0009, 0x4BFF_FFE4]);
        let mut program = program(&text, &[]);
        program.functions.insert(TEXT, crate::program::FunctionSymbol { name: "f".into(), size: Some(0x18) });
        let analysis = analyze(&program);
        assert_eq!(analysis.branch_returns, BTreeMap::from([(TEXT + 0x24, TEXT + 8)]));
        assert_eq!(analysis.return_targets, BTreeMap::from([(TEXT + 0x20, BTreeSet::from([TEXT + 8]))]));
        // A plain `b` keeps LR, so the hook reports where to resume without touching it.
        let hook = lifted(&program, &analysis, TEXT + 0x20);
        assert!(hook.contains("ctx.branch_return = 0x80004008u; return;  // 80004024:"), "{hook}");
        assert!(!hook.contains("ctx.lr ="), "{hook}");
        let caller = lifted(&program, &analysis, TEXT);
        assert!(
            caller.contains(
                "ctx.lr = 0x80004004u; fn_80004020(ctx, mem); if (ctx.branch_return != 0) { \
                 const uint32_t target = ctx.branch_return; ctx.branch_return = 0; if (target == 0x80004008u) { \
                 REDSHELL_MUSTTAIL return fn_80004008(ctx, mem); } REDSHELL_MUSTTAIL return lookup(target)(ctx, mem); }"
            ),
            "{caller}"
        );
        assert!(!caller.contains("ctx.lr != "), "{caller}");
        // A hook that is also reached by a plain branch keeps its tail jump.
        let mut text = text.clone();
        text[5] = 0x4800_000C; // b hook (from f's padding, which is unreachable but still a reference)
        let analysis = analyze(&program_with(&text, "f", 0x18));
        assert!(analysis.branch_returns.is_empty());
    }

    fn program_with(text: &[u32], name: &str, size: u32) -> Program {
        let mut program = program(text, &[]);
        program.functions.insert(TEXT, crate::program::FunctionSymbol { name: name.into(), size: Some(size) });
        program
    }

    #[test]
    fn return_offsets_accumulate_across_adds() {
        let offsets = |hook: &[u32]| {
            // caller: bl hook; li r3, 1..; blr | hook at +0x40
            let mut text = vec![0x4800_0041, 0x3860_0001, 0x3860_0002, 0x3860_0003, 0x3860_0004, 0x3860_0005, BLR];
            text.resize(16, 0);
            text.extend(hook);
            analyze(&program(&text, &[])).return_offsets.remove(&(TEXT + 0x40)).unwrap_or_default()
        };
        // mflr r12; addi r12, r12, 4; addi r12, r12, 8; mtlr r12; blr
        assert_eq!(offsets(&[0x7D88_02A6, 0x398C_0004, 0x398C_0008, 0x7D88_03A6, BLR]), BTreeSet::from([12]));
        // mflr r11; addi r12, r11, 8; mtlr r12; blr -- the sum moves to another register.
        assert_eq!(offsets(&[0x7D68_02A6, 0x398B_0008, 0x7D88_03A6, BLR]), BTreeSet::from([8]));
        // mflr r12; addi r12, r12, 4; cmpwi r3, 0; beq +8; addi r12, r12, 8; mtlr r12; blr
        let skipped = [0x7D88_02A6, 0x398C_0004, 0x2C03_0000, 0x4182_0008, 0x398C_0008, 0x7D88_03A6, BLR];
        assert_eq!(offsets(&skipped), BTreeSet::from([4, 12]));
    }

    #[test]
    fn constant_lr_blr_reached_by_another_branch_is_not_a_return_jump() {
        // As in constant_lr_returns_jump_to_their_target, but f's `beq` lands on the hook's
        // `blr`, which it would reach with its own LR.
        let mut text = vec![0x4800_0020, 0x4182_0028, 0x6000_0000, 0x3860_0001, BLR];
        text.resize(8, 0);
        text.extend([0x3D80_8000, 0x618C_400C, 0x7D88_03A6, BLR]);
        assert!(analyze(&program(&text, &[])).return_jumps.is_empty());
        // A branch to the `mtlr` itself still loads LR first.
        text[1] = 0x4182_0024;
        assert_eq!(analyze(&program(&text, &[])).return_jumps, BTreeMap::from([(TEXT + 0x2C, TEXT + 0xC)]));
    }

    #[test]
    fn ordinary_prologues_do_not_adjust_the_return_address() {
        // f: mflr r0; li r0, 8 (addi r0, 0, 8); stw r0, 4(r1); mtlr r0; blr, called by g.
        // h: lis r3, 0x8000; mtlr r4; blr -- LR is not the constant register.
        let text =
            [0x4800_0009, BLR, 0x7C08_02A6, 0x3800_0008, 0x9001_0004, 0x7C08_03A6, BLR, 0x3C60_8000, 0x7C88_03A6, BLR];
        let analysis = analyze(&program(&text, &[]));
        assert!(analysis.return_offsets.is_empty() && analysis.return_jumps.is_empty());
    }

    #[test]
    fn hooks_that_jump_back_through_ctr_resume_their_caller() {
        // WWFC's GT2/QR2 security hooks, installed with `lis/ori; mtctr; bctrl`.
        // caller: lis r12, 0x8000; ori r12, r12, 0x4040; mtctr r12; bctrl | li r3, 1; blr | resume: li r3, 2; blr
        let mut text = vec![0x3D80_8000, 0x618C_4040, 0x7D89_03A6, 0x4E80_0421, 0x3860_0001, BLR, 0x3860_0002, BLR];
        text.resize(16, 0);
        // hook: cmpwi r3, 0; bnelr; mflr r12; addi r12, r12, 8; mtctr r12; bctr
        text.extend([0x2C03_0000, 0x4C82_0020, 0x7D88_02A6, 0x398C_0008, 0x7D89_03A6, 0x4E80_0420]);
        text.resize(24, 0);
        // hook2: cmpwi r3, 0; bgt +0xC; li r3, 7; b caller+0x1C | mflr r12; subi r12, r12, 0x14; mtctr r12; bctr
        text.extend([0x2C03_0000, 0x4181_000C, 0x3860_0007, 0x4BFF_FFB0]);
        text.extend([0x7D88_02A6, 0x398C_FFEC, 0x7D89_03A6, 0x4E80_0420]);
        // caller2: li r4, 9 (resume, before the call); lis r11; ori r11, r11, 0x4060; mtctr r11; bctrl; blr
        text.extend([0x3880_0009, 0x3D60_8000, 0x616B_4060, 0x7D69_03A6, 0x4E80_0421, BLR]);
        let mut program = program(&text, &[]);
        for (at, name) in [(TEXT, "caller"), (TEXT + 0x40, "hook"), (TEXT + 0x60, "hook2"), (TEXT + 0x80, "caller2")] {
            program.functions.insert(at, crate::program::FunctionSymbol { name: name.into(), size: None });
        }
        let analysis = analyze(&program);
        assert_eq!(analysis.ctr_calls, BTreeMap::from([(TEXT + 0xC, TEXT + 0x40), (TEXT + 0x90, TEXT + 0x60)]));
        assert_eq!(
            analysis.ctr_return_offsets,
            BTreeMap::from([(TEXT + 0x40, BTreeSet::from([8])), (TEXT + 0x60, BTreeSet::from([-0x14]))])
        );
        assert_eq!(
            analysis.ctr_return_sites,
            BTreeMap::from([(TEXT + 0x54, BTreeSet::from([8])), (TEXT + 0x7C, BTreeSet::from([-0x14]))])
        );
        assert!(analysis.return_offsets.is_empty());
        assert_eq!(analysis.stats.indirect_jumps, 0);
        assert!(analysis.functions[0].labels.contains(&(TEXT + 0x18)));
        assert!(analysis.unsupported.is_empty() && analysis.bad_targets.is_empty());

        // The hook hands CTR to its caller and leaves LR alone.
        let hook = lifted(&program, &analysis, TEXT + 0x40);
        assert!(hook.contains("ctx.branch_return = ctx.ctr; return;  // 80004054:"), "{hook}");
        assert!(!hook.contains("ctx.lr ="), "{hook}");
        let caller = lifted(&program, &analysis, TEXT);
        assert!(
            caller.contains(
                "ctx.lr = 0x80004010u; fn_80004040(ctx, mem); if (ctx.branch_return != 0) { const uint32_t target = \
                 ctx.branch_return; ctx.branch_return = 0; if (target == 0x80004018u) goto L_80004018; \
                 REDSHELL_MUSTTAIL return lookup(target)(ctx, mem); }  // 8000400C:"
            ),
            "{caller}"
        );
        let caller2 = lifted(&program, &analysis, TEXT + 0x80);
        assert!(caller2.contains("if (target == 0x80004080u) goto L_80004080;"), "{caller2}");

        // LR is no return address after a call (WWFC's SDK stubs: `bl $+4; mflr r12; ...; bctr`).
        let mut stub = text.clone();
        stub[16] = 0x4800_0005;
        let analysis = analyze(&program_with_symbols(&stub, &program));
        assert!(!analysis.ctr_return_sites.contains_key(&(TEXT + 0x54)));
        // A hook also reached by a plain branch may not have been called; its `bctr` stays a jump.
        let mut jumped = text.clone();
        jumped[7] = 0x4800_0024; // caller's last `blr` becomes `b hook`
        let analysis = analyze(&program_with_symbols(&jumped, &program));
        assert!(!analysis.ctr_return_sites.contains_key(&(TEXT + 0x54)));
    }

    fn program_with_symbols(text: &[u32], like: &Program) -> Program {
        let mut p = program(text, &[]);
        p.functions = like.functions.clone();
        p
    }

    #[test]
    fn constant_bctrl_after_a_call_or_into_data_is_not_a_direct_call() {
        // lis r12, 0x8000; ori r12, r12, 0x4010; mtctr r12; bl leaf; bctrl | leaf: blr
        let text = [0x3D80_8000, 0x618C_4014, 0x7D89_03A6, 0x4800_000D, 0x4E80_0421, BLR, BLR];
        assert!(analyze(&program(&text, &[])).ctr_calls.is_empty());
        // lis r12, 0x8010; mtctr r12; bctrl: the target is data.
        assert!(analyze(&program(&[0x3D80_8010, 0x7D89_03A6, 0x4E80_0421, BLR], &[0])).ctr_calls.is_empty());
    }

    #[test]
    fn constant_bctrl_reached_past_its_constant_is_not_a_direct_call() {
        // f: beq g+8 (onto the mtctr) | g: lis r12, 0x8000; ori r12, r12, 0x4018; mtctr r12; bctrl; blr
        // | callee: blr -- the beq reaches the bctrl with f's own r12.
        let text = [0x4182_000C, 0x3D80_8000, 0x618C_4018, 0x7D89_03A6, 0x4E80_0421, BLR, BLR];
        assert!(analyze(&program(&text, &[])).ctr_calls.is_empty());
        // Landing between the lis and the ori leaves the high half to the branch's path.
        let mut between = text;
        between[0] = 0x4182_0008;
        assert!(analyze(&program(&between, &[])).ctr_calls.is_empty());
        // A branch to the lis itself builds the whole constant first.
        let mut onto_lis = text;
        onto_lis[0] = 0x4182_0004;
        assert_eq!(analyze(&program(&onto_lis, &[])).ctr_calls, BTreeMap::from([(TEXT + 0x10, TEXT + 0x18)]));
    }

    #[test]
    fn a_bctr_also_reached_with_another_ctr_is_no_continuation() {
        // caller: bl hook; li r3, 1; blr; li r3, 2; blr
        // hook: cmpwi r3, 0; beq +0x10; mflr r12; addi r12, r12, 8; b +8 | lwz r12, 0(r4)
        // | mtctr r12; bctr -- one path jumps back past the call, the other through a pointer.
        let mut text = vec![0x4800_0021, 0x3860_0001, BLR, 0x3860_0002, BLR];
        text.resize(8, 0);
        let hook = [0x2C03_0000, 0x4182_0010, 0x7D88_02A6, 0x398C_0008, 0x4800_0008, 0x8184_0000];
        text.extend(hook);
        text.extend([0x7D89_03A6, 0x4E80_0420]);
        let analysis = analyze(&program(&text, &[]));
        assert!(analysis.ctr_return_sites.is_empty(), "{:x?}", analysis.ctr_return_sites);
        assert!(analysis.ctr_return_offsets.is_empty(), "{:x?}", analysis.ctr_return_offsets);
        assert!(lifted(&program(&text, &[]), &analysis, TEXT + 0x20).contains("lookup(ctx.ctr)"));
        // With the pointer load gone, both paths carry the return address.
        let mut both = text.clone();
        both[13] = 0x7D88_02A6; // mflr r12
        let analysis = analyze(&program(&both, &[]));
        assert_eq!(analysis.ctr_return_sites, BTreeMap::from([(TEXT + 0x3C, BTreeSet::from([0, 8]))]));
    }

    #[test]
    fn finds_position_independent_relative_jump_tables() {
        // cmplwi r3, 1; bgt +0x24; lwz r9, -0x8000(r30); slwi r3, r3, 2; lwzx r10, r9, r3;
        // add r10, r10, r9; mtctr r10; bctr | case0: li r3, 100; blr | case1: li r3, 200; blr
        let text = [
            0x2803_0001,
            0x4181_0024,
            0x813E_8000,
            0x5463_103A,
            0x7D49_182E,
            0x7D4A_4A14,
            0x7D49_03A6,
            0x4E80_0420,
            0x3860_0064,
            BLR,
            0x3860_00C8,
            BLR,
        ];
        // GOT: {table, next object}; the table holds case offsets from itself, then other data.
        const GOT: u32 = 0x8010_0000;
        let table = GOT + 0x10;
        let offset = |case: u32| case.wrapping_sub(table);
        let data = [table, table + 8, 0, 0, offset(TEXT + 0x20), offset(TEXT + 0x28), offset(TEXT + 0x28)];
        let pic = crate::program::PicBase { code: TEXT..TEXT + 0x30, reg: 30, value: GOT + 0x8000, got: GOT..GOT + 8 };
        let mut program = program(&text, &data);
        program.pic_bases.push(pic.clone());
        let analysis = analyze(&program);
        let expected = JumpTable { table, targets: vec![TEXT + 0x20, TEXT + 0x28] };
        assert_eq!(analysis.jump_tables[&(TEXT + 0x1C)], expected);
        assert_eq!((analysis.functions.len(), analysis.stats.indirect_jumps), (1, 0));

        // Without a bound, the table ends at the next object the GOT points to.
        let mut unbounded = text;
        unbounded[..2].copy_from_slice(&[0x6000_0000, 0x6000_0000]);
        let mut program_unbounded = self::program(&unbounded, &data);
        program_unbounded.pic_bases.push(pic.clone());
        assert_eq!(analyze(&program_unbounded).jump_tables[&(TEXT + 0x1C)], expected);
        // Code without a known PIC base keeps its run-time dispatch.
        let plain = analyze(&self::program(&text, &data));
        assert!(plain.jump_tables.is_empty() && plain.stats.indirect_jumps == 1);

        // A compare of another register, or of the index before it changes, bounds nothing:
        // the table again ends at the next GOT object instead of after one entry.
        let analyze_with = |text: &[u32]| {
            let mut program = self::program(text, &data);
            program.pic_bases.push(pic.clone());
            analyze(&program).jump_tables[&(TEXT + 0x1C)].clone()
        };
        let mut unrelated = text;
        unrelated[0] = 0x2804_0000; // cmplwi r4, 0
        assert_eq!(analyze_with(&unrelated), expected);
        let mut overwritten = text;
        overwritten[0] = 0x2803_0000; // cmplwi r3, 0
        overwritten[1] = 0x3863_0001; // addi r3, r3, 1
        assert_eq!(analyze_with(&overwritten), expected);
        // A copy of the index is still the index.
        let mut copied = text;
        copied[1] = 0x7C6B_1B78; // mr r11, r3
        copied[3] = 0x556B_103A; // slwi r11, r11, 2
        copied[4] = 0x7D49_582E; // lwzx r10, r9, r11
        assert_eq!(analyze_with(&copied), JumpTable { table, targets: vec![TEXT + 0x20, TEXT + 0x28] });
    }
}

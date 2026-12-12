//! An analysis image of the linked game, before the native runtime replaces any routines.
use anyhow::{ensure, Context, Result};
use object::elf::*;
use object::write::elf::{FileHeader, ProgramHeader, SectionHeader, Sym, Writer};
use object::Endianness;
use redshell_ppc::analysis::{analyze, Analysis};
use redshell_ppc::disasm::branch_target;
use redshell_ppc::manifest::Manifest;
use redshell_ppc::program::Program;
use redshell_ppc::{Ins, Opcode, Section, SectionKind};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;
use std::path::Path;

struct Block<'a> {
    section: &'a Section,
    start: u32,
    end: u32,
}

// The DOL BSS may span the initialized small-data sections. Split it at those
// boundaries, keeping the same precedence as the runtime loader.
fn blocks(program: &Program) -> Result<Vec<Block<'_>>> {
    let mut bounds = BTreeSet::new();
    for s in &program.sections {
        bounds.insert(s.address);
        bounds.insert(s.address.checked_add(s.size).context("section wraps address space")?);
    }
    let mut result = Vec::new();
    let bounds: Vec<_> = bounds.into_iter().collect();
    for pair in bounds.windows(2) {
        let (start, end) = (pair[0], pair[1]);
        let mut candidates = program.sections.iter().filter(|s| s.contains(start));
        if let Some(section) = candidates.clone().find(|s| s.kind != SectionKind::Bss).or_else(|| candidates.next()) {
            ensure!(
                section.kind == SectionKind::Bss || section.data.len() == section.size as usize,
                "bad section size"
            );
            result.push(Block { section, start, end });
        }
    }
    Ok(result)
}

fn module(section: &Section) -> &'static str {
    if section.name.starts_with("kamek.") {
        "Kamek"
    } else if section.name.starts_with("rel") {
        "StaticR"
    } else if section.name.starts_with("wwfc") {
        "WWFC"
    } else {
        "main"
    }
}

fn identifier(name: &str) -> String {
    let mut out = String::new();
    if name.is_empty() || name.starts_with(|c: char| c.is_ascii_digit()) {
        out.push('_');
    }
    for c in name.chars() {
        out.push(if c.is_ascii_alphanumeric() { c } else { '_' });
    }
    out
}

fn hook_names(program: &Program) -> BTreeMap<u32, String> {
    let mut names = BTreeMap::new();
    for &(site, ref bytes) in &program.patches {
        if bytes.len() != 4 || !program.is_code(site) {
            continue;
        }
        let Some(ins) = program.word(site).map(Ins) else { continue };
        if !matches!(ins.opcode(), Opcode::B | Opcode::Bc) {
            continue;
        }
        let target = branch_target(ins, site);
        if !program.code_section(target).is_some_and(|s| module(s) == "Kamek") {
            continue;
        }
        let owner = program
            .functions
            .range(..=site)
            .next_back()
            .filter(|(&addr, sym)| sym.size.is_some_and(|n| site - addr < n))
            .map(|(_, sym)| identifier(&sym.name))
            .unwrap_or_else(|| format!("{site:08X}"));
        names.entry(target).or_insert_with(|| format!("hook_{owner}_{target:08X}"));
    }
    names
}

fn image(program: &Program, analysis: &Analysis) -> Result<(Vec<u8>, String)> {
    let blocks = blocks(program)?;
    let section_names: Vec<_> = blocks.iter().map(|b| format!(".{}.{:08X}", b.section.name, b.start)).collect();
    let mut names = hook_names(program);
    let mut used = BTreeSet::new();
    let mut index = String::from("address\tend\tmodule\tname\tinstructions\n");
    for f in &analysis.functions {
        let section = program.code_section(f.start).context("function outside code")?;
        let name = names.entry(f.start).or_insert_with(|| {
            f.name.as_deref().map(identifier).unwrap_or_else(|| format!("{}_{:08X}", module(section), f.start))
        });
        while !used.insert(name.clone()) {
            write!(name, "_{:08X}", f.start)?;
        }
        writeln!(index, "{:08X}\t{:08X}\t{}\t{}\t{}", f.start, f.bound, module(section), name, f.instructions.len())?;
    }

    let mut bytes = Vec::new();
    let mut writer = Writer::new_single_phase(Endianness::Big, false, &mut bytes);
    writer.write_file_header(&FileHeader {
        e_type: ET_EXEC,
        e_machine: EM_PPC,
        e_entry: program.entry.into(),
        ..Default::default()
    })?;
    writer.write_program_headers_placeholder(blocks.len() as u32);
    let mut segments = Vec::new();
    let mut sections = Vec::new();
    for (block, name) in blocks.iter().zip(&section_names) {
        let s = block.section;
        let code = s.kind == SectionKind::Code;
        let bss = s.kind == SectionKind::Bss;
        let size = u64::from(block.end - block.start);
        let addr = u64::from(block.start);
        let offset = writer.write_align(4);
        if !bss {
            writer.write(&s.data[(block.start - s.address) as usize..(block.end - s.address) as usize]);
        }
        segments.push(ProgramHeader {
            p_type: PT_LOAD,
            p_flags: PF_R | if code { PF_X } else { PF_W },
            p_offset: offset,
            p_vaddr: addr,
            p_paddr: addr,
            p_filesz: if bss { 0 } else { size },
            p_memsz: size,
            p_align: 4,
        });
        let id = writer.add_section_name(name.as_bytes());
        sections.push(SectionHeader {
            sh_name: writer.section_name_offset(Some(id)),
            sh_type: if bss { SHT_NOBITS } else { SHT_PROGBITS },
            sh_flags: SHF_ALLOC | if code { SHF_EXECINSTR } else { SHF_WRITE },
            sh_addr: addr,
            sh_offset: offset,
            sh_size: size,
            sh_addralign: 4,
            ..Default::default()
        });
    }
    writer.write_null_symbol();
    for f in &analysis.functions {
        let section = blocks.partition_point(|b| b.end <= f.start);
        ensure!(
            section < blocks.len() && f.start >= blocks[section].start && f.bound <= blocks[section].end,
            "invalid function at {:#010x}",
            f.start
        );
        let id = writer.add_string(names[&f.start].as_bytes());
        writer.write_symbol(&Sym {
            section: Some(section as u32 + 1),
            st_name: writer.string_offset(Some(id)),
            st_info: STB_GLOBAL | STT_FUNC,
            st_other: STV_DEFAULT.into(),
            st_shndx: SHN_UNDEF,
            st_value: f.start.into(),
            st_size: (f.bound - f.start).into(),
        });
    }
    writer.write_strtab()?;
    writer.write_shstrtab()?;
    writer.write_null_section_header();
    for section in sections {
        writer.write_section_header(&section);
    }
    writer.write_strtab_section_header();
    writer.write_symtab_section_header(1);
    writer.write_shstrtab_section_header();
    let mut headers = Vec::new();
    writer.write_headers_to(&mut headers, &segments)?;
    drop(writer);
    bytes[..headers.len()].copy_from_slice(&headers);
    Ok((bytes, index))
}

fn switch_map(analysis: &Analysis) -> Result<String> {
    let mut out = String::from("branch\ttargets\n");
    for (site, table) in &analysis.jump_tables {
        write!(out, "{site:08X}")?;
        for target in &table.targets {
            write!(out, "\t{target:08X}")?;
        }
        out.push('\n');
    }
    Ok(out)
}

// Ghidra otherwise follows a direct tail branch into its callee, merging the
// two bodies even when both functions already have explicit boundaries.
fn tail_calls(program: &Program, analysis: &Analysis) -> Result<String> {
    let mut out = String::from("branch\ttarget\n");
    let entries = analysis.function_starts();
    for f in &analysis.functions {
        for &pc in &f.instructions {
            let ins = Ins(program.word(pc).context("missing instruction")?);
            if ins.opcode() != Opcode::B || ins.lk() || analysis.branch_returns.contains_key(&pc) {
                continue;
            }
            let target = branch_target(ins, pc);
            if target != f.start && entries.contains(&target) {
                writeln!(out, "{pc:08X}\t{target:08X}")?;
            }
        }
    }
    Ok(out)
}

pub fn export(manifest: &Path, out: &Path) -> Result<()> {
    let program = Program::load(&Manifest::load(manifest)?)?;
    let analysis = analyze(&program);
    let (bytes, index) = image(&program, &analysis)?;
    super::write_if_changed(&out.join("program.elf"), &bytes)?;
    super::write_if_changed(&out.join("functions.tsv"), index.as_bytes())?;
    super::write_if_changed(&out.join("switches.tsv"), switch_map(&analysis)?.as_bytes())?;
    super::write_if_changed(&out.join("tailcalls.tsv"), tail_calls(&program, &analysis)?.as_bytes())?;
    let mut patches = String::from("address\tbytes\n");
    for (site, data) in &program.patches {
        if program.is_code(*site) {
            writeln!(patches, "{site:08X}\t{}", data.len())?;
        }
    }
    super::write_if_changed(&out.join("patches.tsv"), patches.as_bytes())?;
    let mut globals = String::from("address\tname\n");
    for (address, name) in &program.objects {
        writeln!(globals, "{address:08X}\t{}", identifier(name))?;
    }
    super::write_if_changed(&out.join("globals.tsv"), globals.as_bytes())?;
    println!("Exported {} PowerPC functions in {}", analysis.functions.len(), out.display());
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use object::{Object, ObjectSection, ObjectSymbol};
    use redshell_ppc::analysis::JumpTable;
    use redshell_ppc::program::FunctionSymbol;

    fn section(name: &str, kind: SectionKind, address: u32, bytes: &[u8]) -> Section {
        Section { name: name.to_owned(), kind, address, size: bytes.len() as u32, data: bytes.to_vec() }
    }

    #[test]
    fn linked_elf_preserves_code_hooks_and_data_inside_bss() {
        let entry = 0x8000_4000;
        let branch = 0x4800_0100u32.to_be_bytes();
        let mut program = Program::from_sections(
            vec![
                section("text", SectionKind::Code, entry, &branch),
                section("kamek.text", SectionKind::Code, entry + 0x100, &0x4e80_0020u32.to_be_bytes()),
                Section { name: "bss".into(), address: entry + 0x200, size: 12, kind: SectionKind::Bss, data: vec![] },
                section("data", SectionKind::Data, entry + 0x204, &[1, 2, 3, 4]),
            ],
            entry,
        );
        program.functions.insert(entry, FunctionSymbol { name: "Test::start".into(), size: Some(4) });
        program.patches.push((entry, branch.to_vec()));
        let analysis = analyze(&program);
        let (bytes, index) = image(&program, &analysis).unwrap();
        let file = object::File::parse(bytes.as_slice()).unwrap();
        assert!(!file.is_little_endian() && !file.is_64());
        assert_eq!(file.architecture(), object::Architecture::PowerPc);
        assert_eq!(file.entry(), u64::from(entry));
        assert_eq!(file.section_by_name(".text.80004000").unwrap().data().unwrap(), branch);
        assert_eq!(file.section_by_name(".data.80004204").unwrap().data().unwrap(), &[1, 2, 3, 4]);
        for name in [".bss.80004200", ".bss.80004208"] {
            let block = file.section_by_name(name).unwrap();
            assert_eq!(block.size(), 4);
            assert!(block.data().unwrap().is_empty());
        }
        let hook = file.symbol_by_name("hook_Test__start_80004100").unwrap();
        assert_eq!(hook.address(), 0x80004100);
        assert_eq!(hook.size(), 4);
        assert_eq!(hook.kind(), object::SymbolKind::Text);
        assert!(index.contains("80004100\t80004104\tKamek\thook_Test__start_80004100\t1"));
        assert_eq!(tail_calls(&program, &analysis).unwrap(), "branch\ttarget\n80004000\t80004100\n");
    }

    #[test]
    fn switch_cases_keep_order_and_duplicate_destinations() {
        let mut analysis = Analysis::default();
        analysis.jump_tables.insert(0x100, JumpTable { table: 0x200, targets: vec![0x120, 0x110, 0x120] });
        assert_eq!(switch_map(&analysis).unwrap(), "branch\ttargets\n00000100\t00000120\t00000110\t00000120\n");
    }

    #[test]
    fn invalid_section_sizes_are_rejected() {
        let mut data = section("data", SectionKind::Data, 0x8000_0000, &[1, 2, 3, 4]);
        data.size = 8;
        assert!(blocks(&Program::from_sections(vec![data.clone()], 0)).is_err());
        data.address = u32::MAX - 3;
        data.size = 4;
        assert!(blocks(&Program::from_sections(vec![data], 0)).is_err());
    }
}

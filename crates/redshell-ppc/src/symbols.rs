//! Loader for decomp-toolkit (dtk) `symbols.txt` files.
//!
//! Lines look like `name = .text:0x80004000; // type:function size:0x40 scope:global`.

use crate::{Error, Result};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SymbolKind {
    Function,
    Object,
    Label,
    Unknown,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Symbol {
    pub name: String,
    pub section: String,
    pub address: u32,
    pub kind: SymbolKind,
    pub size: Option<u32>,
}

pub fn parse_symbols(text: &str) -> Result<Vec<Symbol>> {
    let mut symbols = Vec::new();
    for (line_no, raw_line) in text.lines().enumerate() {
        let line = raw_line.trim();
        if line.is_empty() || line.starts_with("//") || line.starts_with('#') {
            continue;
        }
        let bad = || Error::Format(format!("symbols line {}: cannot parse `{line}`", line_no + 1));
        let (name, rest) = line.split_once('=').ok_or_else(bad)?;
        let (location, attributes) = match rest.split_once("//") {
            Some((loc, attrs)) => (loc, attrs),
            None => (rest, ""),
        };
        let location = location.trim().trim_end_matches(';').trim();
        let (section, address) = match location.rsplit_once(':') {
            Some((section, address)) => (section.trim(), address.trim()),
            None => ("", location),
        };
        let address = parse_u32(address).ok_or_else(bad)?;
        let mut kind = SymbolKind::Unknown;
        let mut size = None;
        for attribute in attributes.split_whitespace() {
            match attribute.split_once(':') {
                Some(("type", "function")) => kind = SymbolKind::Function,
                Some(("type", "object")) => kind = SymbolKind::Object,
                Some(("type", "label")) => kind = SymbolKind::Label,
                Some(("size", value)) => size = parse_u32(value),
                _ => {}
            }
        }
        symbols.push(Symbol { name: name.trim().to_string(), section: section.to_string(), address, kind, size });
    }
    Ok(symbols)
}

pub fn parse_u32(text: &str) -> Option<u32> {
    let text = text.trim();
    match text.strip_prefix("0x").or_else(|| text.strip_prefix("0X")) {
        Some(hex) => u32::from_str_radix(hex, 16).ok(),
        None => text.parse().ok(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_dtk_symbol_lines() {
        let text = "\
// comment
__start = .init:0x80003154; // type:function size:0x110 scope:global
lbl_80385F40 = .data:0x80385F40; // type:object size:0x24
jumptable_80001000 = .data:0x80001000; // type:object size:0x20 scope:local
_SDA_BASE_ = :0x80388E60; // type:label scope:global
";
        let symbols = parse_symbols(text).unwrap();
        assert_eq!(symbols.len(), 4);
        assert_eq!(symbols[0].name, "__start");
        assert_eq!(symbols[0].section, ".init");
        assert_eq!(symbols[0].address, 0x80003154);
        assert_eq!(symbols[0].kind, SymbolKind::Function);
        assert_eq!(symbols[0].size, Some(0x110));
        assert_eq!(symbols[1].kind, SymbolKind::Object);
        assert_eq!(symbols[3].kind, SymbolKind::Label);
        assert_eq!(symbols[3].section, "");
    }

    #[test]
    fn reports_bad_lines() {
        assert!(parse_symbols("garbage line").is_err());
        assert!(parse_symbols("x = .text:0xZZ;").is_err());
    }
}

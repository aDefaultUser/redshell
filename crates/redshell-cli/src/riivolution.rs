//! The code side of a Riivolution XML: `<memory>` patches of the selected options, and
//! the Kamek module its loader would read (files and folders are the runtime's job).

use anyhow::{anyhow, bail, Context, Result};
use redshell_ppc::manifest::{parse_hex_bytes, Patch};
use redshell_ppc::symbols::parse_u32;
use std::path::{Path, PathBuf};

/// An XML element with its attributes and child elements; text content is ignored.
#[derive(Debug, Clone, Default, PartialEq, Eq)]
pub struct Element {
    pub name: String,
    pub attributes: Vec<(String, String)>,
    pub children: Vec<Element>,
}

impl Element {
    pub fn attr(&self, name: &str) -> Option<&str> {
        self.attributes.iter().find(|(key, _)| key == name).map(|(_, value)| value.as_str())
    }

    pub fn children_named<'a>(&'a self, name: &'a str) -> impl Iterator<Item = &'a Element> + 'a {
        self.children.iter().filter(move |child| child.name == name)
    }
}

fn unescape(text: &str) -> String {
    text.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&apos;", "'").replace("&amp;", "&")
}

/// Parses the element structure of an XML document: tags, attributes, comments and
/// declarations. Enough for Riivolution files, which carry everything in attributes.
pub fn parse_xml(text: &str) -> Result<Element> {
    let mut stack = vec![Element::default()];
    let mut rest = text;
    while let Some(start) = rest.find('<') {
        rest = &rest[start..];
        let skip = |rest: &str, close: &str| rest.find(close).map(|end| end + close.len());
        if rest.starts_with("<!--") || rest.starts_with("<?") || rest.starts_with("<!") {
            let close = if rest.starts_with("<!--") { "-->" } else { ">" };
            rest = &rest[skip(rest, close).ok_or_else(|| anyhow!("unterminated comment or declaration"))?..];
            continue;
        }
        // The tag ends at the first `>` outside a quoted attribute value.
        let mut quote = None;
        let end = rest
            .char_indices()
            .find(|&(_, c)| match quote {
                Some(q) if c == q => {
                    quote = None;
                    false
                }
                Some(_) => false,
                None if c == '"' || c == '\'' => {
                    quote = Some(c);
                    false
                }
                None => c == '>',
            })
            .map(|(i, _)| i)
            .ok_or_else(|| anyhow!("unterminated tag"))?;
        let tag = &rest[1..end];
        rest = &rest[end + 1..];
        if let Some(name) = tag.strip_prefix('/') {
            let element = stack.pop().filter(|_| !stack.is_empty()).ok_or_else(|| anyhow!("unexpected </{name}>"))?;
            if element.name != name.trim() {
                bail!("<{}> is closed by </{}>", element.name, name.trim());
            }
            stack.last_mut().unwrap().children.push(element);
            continue;
        }
        let self_closing = tag.ends_with('/');
        let tag = tag.trim_end_matches('/').trim();
        let name_end = tag.find(char::is_whitespace).unwrap_or(tag.len());
        let mut element = Element { name: tag[..name_end].to_string(), ..Element::default() };
        let mut attrs = tag[name_end..].trim_start();
        while !attrs.is_empty() {
            let (key, value) = attrs.split_once('=').ok_or_else(|| anyhow!("malformed attribute in <{tag}>"))?;
            let value = value.trim_start();
            let q = value.chars().next().filter(|c| *c == '"' || *c == '\'');
            let q = q.ok_or_else(|| anyhow!("unquoted attribute in <{tag}>"))?;
            let close = value[1..].find(q).ok_or_else(|| anyhow!("unterminated attribute in <{tag}>"))? + 1;
            element.attributes.push((key.trim().to_string(), unescape(&value[1..close])));
            attrs = value[close + 1..].trim_start();
        }
        if self_closing {
            stack.last_mut().unwrap().children.push(element);
        } else {
            stack.push(element);
        }
    }
    if stack.len() != 1 {
        bail!("<{}> is never closed", stack.last().unwrap().name);
    }
    stack.pop().unwrap().children.into_iter().next().ok_or_else(|| anyhow!("no root element"))
}

/// `Option=Choice` selections; an empty choice disables the option.
pub fn parse_choice(text: &str) -> Result<(String, String), String> {
    text.split_once('=')
        .map(|(option, choice)| (option.trim().to_string(), choice.trim().to_string()))
        .ok_or_else(|| format!("expected OPTION=CHOICE, got `{text}`"))
}

fn options(root: &Element) -> impl Iterator<Item = &Element> {
    root.children_named("options").flat_map(|o| o.children_named("section")).flat_map(|s| s.children_named("option"))
}

/// Selections used when none are given: a mod pack's `Pack` option enabled, as Retro
/// Rewind and other Pulsar packs name the option that loads them.
pub fn default_choices(root: &Element) -> Vec<(String, String)> {
    let pack = options(root).find(|o| o.attr("name").is_some_and(|n| n.eq_ignore_ascii_case("Pack")));
    let choice = pack.and_then(|o| o.children_named("choice").next()).and_then(|c| c.attr("name"));
    choice.map(|c| vec![("Pack".to_string(), c.to_string())]).unwrap_or_default()
}

/// Patch ids of the selected choices, in option order. Options not in `choices` use
/// their `default` attribute (1-based; 0 or absent means disabled).
pub fn active_patches(root: &Element, choices: &[(String, String)]) -> Result<Vec<String>> {
    let mut ids = Vec::new();
    for option in options(root) {
        let name = option.attr("name").unwrap_or_default();
        let list: Vec<&Element> = option.children_named("choice").collect();
        let selected = match choices.iter().find(|(o, _)| o.eq_ignore_ascii_case(name)) {
            Some((_, choice)) if choice.is_empty() => None,
            Some((_, choice)) => Some(
                *list
                    .iter()
                    .find(|c| c.attr("name").is_some_and(|n| n.eq_ignore_ascii_case(choice)))
                    .ok_or_else(|| anyhow!("option `{name}` has no choice `{choice}`"))?,
            ),
            None => {
                let default = option.attr("default").and_then(|d| d.parse::<usize>().ok()).unwrap_or(0);
                default.checked_sub(1).and_then(|i| list.get(i).copied())
            }
        };
        for patch in selected.into_iter().flat_map(|c| c.children_named("patch")) {
            ids.extend(patch.attr("id").map(str::to_string));
        }
    }
    for (option, _) in choices {
        if !options(root).any(|o| o.attr("name").is_some_and(|n| n.eq_ignore_ascii_case(option))) {
            bail!("the Riivolution XML has no option `{option}`");
        }
    }
    Ok(ids)
}

/// A host path for an SD-card path such as "/RetroRewind6/Binaries/Code.pul", matching
/// each component case-insensitively the way the console's FAT driver does. Paths that
/// climb out of `root` (`..`, `\` separators) or pass through symlinks resolve to nothing.
pub fn resolve_external(root: &Path, external: &str) -> Option<PathBuf> {
    let not_symlink = |path: &Path| std::fs::symlink_metadata(path).is_ok_and(|m| !m.file_type().is_symlink());
    let mut path = root.to_path_buf();
    for part in external.split('/').filter(|p| !p.is_empty() && *p != ".") {
        if part == ".." || part.contains('\\') {
            return None;
        }
        let exact = path.join(part);
        path = if not_symlink(&exact) {
            exact
        } else {
            std::fs::read_dir(&path)
                .ok()?
                .filter_map(|e| e.ok())
                .filter(|e| e.file_type().is_ok_and(|t| !t.is_symlink()))
                .find(|e| e.file_name().to_string_lossy().eq_ignore_ascii_case(part))?
                .path()
        };
    }
    Some(path)
}

/// A rule's SD path: the patch's `root` joined to its `external` (or `valuefile`).
pub fn join_root(root: &str, external: &str) -> String {
    if root.is_empty() || external.is_empty() || root.ends_with('/') || external.starts_with('/') {
        format!("{root}{external}")
    } else {
        format!("{root}/{external}")
    }
}

#[derive(Debug, Clone, Default)]
pub struct CodePatches {
    /// Memory patches to apply, in document order.
    pub patches: Vec<Patch>,
    /// `(address, external path)` of loader binaries the XML writes into memory.
    pub loaders: Vec<(u32, String)>,
    /// Addresses whose patch only branches into a loader (bootstrap hooks).
    pub hooks: Vec<u32>,
    /// The Kamek module next to the loader (`Code.pul`), if found.
    pub kamek: Option<PathBuf>,
    /// Memory patches RedShell cannot express (pattern searches), by description.
    pub unsupported: Vec<String>,
}

/// Collects the memory patches of the selected options. Loader binaries and the hooks
/// that branch into them are left out: RedShell links the Kamek module offline instead.
pub fn code_patches(root: &Element, sd_root: &Path, choices: &[(String, String)]) -> Result<CodePatches> {
    let ids = active_patches(root, choices)?;
    let mut out = CodePatches::default();
    // Each `<memory>` with its patch's `root`.
    let mut memory = Vec::new();
    for id in &ids {
        let patch = root
            .children_named("patch")
            .find(|p| p.attr("id") == Some(id.as_str()))
            .ok_or_else(|| anyhow!("Riivolution patch `{id}` is not defined"))?;
        let patch_root = patch.attr("root").unwrap_or_default();
        memory.extend(patch.children_named("memory").map(|m| (patch_root, m)));
    }
    let address_of = |m: &Element| -> Result<u32> {
        let text = m.attr("offset").ok_or_else(|| anyhow!("<memory> without an offset"))?;
        parse_u32(text).ok_or_else(|| anyhow!("invalid <memory> offset `{text}`"))
    };
    for &(patch_root, m) in &memory {
        if let Some(file) = m.attr("valuefile") {
            out.loaders.push((address_of(m)?, join_root(patch_root, file)));
        }
    }
    for &(_, m) in &memory {
        if m.attr("valuefile").is_some() {
            continue;
        }
        let Some(value) = m.attr("value") else {
            out.unsupported.push(format!("<memory> without a value at {}", m.attr("offset").unwrap_or("?")));
            continue;
        };
        if m.attr("search").is_some_and(|s| s.eq_ignore_ascii_case("true")) {
            out.unsupported.push(format!("pattern search for {value}"));
            continue;
        }
        let address = address_of(m)?;
        let bytes =
            parse_hex_bytes(value).map_err(|e| anyhow!(e)).with_context(|| format!("<memory> at {address:#010x}"))?;
        if let Ok(word) = <[u8; 4]>::try_from(bytes.as_slice()).map(u32::from_be_bytes) {
            // A relative `b target` (no link) into a loader is a bootstrap hook.
            let target = address.wrapping_add((((word & 0x03FF_FFFC) << 6) as i32 >> 6) as u32);
            if word & 0xFC00_0003 == 0x4800_0000 && out.loaders.iter().any(|&(at, _)| at == target) {
                out.hooks.push(address);
                continue;
            }
        }
        let original = match m.attr("original") {
            Some(text) => parse_hex_bytes(text).map_err(|e| anyhow!(e))?,
            None => Vec::new(),
        };
        out.patches.push(Patch { original, comment: Some("Riivolution".into()), ..Patch::bytes(address, bytes) });
    }
    out.kamek = out.loaders.iter().find_map(|(_, file)| {
        let dir = file.rsplit_once('/').map_or("", |(dir, _)| dir);
        resolve_external(sd_root, &format!("{dir}/Code.pul")).filter(|p| p.is_file())
    });
    Ok(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    const XML: &str = r#"<?xml version="1.0"?>
<wiidisc version="1">
  <id game="RMC"/>
  <options>
    <section name="Mod">
      <option name="Pack"><choice name="Enabled"><patch id="load"/></choice></option>
      <option name="Extra" default="1"><choice name="On"><patch id="extra"/></choice></option>
      <option name="Off"><choice name="On"><patch id="off"/></choice></option>
    </section>
  </options>
  <!-- <memory offset="0x80000000" value="FF"/> is a comment -->
  <patch id="load">
    <memory offset="0x80005EFC" value="0000000A"/>
    <memory valuefile="/Mod/Bin/Loader.pul" offset="0x80004000"/>
    <memory offset="0x80242698" value="4BDC1968" original="4e800020"/>
    <memory offset="0x802417dc" value="4BDC2824" original="4e800020"/>
    <memory offset="0x80001000" value="4BDC2824"/>
    <folder external="/Mod/Tracks" disc="/Race/Course" create="true"/>
  </patch>
  <patch id="extra"><memory offset="0x80001200" value="01" original='00'/></patch>
  <patch id="off"><memory offset="0x80001300" value="02"/></patch>
</wiidisc>"#;

    #[test]
    fn parses_elements_attributes_and_comments() {
        let root = parse_xml(XML).unwrap();
        assert_eq!(root.name, "wiidisc");
        assert_eq!(root.children_named("patch").count(), 3);
        let folder = root.children_named("patch").next().unwrap().children_named("folder").next().unwrap();
        assert_eq!(folder.attr("disc"), Some("/Race/Course"));
        assert!(parse_xml("<a><b></a>").is_err());
        assert!(parse_xml("<a x=1/>").is_err());
        assert_eq!(parse_xml("<a t=\"x &amp; y > z\"/>").unwrap().attr("t"), Some("x & y > z"));
    }

    #[test]
    fn selects_choices_and_drops_loader_hooks() {
        let root = parse_xml(XML).unwrap();
        let pack = vec![("pack".to_string(), "enabled".to_string())];
        assert_eq!(active_patches(&root, &pack).unwrap(), ["load", "extra"]);
        assert_eq!(active_patches(&root, &[]).unwrap(), ["extra"]);
        assert_eq!(
            default_choices(&root),
            pack.iter().map(|_| ("Pack".to_string(), "Enabled".to_string())).collect::<Vec<_>>()
        );
        let disabled = vec![("Extra".to_string(), String::new())];
        assert!(active_patches(&root, &disabled).unwrap().is_empty());
        assert!(active_patches(&root, &[("Pack".into(), "Nope".into())]).is_err());
        assert!(active_patches(&root, &[("Missing".into(), "On".into())]).is_err());

        let dir = std::env::temp_dir().join(format!("redshell-riivolution-{}", std::process::id()));
        std::fs::create_dir_all(dir.join("mod/bin")).unwrap();
        std::fs::write(dir.join("mod/bin/Code.pul"), b"").unwrap();
        let code = code_patches(&root, &dir, &pack).unwrap();
        // Both bootstrap hooks branch to the loader at 0x80004000; the third word does not.
        assert_eq!(code.hooks, vec![0x8024_2698, 0x8024_17DC]);
        assert_eq!(code.loaders, vec![(0x8000_4000, "/Mod/Bin/Loader.pul".to_string())]);
        let patches: Vec<_> = code.patches.iter().map(|p| (p.address, p.bytes.clone(), p.original.clone())).collect();
        assert_eq!(
            patches,
            vec![
                (0x8000_5EFC, vec![0, 0, 0, 0xA], vec![]),
                (0x8000_1000, vec![0x4B, 0xDC, 0x28, 0x24], vec![]),
                (0x8000_1200, vec![1], vec![0]),
            ]
        );
        assert_eq!(code.kamek, Some(dir.join("mod/bin/Code.pul")));
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn external_paths_stay_inside_the_sd_root() {
        let dir = std::env::temp_dir().join(format!("redshell-riivolution-paths-{}", std::process::id()));
        let outside = dir.join("outside");
        std::fs::create_dir_all(dir.join("sd/Mod")).unwrap();
        std::fs::create_dir_all(&outside).unwrap();
        std::fs::write(dir.join("sd/Mod/a.bin"), b"").unwrap();
        std::fs::write(outside.join("secret.bin"), b"").unwrap();
        std::os::unix::fs::symlink(&outside, dir.join("sd/Link")).unwrap();
        let sd = dir.join("sd");
        assert_eq!(resolve_external(&sd, "/mod/./A.BIN"), Some(sd.join("Mod/a.bin")));
        assert_eq!(resolve_external(&sd, "/Mod/../outside/secret.bin"), None);
        assert_eq!(resolve_external(&sd, "/Mod\\..\\a.bin"), None);
        assert_eq!(resolve_external(&sd, "/Link/secret.bin"), None);
        assert_eq!(resolve_external(&sd, "/link/secret.bin"), None);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn patch_roots_join_relative_value_files() {
        assert_eq!(join_root("/Mod", "Bin/Loader.pul"), "/Mod/Bin/Loader.pul");
        assert_eq!(join_root("/Mod/", "Bin/Loader.pul"), "/Mod/Bin/Loader.pul");
        assert_eq!(join_root("/Mod", "/Bin/Loader.pul"), "/Mod/Bin/Loader.pul");
        assert_eq!(join_root("", "/Bin/Loader.pul"), "/Bin/Loader.pul");
        assert_eq!(parse_choice("  Pack =  Enabled "), Ok(("Pack".into(), "Enabled".into())));

        let xml = r#"<wiidisc><options><section name="M"><option name="Pack"><choice name="On"><patch id="p"/>
            </choice></option></section></options><patch id="p" root="/Mod">
            <memory valuefile="Bin/Loader.pul" offset="0x80004000"/></patch></wiidisc>"#;
        let dir = std::env::temp_dir().join(format!("redshell-riivolution-root-{}", std::process::id()));
        std::fs::create_dir_all(dir.join("mod/bin")).unwrap();
        std::fs::write(dir.join("mod/bin/Code.pul"), b"").unwrap();
        let code = code_patches(&parse_xml(xml).unwrap(), &dir, &[("Pack".into(), "On".into())]).unwrap();
        assert_eq!(code.loaders, vec![(0x8000_4000, "/Mod/Bin/Loader.pul".to_string())]);
        assert_eq!(code.kamek, Some(dir.join("mod/bin/Code.pul")));
        std::fs::remove_dir_all(&dir).unwrap();
    }
}

//! Common key loading. No console keys are embedded in this crate: the key is
//! supplied by the user through an environment variable or a local key file.

use crate::{Error, Result};
use std::path::{Path, PathBuf};

pub type CommonKey = [u8; 16];

/// Environment variable holding the Wii common key as 32 hex characters.
pub const COMMON_KEY_ENV: &str = "REDSHELL_COMMON_KEY";

/// Resolves the common key from, in order: an explicit file, `$REDSHELL_COMMON_KEY`,
/// then `keys/wii-common-key.bin` relative to the working directory.
pub fn load_common_key(explicit: Option<&Path>) -> Result<CommonKey> {
    if let Some(path) = explicit {
        return read_key_file(path);
    }
    if let Ok(hex) = std::env::var(COMMON_KEY_ENV) {
        return parse_hex_key(hex.trim());
    }
    let default = PathBuf::from("keys/wii-common-key.bin");
    if default.exists() {
        return read_key_file(&default);
    }
    Err(Error::Key(format!(
        "no Wii common key found; pass --common-key <file>, set {COMMON_KEY_ENV}, or create keys/wii-common-key.bin"
    )))
}

fn read_key_file(path: &Path) -> Result<CommonKey> {
    let bytes = std::fs::read(path)?;
    if let Ok(key) = <[u8; 16]>::try_from(bytes.as_slice()) {
        return Ok(key);
    }
    // Also accept a text file containing the hex form.
    parse_hex_key(String::from_utf8_lossy(&bytes).trim())
}

fn parse_hex_key(hex: &str) -> Result<CommonKey> {
    if hex.len() != 32 || !hex.is_ascii() {
        return Err(Error::Key("common key must be 16 bytes (32 hex characters)".into()));
    }
    let mut key = [0u8; 16];
    for (i, byte) in key.iter_mut().enumerate() {
        *byte = u8::from_str_radix(&hex[i * 2..i * 2 + 2], 16)
            .map_err(|_| Error::Key("common key contains non-hex characters".into()))?;
    }
    Ok(key)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_hex_keys() {
        let key = parse_hex_key("000102030405060708090a0b0c0d0e0f").unwrap();
        assert_eq!(key[15], 0x0f);
        assert!(parse_hex_key("0011").is_err());
        assert!(parse_hex_key("zz0102030405060708090a0b0c0d0e0f").is_err());
    }
}

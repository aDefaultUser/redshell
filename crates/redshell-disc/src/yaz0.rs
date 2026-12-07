//! Yaz0 (Nintendo LZ77 variant) decompression.

use crate::{be32, Error, Result};

pub const MAGIC: &[u8; 4] = b"Yaz0";

pub fn is_yaz0(data: &[u8]) -> bool {
    data.len() >= 16 && &data[..4] == MAGIC
}

/// Returns the input unchanged when it is not Yaz0-compressed.
pub fn decompress_if_needed(data: Vec<u8>) -> Result<Vec<u8>> {
    if is_yaz0(&data) {
        decompress(&data)
    } else {
        Ok(data)
    }
}

pub fn decompress(data: &[u8]) -> Result<Vec<u8>> {
    if !is_yaz0(data) {
        return Err(Error::Format("missing Yaz0 header".into()));
    }
    let size = be32(data, 4) as usize;
    // The header size is untrusted, so cap the up-front reservation and let the
    // vector grow as bytes are actually decoded.
    let mut out = Vec::with_capacity(size.min(data.len().saturating_mul(16)).min(16 << 20));
    let mut src = 16;
    let truncated = || Error::Format("truncated Yaz0 stream".into());

    while out.len() < size {
        let header = *data.get(src).ok_or_else(truncated)?;
        src += 1;
        for bit in (0..8).rev() {
            if out.len() >= size {
                break;
            }
            if header & (1 << bit) != 0 {
                out.push(*data.get(src).ok_or_else(truncated)?);
                src += 1;
                continue;
            }
            let b0 = *data.get(src).ok_or_else(truncated)? as usize;
            let b1 = *data.get(src + 1).ok_or_else(truncated)? as usize;
            src += 2;
            let distance = (((b0 & 0x0F) << 8) | b1) + 1;
            let length = match b0 >> 4 {
                0 => {
                    let extra = *data.get(src).ok_or_else(truncated)? as usize;
                    src += 1;
                    extra + 0x12
                }
                n => n + 2,
            };
            if distance > out.len() {
                return Err(Error::Format(format!(
                    "Yaz0 back-reference distance {distance} exceeds output size {}",
                    out.len()
                )));
            }
            // Byte-by-byte copy: overlapping references repeat recent output.
            let start = out.len() - distance;
            for i in 0..length.min(size - out.len()) {
                out.push(out[start + i]);
            }
        }
    }
    Ok(out)
}

/// Minimal encoder used by tests: emits literals plus simple run back-references.
#[cfg(test)]
pub(crate) fn compress_for_tests(data: &[u8]) -> Vec<u8> {
    let mut out = Vec::from(&MAGIC[..]);
    out.extend_from_slice(&(data.len() as u32).to_be_bytes());
    out.extend_from_slice(&[0; 8]);
    let mut pos = 0;
    while pos < data.len() {
        let header_at = out.len();
        out.push(0);
        let mut header = 0u8;
        for bit in (0..8).rev() {
            if pos >= data.len() {
                break;
            }
            // Look for a repeat of the previous byte (distance 1), the common RLE case.
            let run =
                if pos > 0 { data[pos..].iter().take(0x111).take_while(|&&b| b == data[pos - 1]).count() } else { 0 };
            if run >= 3 {
                if run >= 0x12 {
                    out.extend_from_slice(&[0x00, 0x00, (run - 0x12) as u8]);
                } else {
                    out.extend_from_slice(&[((run - 2) << 4) as u8, 0x00]);
                }
                pos += run;
            } else {
                header |= 1 << bit;
                out.push(data[pos]);
                pos += 1;
            }
        }
        out[header_at] = header;
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn decompresses_literals_and_back_references() {
        // Hand-assembled stream: "ab" literals, then copy 4 bytes from distance 2.
        let stream = [
            b'Y',
            b'a',
            b'z',
            b'0',
            0,
            0,
            0,
            6,
            0,
            0,
            0,
            0,
            0,
            0,
            0,
            0, //
            0b1100_0000,
            b'a',
            b'b',
            0x20,
            0x01,
        ];
        assert_eq!(decompress(&stream).unwrap(), b"ababab");
    }

    #[test]
    fn decompresses_long_runs_with_three_byte_form() {
        let mut input = b"x".to_vec();
        input.extend(std::iter::repeat_n(b'y', 300));
        input.extend_from_slice(b"tail");
        let compressed = compress_for_tests(&input);
        assert!(compressed.len() < input.len());
        assert_eq!(decompress(&compressed).unwrap(), input);
    }

    #[test]
    fn passes_through_uncompressed_data() {
        let raw = b"RELmodule".to_vec();
        assert_eq!(decompress_if_needed(raw.clone()).unwrap(), raw);
    }

    #[test]
    fn rejects_truncated_and_invalid_streams() {
        let stream = [b'Y', b'a', b'z', b'0', 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, b'a'];
        assert!(decompress(&stream).is_err());
        let bad_distance = [b'Y', b'a', b'z', b'0', 0, 0, 0, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0x00, 0x20, 0x05];
        assert!(decompress(&bad_distance).is_err());
    }

    #[test]
    fn huge_claimed_size_on_a_truncated_stream_fails_cleanly() {
        let stream = [b'Y', b'a', b'z', b'0', 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, b'a', b'b'];
        assert!(matches!(decompress(&stream), Err(Error::Format(_))));
    }
}

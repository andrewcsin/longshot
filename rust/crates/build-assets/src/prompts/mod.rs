//! The button prompts of other controllers: the game's button-icon font redrawn per controller face, its textures
//! with button icons and its layouts' places for them, from the player's romfs and Kenney's Input Prompts (CC0,
//! `third_party/kenney_input`). `host/prompts.c` serves them in place of the game's files.
//!
//! The outputs, in the game folder's `prompts/`:
//!
//! - `External.bfotf`: one font with every face's icons ([`glyphs`]);
//! - `<face>/hint.bin`: the ocarina hint's spacing for the face's icons ([`hint`]);
//! - `Common.bntx`, `<face>/textures.bin`: the game's texture archive unpacked, and the blocks to write over it for
//!   each Switch button on each pad input ([`textures`]);
//! - `Common.blarc`, `ring.bin`: the game's layout archive unpacked, and where the Talk ring puts each button
//!   ([`ring`]).
//!
//! A `.bfotf` is an OpenType font behind an 8-byte header and XORed by little-endian words: the header is the magic
//! `0x18029a7f` and the font's size (big-endian), each XORed with the same key as the font.

pub mod faces;
pub mod glyphs;
pub mod keys;
pub mod layout;

use build_core::{Error, Result};

/// The game's icon font, under the romfs.
pub const FONT: &str = "Font2/Scalable/External.Nin_Ounce_NVN2.bfotf.zs";
const MAGIC: u32 = 0x1802_9A7F;

/// A `.bfotf`'s key and its font.
pub fn unwrap(blob: &[u8]) -> Result<(u32, Vec<u8>)> {
    if blob.len() < 8 {
        return Err(Error::format("bfotf", "cut short"));
    }
    let word = |at: usize| u32::from_le_bytes(blob[at..at + 4].try_into().expect("4 bytes"));
    let key = word(0) ^ MAGIC;
    let size = (word(4) ^ key).swap_bytes() as usize;
    let mut body = Vec::with_capacity(blob.len() - 8);
    for w in blob[8..].as_chunks::<4>().0 {
        body.extend_from_slice(&(u32::from_le_bytes(*w) ^ key).to_le_bytes());
    }
    if size > body.len() {
        return Err(Error::format("bfotf", "a font larger than its file"));
    }
    body.truncate(size);
    Ok((key, body))
}

/// A font as a `.bfotf` with `key`.
pub fn wrap(key: u32, otf: &[u8]) -> Vec<u8> {
    let mut otf = otf.to_vec();
    otf.resize(otf.len().next_multiple_of(4), 0);
    let mut out = Vec::with_capacity(otf.len() + 8);
    out.extend_from_slice(&(MAGIC ^ key).to_le_bytes());
    out.extend_from_slice(&((otf.len() as u32).swap_bytes() ^ key).to_le_bytes());
    for w in otf.as_chunks::<4>().0 {
        out.extend_from_slice(&(u32::from_le_bytes(*w) ^ key).to_le_bytes());
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_bfotf_round_trip() {
        let otf = b"OTTO and a font of 24 by".to_vec();
        let blob = wrap(0x1234_5678, &otf);
        assert_eq!(blob.len(), 8 + 24);
        assert_eq!(unwrap(&blob).unwrap(), (0x1234_5678, otf));
    }
}

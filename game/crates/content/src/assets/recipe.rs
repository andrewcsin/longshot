//! The output recipes the content stage's plan writes in place of a file's bytes ([`crate::plan`]'s `OutputFile::Copy`
//! with a `from` of `bntx:`, `bwav:` or `zs:`), and what makes each: the writer reads the mod's file, then hands it
//! here. Ported from `host/modapi/content.c`'s `make_bntx`, `make_bwav` and its `zs:` case.
//!
//! - `bntx:<bc7|rgba8>-<srgb|unorm>:<file>`: a model's texture, the mod's PNG (or KTX2) image made a one-texture
//!   BNTX named for the output's file ([`make_bntx`]); the writer stores it as a zstd frame.
//! - `bwav:<loop>:<file>`: a sound made the game's stream ([`super::bwav::from_sound`], after the writer decoded the
//!   mod's Ogg Vorbis or WAV file and read the game's stream's header).
//! - `zs:<file>`: a plain file of the mod's served as a zstd frame.
//! - `collision:<spec, in hex>:<file>`: a map's collision, the mod's `.glb` made a static compound ([`crate::collision`])
//!   by the game's own ([`crate::collision::TEMPLATE`]); the writer stores it as a zstd frame.

use super::{bntx, ktx2, png};

/// The largest side of a model's texture made from an image.
pub const SIDE: u32 = super::SIDE;

/// An output's recipe.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Recipe<'a> {
    /// A model's texture made a BNTX.
    Bntx {
        /// Encoded BC7, or left RGBA8.
        bc7: bool,
        /// sRGB colour, or unorm data.
        srgb: bool,
        /// The mod's image, its path in the mod's folder.
        file: &'a str,
    },
    /// A sound made the game's stream.
    Bwav {
        /// `"game"`, `"none"` or the sample its loop starts at.
        how: &'a str,
        /// The mod's sound, its path in the mod's folder.
        file: &'a str,
    },
    /// A map's collision.
    Collision {
        /// What the mod says of it (its JSON, in hex: a recipe's parts are parted by colons).
        spec: &'a str,
        /// The mod's model, its path in the mod's folder.
        file: &'a str,
    },
    /// A file of the mod's served as a zstd frame.
    Zs {
        /// Its path in the mod's folder.
        file: &'a str,
    },
}

impl<'a> Recipe<'a> {
    /// The recipe of an output's `from`; `None` for a plain path (a file copied as it is).
    #[must_use]
    pub fn parse(from: &'a str) -> Option<Recipe<'a>> {
        if let Some(rest) = from.strip_prefix("bntx:") {
            let (fmt, file) = rest.split_once(':')?;
            let (enc, space) = fmt.split_once('-')?;
            let bc7 = match enc {
                "bc7" => true,
                "rgba8" => false,
                _ => return None,
            };
            let srgb = match space {
                "srgb" => true,
                "unorm" => false,
                _ => return None,
            };
            return Some(Recipe::Bntx { bc7, srgb, file });
        }
        if let Some(rest) = from.strip_prefix("bwav:") {
            let (how, file) = rest.split_once(':')?;
            return Some(Recipe::Bwav { how, file });
        }
        if let Some(rest) = from.strip_prefix("collision:") {
            let (spec, file) = rest.split_once(':')?;
            return Some(Recipe::Collision { spec, file });
        }
        from.strip_prefix("zs:").map(|file| Recipe::Zs { file })
    }

    /// The mod's file it is made from.
    #[must_use]
    pub fn file(&self) -> &'a str {
        match *self {
            Recipe::Bntx { file, .. }
            | Recipe::Bwav { file, .. }
            | Recipe::Collision { file, .. }
            | Recipe::Zs { file } => file,
        }
    }
}

/// A model's texture's BNTX (`bntx:` recipe): the image (`image`, the bytes of `file`: a PNG, or a KTX2 when its
/// name ends in `.ktx2`) made a BNTX whose texture is named for the output `rel` (its file name without `.bntx.zs`),
/// encoded as the recipe says. Or why not, naming the file.
pub fn make_bntx(rel: &str, bc7: bool, srgb: bool, file: &str, image: &[u8]) -> Result<Vec<u8>, String> {
    let base = rel.rsplit('/').next().unwrap_or(rel);
    let name = base.strip_suffix(".bntx.zs").or_else(|| base.strip_suffix(".bntx")).unwrap_or(base);
    let img = if file.to_ascii_lowercase().ends_with(".ktx2") {
        ktx2::decode_rgba(image, SIDE).map_err(|e| format!("{file}: {e}"))?
    } else {
        png::decode_rgba(image, SIDE).map_err(|e| format!("{file}: {e}"))?
    };
    let format = match (bc7, srgb) {
        (true, true) => bntx::format::BC7_SRGB,
        (true, false) => bntx::format::BC7_UNORM,
        (false, true) => bntx::format::RGBA8_SRGB,
        (false, false) => bntx::format::RGBA8_UNORM,
    };
    bntx::from_rgba(name, format, [2, 3, 4, 5], &img.rgba, img.width, img.height).map_err(|e| format!("{file}: {e}"))
}

/// A collision's recipe for what the mod says of it (JSON) and its model.
#[must_use]
pub fn collision(spec: &str, file: &str) -> String {
    let hex: String = spec.bytes().map(|b| format!("{b:02x}")).collect();
    format!("collision:{hex}:{file}")
}

/// What a collision's recipe says (its `spec`).
#[must_use]
pub fn collision_spec(spec: &str) -> Option<crate::json::Json> {
    let pairs = spec.as_bytes().chunks(2).map(|c| std::str::from_utf8(c).ok());
    let text: Option<Vec<u8>> = pairs.map(|c| c.and_then(|c| u8::from_str_radix(c, 16).ok())).collect();
    crate::json::parse(&text?).ok()
}

/// A map's collision (`collision:` recipe), of the game's compound and the mod's model. Or why not, naming the file.
pub fn make_collision(spec: &str, file: &str, template: &[u8], model: &[u8]) -> Result<Vec<u8>, String> {
    let spec = collision_spec(spec).ok_or_else(|| format!("{file}: not a collision's"))?;
    crate::collision::make(template, &spec, model).map_err(|e| format!("{file}: {e}"))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_collisions_recipe_says_what_the_mod_says_of_it() {
        let from = collision(r#"{"map": "M:1"}"#, "maps/a:b.glb");
        let Some(Recipe::Collision { spec, file }) = Recipe::parse(&from) else { panic!("{from}") };
        assert_eq!(file, "maps/a:b.glb");
        assert!(make_collision(spec, file, b"", b"nope").unwrap_err().starts_with("maps/a:b.glb: "));
        assert_eq!(make_collision("zz", "a.glb", b"", b"").unwrap_err(), "a.glb: not a collision's");
    }

    #[test]
    fn recipes_parse_and_a_plain_path_is_none() {
        assert_eq!(
            Recipe::parse("bntx:bc7-srgb:tex/skin.png"),
            Some(Recipe::Bntx { bc7: true, srgb: true, file: "tex/skin.png" })
        );
        assert_eq!(
            Recipe::parse("bntx:rgba8-unorm:a:b.ktx2"),
            Some(Recipe::Bntx { bc7: false, srgb: false, file: "a:b.ktx2" })
        );
        assert_eq!(
            Recipe::parse("bwav:game:sounds/theme.ogg"),
            Some(Recipe::Bwav { how: "game", file: "sounds/theme.ogg" })
        );
        assert_eq!(Recipe::parse("zs:anim/a.bfres").map(|r| r.file()), Some("anim/a.bfres"));
        assert_eq!(Recipe::parse("bntx:bc6-srgb:x.png"), None);
        assert_eq!(Recipe::parse("models/a.bfres"), None);
    }

    #[test]
    fn a_png_or_a_ktx2_image_is_made_a_bntx_named_for_its_output() {
        let px = [255u8, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 9, 9, 9, 9];
        let png = png::encode_rgba(2, 2, &px).unwrap();
        let b = make_bntx("romfs/Tex/Mine_0.bntx.zs", false, true, "skin.png", &png).unwrap();
        let info = bntx::info(&b).unwrap();
        assert_eq!((info.name.as_str(), info.format, info.width), ("Mine_0", bntx::format::RGBA8_SRGB, 2));
        let mut ktx = vec![0u8; 104];
        ktx[..12].copy_from_slice(&ktx2::IDENTIFIER);
        for (at, v) in [(12usize, 37u32), (20, 2), (24, 2), (36, 1)] {
            ktx[at..at + 4].copy_from_slice(&v.to_le_bytes());
        }
        ktx[80..88].copy_from_slice(&104u64.to_le_bytes());
        ktx[88..96].copy_from_slice(&16u64.to_le_bytes());
        ktx.extend_from_slice(&px);
        let b = make_bntx("romfs/Tex/Mine_1.bntx.zs", true, false, "skin.KTX2", &ktx).unwrap();
        assert_eq!(bntx::info(&b).unwrap().format, bntx::format::BC7_UNORM);
        assert!(make_bntx("romfs/Tex/X.bntx.zs", true, true, "skin.png", b"no").unwrap_err().starts_with("skin.png: "));
    }

    #[test]
    fn a_png_written_reads_back() {
        let px: Vec<u8> = (0..5 * 3 * 4).map(|i| (i * 37 % 256) as u8).collect();
        let png = png::encode_rgba(5, 3, &px).unwrap();
        let img = png::decode_rgba(&png, 0).unwrap();
        assert_eq!((img.width, img.height, img.rgba), (5, 3, px));
        assert_eq!(png::encode_rgba(5, 3, &[0; 4]), None);
    }
}

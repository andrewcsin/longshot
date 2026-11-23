//! The icons: the window's (`longshot.png`, Linux: `host/posix/display_sdl.c`), and the files Windows takes an exe's
//! icon and name from (an `.ico`, a `.res` with the icon's images and the version strings Task Manager and the
//! taskbar show).
//!
//! The window's icon is the game's own (the .nup's JPEG, which the game-files stage reads), fitted in a 256-pixel
//! transparent square; without it, Longshot's (`assets/longshot.png`). An `.ico` here holds PNG images, as Windows
//! Vista and later read them.

use crate::raster::{Filter, Image};
use build_core::{Error, Result};

/// The sizes an `.ico` holds.
pub const SIZES: [usize; 7] = [16, 24, 32, 48, 64, 128, 256];
/// The window icon's file, in the game folder.
pub const WINDOW_ICON: &str = "longshot.png";

/// A picture's bytes (PNG or JPEG) as RGBA. `what` names it in an error.
pub fn decode(bytes: &[u8], what: &str) -> Result<Image> {
    if bytes.starts_with(b"\x89PNG") {
        return Image::from_png(bytes, 4, what);
    }
    if bytes.starts_with(&[0xFF, 0xD8]) {
        use zune_jpeg::zune_core::colorspace::ColorSpace;
        use zune_jpeg::zune_core::options::DecoderOptions;
        let options = DecoderOptions::default().jpeg_set_out_colorspace(ColorSpace::RGBA);
        let mut d = zune_jpeg::JpegDecoder::new_with_options(std::io::Cursor::new(bytes), options);
        let data = d.decode().map_err(|e| Error::format(what, format!("not a JPEG this reads ({e:?})")))?;
        let info = d.info().ok_or_else(|| Error::format(what, "a JPEG without its size"))?;
        return Ok(Image { width: usize::from(info.width), height: usize::from(info.height), channels: 4, data });
    }
    Err(Error::format(what, "neither a PNG nor a JPEG"))
}

/// Python's `round`: to the nearest, a half to the even one.
pub fn round_even(v: f64) -> i64 {
    v.round_ties_even() as i64
}

/// `im` fitted in a transparent `size` square, not stretched (Lanczos, centred).
pub fn square(im: &Image, size: usize) -> Image {
    let im = im.to_rgba();
    let k = size as f64 / im.width.max(im.height) as f64;
    let (w, h) = (round_even(im.width as f64 * k).max(1) as usize, round_even(im.height as f64 * k).max(1) as usize);
    let fit = im.resize(w, h, Filter::Lanczos);
    let mut out = Image::rgba(size, size);
    out.paste(&fit, &fit.channel(3), ((size - w) / 2) as i64, ((size - h) / 2) as i64);
    out
}

/// The window's icon: the game's picture when there is one that reads, else `fallback` (Longshot's PNG), as it is.
/// `None`: neither (the game has no icon).
pub fn window_icon(game: Option<&[u8]>, fallback: Option<&[u8]>) -> Option<Vec<u8>> {
    if let Some(im) = game.and_then(|b| decode(b, "the game's icon").ok()) {
        return Some(square(&im, 256).png());
    }
    fallback.map(<[u8]>::to_vec)
}

/// The images of an `.ico`: (size, PNG bytes) at each of [`SIZES`].
pub fn images_of(im: &Image) -> Vec<(usize, Vec<u8>)> {
    SIZES.iter().map(|&s| (s, square(im, s).png())).collect()
}

fn le16(v: u16) -> [u8; 2] {
    v.to_le_bytes()
}

fn le32(v: u32) -> [u8; 4] {
    v.to_le_bytes()
}

/// An `.ico` of PNG images.
pub fn ico_of(images: &[(usize, Vec<u8>)]) -> Vec<u8> {
    let mut out = [le16(0), le16(1), le16(images.len() as u16)].concat();
    let mut offset = 6 + 16 * images.len();
    for (s, data) in images {
        let b = (*s & 255) as u8;
        out.extend_from_slice(&[b, b, 0, 0]);
        out.extend_from_slice(&[le16(1), le16(32)].concat());
        out.extend_from_slice(&[le32(data.len() as u32), le32(offset as u32)].concat());
        offset += data.len();
    }
    for (_, data) in images {
        out.extend_from_slice(data);
    }
    out
}

/// An `.ico`'s images, when they are PNGs (as [`ico_of`] writes them, and `builder/setup/longshot.ico` has them).
pub fn images_of_ico(data: &[u8]) -> Result<Vec<(usize, Vec<u8>)>> {
    let bad = |d: &str| Error::format("icon", d);
    let u16_at = |at: usize| data.get(at..at + 2).map(|b| u16::from_le_bytes([b[0], b[1]]));
    let u32_at = |at: usize| data.get(at..at + 4).map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]) as usize);
    let (reserved, kind, n) = (u16_at(0), u16_at(2), u16_at(4).unwrap_or(0));
    if reserved != Some(0) || kind != Some(1) || n == 0 {
        return Err(bad("not an icon file"));
    }
    let mut out = Vec::new();
    for i in 0..usize::from(n) {
        let e = 6 + 16 * i;
        let w = *data.get(e).ok_or_else(|| bad("cut short"))?;
        let (size, at) =
            (u32_at(e + 8).ok_or_else(|| bad("cut short"))?, u32_at(e + 12).ok_or_else(|| bad("cut short"))?);
        let png = data.get(at..at + size).ok_or_else(|| bad("an image past the file's end"))?;
        if !png.starts_with(b"\x89PNG\r\n\x1a\n") {
            return Err(bad(&format!(
                "an icon image that is not a PNG ({} pixels)",
                if w == 0 { 256 } else { w.into() }
            )));
        }
        out.push((if w == 0 { 256 } else { usize::from(w) }, png.to_vec()));
    }
    Ok(out)
}

/// One entry of a `.res` file: type and name by number, US English.
fn res_entry(kind: u16, name: u16, data: &[u8], flags: u16) -> Vec<u8> {
    let mut out = [le32(data.len() as u32), le32(32)].concat();
    out.extend_from_slice(&[le16(0xFFFF), le16(kind), le16(0xFFFF), le16(name)].concat());
    out.extend_from_slice(&[le32(0).as_slice(), &le16(flags), &le16(0x0409), &le32(0), &le32(0)].concat());
    out.extend_from_slice(data);
    out.resize(out.len() + (data.len().wrapping_neg() & 3), 0);
    out
}

/// The `RT_ICON` and `RT_GROUP_ICON` entries: group 1, what the window class loads (`host/display.c`).
fn icon_entries(images: &[(usize, Vec<u8>)]) -> Vec<u8> {
    let mut group = [le16(0), le16(1), le16(images.len() as u16)].concat();
    let mut res = Vec::new();
    for (i, (s, data)) in images.iter().enumerate() {
        let b = (*s & 255) as u8;
        group.extend_from_slice(&[b, b, 0, 0]);
        group.extend_from_slice(
            &[le16(1).as_slice(), &le16(32), &le32(data.len() as u32), &le16(i as u16 + 1)].concat(),
        );
        res.extend(res_entry(3, i as u16 + 1, data, 0x1010));
    }
    res.extend(res_entry(14, 1, &group, 0x1030));
    res
}

/// One `VS_VERSIONINFO` node: wLength, wValueLength (in WCHARs for text), wType, key, value, children, each 4-aligned.
fn node(key: &str, value: &[u8], text: bool, children: &[Vec<u8>]) -> Vec<u8> {
    let mut body: Vec<u8> = key.encode_utf16().flat_map(u16::to_le_bytes).collect();
    body.extend_from_slice(&[0, 0]);
    let pad = |body: &mut Vec<u8>| body.resize(body.len() + ((6 + body.len()).wrapping_neg() & 3), 0);
    pad(&mut body);
    body.extend_from_slice(value);
    for child in children {
        pad(&mut body);
        body.extend_from_slice(child);
    }
    let count = if text { value.len() / 2 } else { value.len() };
    let mut out = [le16((6 + body.len()) as u16), le16(count as u16), le16(u16::from(text))].concat();
    out.extend(body);
    out
}

fn wide(s: &str) -> Vec<u8> {
    let mut v: Vec<u8> = s.encode_utf16().flat_map(u16::to_le_bytes).collect();
    v.extend_from_slice(&[0, 0]);
    v
}

/// `RT_VERSION` 1: what Windows shows for the exe, `strings` (name, text) in order.
fn version_entry(strings: &[(&str, &str)]) -> Vec<u8> {
    let fixed: Vec<u8> = [0xFEEF_04BDu32, 0x0001_0000, 0, 0, 0, 0, 0x3F, 0, 0x0004_0004, 1, 0, 0, 0]
        .iter()
        .flat_map(|v| v.to_le_bytes())
        .collect();
    let table: Vec<Vec<u8>> = strings.iter().map(|(k, v)| node(k, &wide(v), true, &[])).collect();
    let translation = [le16(0x0409), le16(1200)].concat();
    let info = node(
        "VS_VERSION_INFO",
        &fixed,
        false,
        &[
            node("StringFileInfo", &[], true, &[node("040904b0", &[], true, &table)]),
            node("VarFileInfo", &[], true, &[node("Translation", &translation, false, &[])]),
        ],
    );
    res_entry(16, 1, &info, 0x0030)
}

/// A `.res` file: the icon's images (when given) and the version strings (when given).
pub fn res_of(images: &[(usize, Vec<u8>)], strings: &[(&str, &str)]) -> Vec<u8> {
    let mut res = res_entry(0, 0, &[], 0); // (a .res file starts with an empty entry)
    if !images.is_empty() {
        res.extend(icon_entries(images));
    }
    if !strings.is_empty() {
        res.extend(version_entry(strings));
    }
    res
}

/// The version strings of a game named `title`: the exe's name in Windows (its icon stays Longshot's).
pub fn title_res(title: &str) -> Vec<u8> {
    res_of(
        &[],
        &[
            ("FileDescription", title),
            ("ProductName", title),
            ("InternalName", "longshot"),
            ("OriginalFilename", "longshot.exe"),
        ],
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_picture_fits_its_square_and_an_ico_reads_back() {
        let wide_im = Image::new(40, 20, 4, &[200, 10, 10, 255]);
        let sq = square(&wide_im, 16);
        assert_eq!(sq.size(), (16, 16));
        assert_eq!(sq.px(8, 8), [200, 10, 10, 255]);
        assert_eq!(sq.px(8, 1)[3], 0, "transparent above the picture");
        let images = images_of(&wide_im);
        let ico = ico_of(&images);
        assert_eq!(images_of_ico(&ico).unwrap(), images);
        assert!(images_of_ico(b"\0\0\x02\0\x01\0").is_err());
        let back = decode(&images[6].1, "t").unwrap();
        assert_eq!(back.size(), (256, 256));
    }

    #[test]
    fn a_res_is_whole_entries() {
        let res = res_of(&images_of(&Image::new(4, 4, 4, &[1, 2, 3, 255])), &[("ProductName", "Game")]);
        // (each entry: its data size, its header size, the data padded to 4)
        let mut at = 0;
        let mut kinds = Vec::new();
        while at < res.len() {
            let size = u32::from_le_bytes(res[at..at + 4].try_into().unwrap()) as usize;
            let head = u32::from_le_bytes(res[at + 4..at + 8].try_into().unwrap()) as usize;
            kinds.push(u16::from_le_bytes([res[at + 10], res[at + 11]]));
            at += head + size + (size.wrapping_neg() & 3);
        }
        assert_eq!(at, res.len());
        assert_eq!(kinds, [0, 3, 3, 3, 3, 3, 3, 3, 14, 16]);
        assert!(title_res("Game").len() > 100);
        assert_eq!(window_icon(None, Some(b"x")), Some(b"x".to_vec()));
        assert_eq!(window_icon(Some(b"bad"), None), None);
    }
}
